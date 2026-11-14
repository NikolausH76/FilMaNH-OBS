// "FilMaNH Chat" source: YouTube live chat rendered by a private browser source (data/werbung/chat.html), plus chat
// commands answered with FilMaNH data. Commands only display data, they never control the printer.

#include <obs-module.h>

#include "chat-source.h"
#include "auto-live.h"
#include "filmanh-client.h"
#include "source-common.h"
#include "spot-common.h"
#include "youtube-client.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <ctime>
#include <deque>
#include <future>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

using namespace filmanh_obs;
using namespace filmanh_obs::spot;
using filmanh::Client;
using filmanh::Link;

constexpr const char *kSourceId = "filmanh_chat";
constexpr int64_t kStaleMs = 60 * 1000;
constexpr int64_t kSearchBackMs = 7LL * 24 * 3600 * 1000; // how far back to search for the print file
constexpr double kScanSeconds = 30;
constexpr size_t kPendingMax = 60; // messages queued while the page is still loading

struct Settings {
	youtube::Config yt;
	std::string client_id;
	uint32_t width = 520, height = 640;
	int max_messages = 8, visible_s = 90, scale = 100;
	bool avatars = true, badges = true;
	uint32_t accent = 0x7C9CFF;
	bool hide_links = true, hide_commands = true, only_members = false;
	std::vector<std::string> blocked; // lower case
	bool commands = true;
	int cooldown_s = 20;
	bool reply_in_chat = false;
	std::string serial;
	AutoLiveSettings live;
};

struct Chat {
	obs_source_t *source = nullptr;
	Browser page;

	std::mutex mutex;
	Settings settings;
	bool settings_changed = true;
	std::atomic<bool> sample{false};

	// Graphics thread only
	Settings st;
	uint64_t seq = 0;
	bool seq_ready = false;
	double clock = 0;
	std::map<std::string, double> last_command; // cooldown per command
	std::vector<std::string> pending;           // message JSON until the page is ready
	std::vector<std::string> pending_removed;   // JSON values (ids/channels) to remove
	std::string recent;
	std::deque<std::string> sent; // own chat replies come back as messages; don't show them twice
	uint64_t yt_generation = 0;
	uint64_t live_generation = 0;
	// Print file, for !kosten
	std::future<JobInfo> job_pending;
	JobInfo job;
	int job_layers = 0;
	double scan_timer = kScanSeconds;
	int sample_step = 0;
};

// ---------- Commands ----------

enum class Command { None, Filament, Print, Time, Cost, Temp, Printer, Help };

Command parse_command(const std::string &text, std::string &name)
{
	if (text.size() < 2 || text[0] != '!')
		return Command::None;
	size_t end = 1;
	while (end < text.size() && (std::isalnum((unsigned char)text[end]) || (unsigned char)text[end] >= 0x80))
		end++;
	name = text.substr(1, end - 1);
	std::string lower;
	for (char c : name)
		lower += char(std::tolower((unsigned char)c));
	static const std::map<std::string, Command> map = {
		{"filament", Command::Filament}, {"farbe", Command::Filament},     {"material", Command::Filament},
		{"druck", Command::Print},       {"auftrag", Command::Print},       {"job", Command::Print},
		{"print", Command::Print},       {"restzeit", Command::Time},       {"zeit", Command::Time},
		{"eta", Command::Time},          {"time", Command::Time},           {"kosten", Command::Cost},
		{"cost", Command::Cost},         {"preis", Command::Cost},          {"temp", Command::Temp},
		{"temperatur", Command::Temp},   {"temperature", Command::Temp},    {"drucker", Command::Printer},
		{"printer", Command::Printer},   {"befehle", Command::Help},        {"hilfe", Command::Help},
		{"help", Command::Help},         {"commands", Command::Help}};
	const auto it = map.find(lower);
	if (it == map.end())
		return Command::None;
	name = lower;
	return it->second;
}

const char *state_key(const filmanh::Printer &p)
{
	if (!p.connected)
		return "State.Offline";
	if (p.state == "RUNNING")
		return "State.Running";
	if (p.state == "PREPARE")
		return "State.Prepare";
	if (p.state == "PAUSE")
		return "State.Pause";
	if (p.state == "FINISH")
		return "State.Finish";
	if (p.state == "FAILED")
		return "State.Failed";
	return "State.Idle";
}

// Time of day the print ends ("17:30")
std::string eta_text(std::optional<int> minutes)
{
	if (!minutes || *minutes < 0)
		return {};
	const std::time_t end = std::time(nullptr) + std::time_t(*minutes) * 60;
	std::tm tm = {};
	localtime_r(&end, &tm);
	char buf[16];
	std::strftime(buf, sizeof(buf), "%H:%M", &tm);
	return buf;
}

std::string answer(Chat *c, Command cmd)
{
	if (cmd == Command::Help)
		return T("Chat.Answer.Help");
	Client &client = Client::shared();
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	const filmanh::Printer *p = fresh ? snap->pick(c->st.serial, c->recent) : nullptr;
	if (!p)
		return T("Chat.Answer.NoData");
	PrintFacts f = basic_facts(*snap, *p, nullptr);
	f.extra.push_back({"zustand", T(state_key(*p))});
	f.extra.push_back({"state", T(state_key(*p))});
	const std::string eta = p->state == "PREPARE" ? std::string() : eta_text(p->remaining_min);
	f.extra.push_back({"fertig", eta});
	f.extra.push_back({"eta", eta});
	const bool printing = p->connected && printing_state(p->state);
	if (cmd == Command::Printer)
		return fill_facts(T("Chat.Answer.Printer"), f);
	if (cmd == Command::Temp) {
		const std::string out = fill_facts(T("Chat.Answer.Temp"), f);
		return out.empty() ? T("Chat.Answer.NoTemp") : out;
	}
	if (!printing)
		return T("Chat.Answer.NoPrint");
	if (cmd == Command::Cost) {
		describe_material(*snap, *p, c->job, f);
		if (f.grams.empty())
			return T("Chat.Answer.NoCost");
	}
	const char *key = cmd == Command::Filament ? "Chat.Answer.Filament"
			  : cmd == Command::Print  ? "Chat.Answer.Print"
			  : cmd == Command::Time   ? "Chat.Answer.Time"
						   : "Chat.Answer.Cost";
	const std::string out = fill_facts(T(key), f);
	return out.empty() ? T("Chat.Answer.NoData") : out;
}

// ---------- Filters ----------

std::string lower(const std::string &s)
{
	std::string out;
	for (char ch : s)
		out += char(std::tolower((unsigned char)ch));
	return out;
}

bool has_link(const std::string &text)
{
	const std::string l = lower(text);
	if (l.find("http://") != std::string::npos || l.find("https://") != std::string::npos ||
	    l.find("www.") != std::string::npos)
		return true;
	// Bare domains like "name.de/...": a letter before the dot and a common TLD after it
	static const char *tlds[] = {".com", ".de", ".net", ".org", ".io", ".ly", ".gg", ".tv", ".me", ".co", ".info",
				     ".shop", ".xyz", ".link"};
	for (const char *t : tlds) {
		for (size_t pos = l.find(t); pos != std::string::npos; pos = l.find(t, pos + 1)) {
			const size_t after = pos + std::char_traits<char>::length(t);
			const bool word_before = pos > 0 && std::isalnum((unsigned char)l[pos - 1]);
			const bool ends = after >= l.size() || !std::isalpha((unsigned char)l[after]);
			if (word_before && ends)
				return true;
		}
	}
	return false;
}

bool blocked(const Settings &st, const std::string &text, const std::string &author)
{
	const std::string t = lower(text + " " + author);
	for (const auto &w : st.blocked)
		if (!w.empty() && t.find(w) != std::string::npos)
			return true;
	return false;
}

// ---------- Messages for the page ----------

std::string roles(const youtube::Message &m)
{
	std::string r;
	if (m.owner)
		r += " inhaber";
	if (m.moderator)
		r += " moderator";
	if (m.member)
		r += " mitglied";
	if (m.verified)
		r += " verifiziert";
	return trim(r);
}

std::string message_json(const Settings &st, const youtube::Message &m, const char *type, const std::string &text)
{
	Json j;
	j.str("id", m.id).str("typ", type).str("name", m.author).str("kanal", m.channel);
	if (st.avatars)
		j.str("bild", m.avatar);
	if (st.badges)
		j.str("rollen", roles(m));
	j.str("text", text);
	if (!m.amount.empty())
		j.str("betrag", m.amount).str("farbe", youtube::tier_color(m.tier));
	if (!m.level.empty())
		j.str("stufe", m.level);
	if (m.months > 0)
		j.num("monate", m.months);
	if (m.count > 0)
		j.num("anzahl", m.count);
	return j.done();
}

std::string answer_json(const youtube::Message &m, const std::string &command, const std::string &text)
{
	return Json()
		.str("id", m.id + "-antwort")
		.str("typ", "antwort")
		.str("name", m.author)
		.str("befehl", "!" + command)
		.str("text", text)
		.done();
}

std::string style_json(const Settings &st)
{
	return Json()
		.num("maxNachrichten", st.max_messages)
		.num("sichtbarMs", st.visible_s * 1000LL)
		.num("skalaProzent", st.scale)
		.str("akzent", hex(st.accent))
		.str("akzentTief", hex(deeper(st.accent)))
		.done();
}

void handle(Chat *c, const youtube::Message &m)
{
	const Settings &st = c->st;
	if (m.type == "deleted") {
		c->pending_removed.push_back(Json().str("id", m.target).done());
		return;
	}
	if (m.type == "banned") {
		c->pending_removed.push_back(Json().str("kanal", m.target).done());
		return;
	}
	if (m.type == "ended" || m.type == "gift_received")
		return;
	std::string text = m.text;
	// The plugin's own reply comes back as a channel message; its card is already shown.
	if (m.owner && m.type == "text") {
		const auto it = std::find(c->sent.begin(), c->sent.end(), text);
		if (it != c->sent.end()) {
			c->sent.erase(it);
			return;
		}
	}
	if (blocked(st, text, m.author))
		return;
	if (m.type == "text") {
		std::string name;
		const Command cmd = st.commands ? parse_command(text, name) : Command::None;
		if (cmd != Command::None) {
			const auto it = c->last_command.find(name);
			const bool ready = it == c->last_command.end() || c->clock - it->second >= st.cooldown_s;
			if (ready) {
				c->last_command[name] = c->clock;
				const std::string reply = answer(c, cmd);
				if (!st.hide_commands)
					c->pending.push_back(message_json(st, m, "text", text));
				c->pending.push_back(answer_json(m, name, reply));
				if (st.reply_in_chat) {
					const std::string at = !m.author.empty() && m.author[0] == '@' ? m.author : "@" + m.author;
					const std::string line = at + " " + reply;
					if (youtube::Client::shared().send(line)) {
						c->sent.push_back(line.size() > 200 ? line.substr(0, 199) : line);
						while (c->sent.size() > 20)
							c->sent.pop_front();
					}
				}
				blog(LOG_INFO, "[filmanh] Chat: Befehl !%s beantwortet", name.c_str());
				return;
			}
			if (st.hide_commands)
				return;
		} else if (!text.empty() && text[0] == '!' && st.hide_commands) {
			return; // commands for other bots
		}
		if (st.only_members && !m.member && !m.owner && !m.moderator)
			return;
		if (st.hide_links && has_link(text))
			return;
		c->pending.push_back(message_json(st, m, "text", text));
		return;
	}
	// Super Chats, stickers, memberships: always shown (links in the comment are hidden)
	if (st.hide_links && has_link(text))
		text = T("Chat.LinkHidden");
	c->pending.push_back(message_json(st, m, m.type.c_str(), text));
}

// Sample messages for the preview button (no YouTube needed)
std::vector<std::string> sample_messages(Chat *c)
{
	youtube::Message m;
	m.id = "beispiel-" + std::to_string(++c->sample_step);
	std::vector<std::string> out;
	switch (c->sample_step % 6) {
	case 1:
		m.author = "Anna Beispiel";
		m.member = true;
		out.push_back(message_json(c->st, m, "text", T("Chat.Sample.Text1")));
		break;
	case 2: {
		m.author = "Ben";
		out.push_back(message_json(c->st, m, "text", "!filament"));
		out.push_back(answer_json(m, "filament", answer(c, Command::Filament)));
		break;
	}
	case 3:
		m.author = "Clara";
		m.amount = "5,00 €";
		m.tier = 2;
		out.push_back(message_json(c->st, m, "superchat", T("Chat.Sample.SuperChat")));
		break;
	case 4:
		m.author = "Dieter";
		m.level = T("Chat.Sample.Level");
		out.push_back(message_json(c->st, m, "member", ""));
		break;
	case 5:
		m.author = "Eva";
		m.moderator = true;
		out.push_back(message_json(c->st, m, "text", T("Chat.Sample.Text2")));
		break;
	default:
		m.author = "Fritz";
		m.count = 5;
		m.level = T("Chat.Sample.Level");
		out.push_back(message_json(c->st, m, "gifting", ""));
		break;
	}
	return out;
}

// ---------- Tick (graphics thread) ----------

void chat_tick(void *data, float seconds)
{
	auto *c = static_cast<Chat *>(data);
	bool resized = false;
	{
		std::lock_guard<std::mutex> lock(c->mutex);
		if (c->settings_changed) {
			resized = c->st.width != c->settings.width || c->st.height != c->settings.height;
			c->st = c->settings;
			c->settings_changed = false;
		}
	}
	if (resized)
		c->page.set_size(c->st.width, c->st.height);
	c->page.tick(seconds);
	c->clock += seconds;

	youtube::Client &yt = youtube::Client::shared();
	// Refresh the properties when the connection state changes
	const uint64_t lg = auto_live_generation();
	if (const uint64_t g = yt.generation(); g != c->yt_generation || lg != c->live_generation) {
		c->yt_generation = g;
		c->live_generation = lg;
		obs_source_update_properties(c->source);
	}
	// Don't show old messages when the source is created
	if (!c->seq_ready) {
		c->seq = yt.last_seq();
		c->seq_ready = true;
	}
	for (const auto &m : yt.messages_since(c->seq)) {
		c->seq = std::max(c->seq, m.seq);
		handle(c, m);
	}
	if (c->sample.exchange(false))
		for (auto &j : sample_messages(c))
			c->pending.push_back(std::move(j));
	if (c->pending.size() > kPendingMax)
		c->pending.erase(c->pending.begin(), c->pending.end() - kPendingMax);

	if (c->page.ready() && (!c->pending.empty() || !c->pending_removed.empty())) {
		if (!c->pending.empty()) {
			std::string list = "[";
			for (size_t i = 0; i < c->pending.size(); i++)
				list += (i ? "," : "") + c->pending[i];
			c->page.send("filmanhChat", Json().raw("stil", style_json(c->st)).raw("nachrichten", list + "]").done());
			c->pending.clear();
		}
		if (!c->pending_removed.empty()) {
			std::string list = "[";
			for (size_t i = 0; i < c->pending_removed.size(); i++)
				list += (i ? "," : "") + c->pending_removed[i];
			c->page.send("filmanhChatWeg", Json().raw("weg", list + "]").done());
			c->pending_removed.clear();
		}
	}

	// Look up the print file for !kosten while printing
	Client &client = Client::shared();
	const auto snap = client.snapshot();
	const bool fresh = snap && (client.status().link == Link::Online || now_ms() - snap->received_ms < kStaleMs);
	const filmanh::Printer *p = fresh ? snap->pick(c->st.serial, c->recent) : nullptr;
	if (p && p->connected && p->printing())
		c->recent = p->serial;
	if (c->job_pending.valid() && c->job_pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
		try {
			JobInfo got = c->job_pending.get();
			if (got.found)
				c->job = std::move(got);
		} catch (...) {
		}
	}
	c->scan_timer += seconds;
	const int layers = p && p->total_layers ? *p->total_layers : 0;
	if (layers != c->job_layers) {
		c->job = {};
		c->job_layers = layers;
		c->scan_timer = kScanSeconds;
	}
	if (c->st.commands && p && p->connected && p->printing() && layers > 0 && !c->job_pending.valid() &&
	    c->scan_timer >= kScanSeconds) {
		c->scan_timer = 0;
		filmanh::JobQuery q;
		q.total_layers = layers;
		q.earliest_ms = now_ms() - kSearchBackMs;
		q.job_id = p->current_print() ? p->current_print()->job_id : 0;
		try {
			c->job_pending = std::async(std::launch::async, lookup_job, q);
		} catch (...) {
		}
	}
}

// ---------- Settings ----------

std::vector<std::string> split_words(const std::string &s)
{
	std::vector<std::string> out;
	std::string cur;
	for (char ch : s + ",") {
		if (ch == ',' || ch == '\n' || ch == ';') {
			cur = lower(trim(cur));
			if (!cur.empty())
				out.push_back(cur);
			cur.clear();
		} else {
			cur += ch;
		}
	}
	return out;
}

void chat_update(void *data, obs_data_t *s)
{
	auto *c = static_cast<Chat *>(data);
	Settings st;
	st.client_id = trim(obs_data_get_string(s, "yt_client_id"));
	st.yt.budget_units = int(std::clamp<long long>(obs_data_get_int(s, "yt_budget"), 500, 10000));
	st.yt.expected_hours = double(std::clamp<long long>(obs_data_get_int(s, "yt_hours"), 1, 24));
	st.yt.video_id = trim(obs_data_get_string(s, "yt_video_id"));
	st.yt.write_access = obs_data_get_bool(s, "yt_write");
	st.width = uint32_t(std::clamp<long long>(obs_data_get_int(s, "width"), 200, 3840));
	st.height = uint32_t(std::clamp<long long>(obs_data_get_int(s, "height"), 150, 2160));
	st.max_messages = int(std::clamp<long long>(obs_data_get_int(s, "max_messages"), 1, 30));
	st.visible_s = int(std::clamp<long long>(obs_data_get_int(s, "visible_s"), 0, 600));
	st.scale = int(std::clamp<long long>(obs_data_get_int(s, "scale"), 50, 200));
	st.avatars = obs_data_get_bool(s, "avatars");
	st.badges = obs_data_get_bool(s, "badges");
	st.accent = rgb_from_obs(obs_data_get_int(s, "accent"));
	st.hide_links = obs_data_get_bool(s, "hide_links");
	st.hide_commands = obs_data_get_bool(s, "hide_commands");
	st.only_members = obs_data_get_bool(s, "only_members");
	st.blocked = split_words(obs_data_get_string(s, "blocked"));
	st.commands = obs_data_get_bool(s, "commands");
	st.cooldown_s = int(std::clamp<long long>(obs_data_get_int(s, "cooldown_s"), 0, 600));
	st.reply_in_chat = obs_data_get_bool(s, "reply_in_chat");
	st.serial = obs_data_get_string(s, "printer");
	AutoLiveSettings &live = st.live;
	live.enabled = obs_data_get_bool(s, "auto_live");
	live.serial = obs_data_get_string(s, "live_printer");
	live.min_minutes = int(std::clamp<long long>(obs_data_get_int(s, "live_min"), 0, 600));
	live.privacy = obs_data_get_string(s, "live_privacy");
	// Empty field = default text, so the template can be restored without resetting the whole source.
	live.title = trim(obs_data_get_string(s, "live_title"));
	if (live.title.empty())
		live.title = T("AutoLive.Default.Title");
	live.description = obs_data_get_string(s, "live_description");
	if (trim(live.description).empty())
		live.description = T("AutoLive.Default.Description");
	live.thumbnail = obs_data_get_bool(s, "live_thumbnail");
	live.logo = trim(obs_data_get_string(s, "live_logo"));
	live.manual = obs_data_get_bool(s, "live_manual");
	live.testing_project = obs_data_get_bool(s, "yt_testing");
	auto_live_configure(c, live);
	youtube::Client::shared().configure(st.yt);
	std::lock_guard<std::mutex> lock(c->mutex);
	c->settings = std::move(st);
	c->settings_changed = true;
}

void chat_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "yt_budget", 9000);
	obs_data_set_default_int(s, "yt_hours", 4);
	obs_data_set_default_bool(s, "yt_write", false);
	obs_data_set_default_int(s, "width", 520);
	obs_data_set_default_int(s, "height", 640);
	obs_data_set_default_int(s, "max_messages", 8);
	obs_data_set_default_int(s, "visible_s", 90);
	obs_data_set_default_int(s, "scale", 100);
	obs_data_set_default_bool(s, "avatars", true);
	obs_data_set_default_bool(s, "badges", true);
	obs_data_set_default_int(s, "accent", 0xFFFF9C7C); // #7C9CFF (OBS stores colors as ABGR)
	obs_data_set_default_bool(s, "hide_links", true);
	obs_data_set_default_bool(s, "hide_commands", true);
	obs_data_set_default_bool(s, "only_members", false);
	obs_data_set_default_string(s, "blocked", "");
	obs_data_set_default_bool(s, "commands", true);
	obs_data_set_default_int(s, "cooldown_s", 20);
	obs_data_set_default_bool(s, "reply_in_chat", false);
	obs_data_set_default_string(s, "printer", "");
	obs_data_set_default_bool(s, "yt_testing", true);
	obs_data_set_default_bool(s, "auto_live", false);
	obs_data_set_default_string(s, "live_printer", "");
	obs_data_set_default_int(s, "live_min", 10);
	obs_data_set_default_string(s, "live_privacy", "public");
	obs_data_set_default_string(s, "live_title", T("AutoLive.Default.Title"));
	obs_data_set_default_string(s, "live_description", T("AutoLive.Default.Description"));
	obs_data_set_default_bool(s, "live_thumbnail", true);
	obs_data_set_default_string(s, "live_logo", "");
	obs_data_set_default_bool(s, "live_manual", true);
}

bool login_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	auto *c = static_cast<Chat *>(data);
	obs_data_t *s = obs_source_get_settings(c->source);
	const std::string id = trim(obs_data_get_string(s, "yt_client_id"));
	const std::string secret = trim(obs_data_get_string(s, "yt_client_secret"));
	// Never keep the secret in the scene settings; it goes to the Keychain.
	obs_data_erase(s, "yt_client_secret");
	obs_data_release(s);
	youtube::Client::shared().sign_in(id, secret);
	return true;
}

bool logout_clicked(obs_properties_t *, obs_property_t *, void *)
{
	youtube::Client::shared().sign_out();
	return true;
}

bool setup_key_clicked(obs_properties_t *, obs_property_t *, void *)
{
	auto_live_setup_key();
	return false; // the result refreshes the properties itself
}

bool sample_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	static_cast<Chat *>(data)->sample = true;
	return false;
}

void add_info(obs_properties_t *props, const char *key, const std::string &text,
	      obs_text_info_type type = OBS_TEXT_INFO_NORMAL)
{
	obs_property_t *p = obs_properties_add_text(props, key, text.c_str(), OBS_TEXT_INFO);
	obs_property_text_set_info_type(p, type);
	obs_property_text_set_info_word_wrap(p, true);
}

std::string state_text(const youtube::Status &st, obs_text_info_type &type)
{
	using youtube::State;
	type = OBS_TEXT_INFO_NORMAL;
	std::string out;
	switch (st.state) {
	case State::NotConfigured: out = T("Chat.State.NotConfigured"); break;
	case State::SigningIn: out = T("Chat.State.SigningIn"); break;
	case State::Idle: out = T("Chat.State.Idle"); break;
	case State::Searching: out = T("Chat.State.Searching"); break;
	case State::Connected: out = fill(T("Chat.State.Connected"), {{"title", st.detail}}); break;
	case State::ChatEnded: out = T("Chat.State.Ended"); break;
	case State::QuotaExhausted:
		out = T("Chat.State.Quota");
		type = OBS_TEXT_INFO_WARNING;
		break;
	case State::Revoked:
		out = T("Chat.State.Revoked");
		type = OBS_TEXT_INFO_ERROR;
		break;
	case State::Error:
		out = fill(T("Chat.State.Error"), {{"detail", st.detail}});
		type = OBS_TEXT_INFO_WARNING;
		break;
	}
	if (!st.message.empty())
		out = st.message + " " + out;
	out += " " + fill(T("Chat.State.Quota.Line"),
			  {{"used", std::to_string(st.units_today)}, {"budget", std::to_string(st.budget)}});
	if (st.state == State::Connected && st.interval_s > 0)
		out += " " + fill(T("Chat.State.Interval"), {{"s", std::to_string(int(st.interval_s + 0.5))}});
	return out;
}

obs_properties_t *chat_properties(void *data)
{
	auto *c = static_cast<Chat *>(data);
	const youtube::Status yst = youtube::Client::shared().status();
	const auto snap = Client::shared().snapshot();
	std::string serial;
	{
		std::lock_guard<std::mutex> lock(c->mutex);
		serial = c->settings.serial;
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	// ---------- YouTube connection ----------
	obs_properties_t *conn = obs_properties_create();
	obs_text_info_type type;
	const std::string state = state_text(yst, type);
	add_info(conn, "yt_status", state, type);
	const bool signed_in = yst.state != youtube::State::NotConfigured && yst.state != youtube::State::Revoked &&
			       yst.state != youtube::State::SigningIn;
	if (!signed_in) {
		obs_properties_add_text(conn, "yt_client_id", T("Chat.ClientId"), OBS_TEXT_DEFAULT);
		obs_properties_add_text(conn, "yt_client_secret", T("Chat.ClientSecret"), OBS_TEXT_PASSWORD);
		obs_properties_add_bool(conn, "yt_write", T("Chat.Write"));
		if (yst.state != youtube::State::SigningIn)
			obs_properties_add_button2(conn, "yt_login", T("Chat.Login"), login_clicked, c);
		add_info(conn, "yt_help", T("Chat.LoginHelp"));
	} else {
		obs_properties_add_button2(conn, "yt_logout", T("Chat.Logout"), logout_clicked, c);
		if (!yst.can_write)
			add_info(conn, "yt_write_help", T("Chat.WriteHelp"));
	}
	obs_properties_add_text(conn, "yt_video_id", T("Chat.VideoId"), OBS_TEXT_DEFAULT);
	p = obs_properties_add_int_slider(conn, "yt_budget", T("Chat.Budget"), 500, 10000, 500);
	obs_property_int_set_suffix(p, T("Chat.Units"));
	p = obs_properties_add_int_slider(conn, "yt_hours", T("Chat.Hours"), 1, 24, 1);
	obs_property_int_set_suffix(p, " h");
	add_info(conn, "yt_budget_help", T("Chat.BudgetHelp"));
	obs_properties_add_bool(conn, "yt_testing", T("AutoLive.Testing"));
	obs_properties_add_group(props, "group_youtube", T("Chat.Group.YouTube"), OBS_GROUP_NORMAL, conn);

	// ---------- Auto go-live ----------
	obs_properties_t *live = obs_properties_create();
	{
		AutoLiveSettings ls;
		{
			std::lock_guard<std::mutex> lock(c->mutex);
			ls = c->settings.live;
		}
		const AutoLiveInfo info = auto_live_info(ls);
		add_info(live, "live_status", info.text,
			 info.level >= 2   ? OBS_TEXT_INFO_ERROR
			 : info.level == 1 ? OBS_TEXT_INFO_WARNING
					   : OBS_TEXT_INFO_NORMAL);
		// Only a specific printer, no "Automatic" entry
		p = obs_properties_add_list(live, "live_printer", T("Printer"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, T("AutoLive.Printer.Choose"), "");
		bool found = ls.serial.empty();
		const filmanh::Printer *chosen = nullptr;
		if (snap)
			for (const auto &pr : snap->printers) {
				std::string label = pr.name.empty() ? pr.serial : pr.name;
				if (!pr.model.empty() && pr.model != label)
					label += " (" + pr.model + ")";
				obs_property_list_add_string(p, label.c_str(), pr.serial.c_str());
				if (pr.serial == ls.serial) {
					found = true;
					chosen = &pr;
				}
			}
		if (!found)
			obs_property_list_add_string(p, fill(T("Printer.Missing"), {{"serial", ls.serial}}).c_str(),
						     ls.serial.c_str());
		p = obs_properties_add_int_slider(live, "live_min", T("AutoLive.MinMinutes"), 0, 240, 5);
		obs_property_int_set_suffix(p, " min");
		p = obs_properties_add_list(live, "live_privacy", T("AutoLive.Privacy"), OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(p, T("AutoLive.Privacy.Public"), "public");
		obs_property_list_add_string(p, T("AutoLive.Privacy.Unlisted"), "unlisted");
		obs_property_list_add_string(p, T("AutoLive.Privacy.Private"), "private");
		obs_properties_add_text(live, "live_title", T("AutoLive.Title"), OBS_TEXT_DEFAULT);
		// Title preview with the selected printer and its current print, or a sample name
		{
			std::string model = chosen ? chosen->model : "H2C";
			if (model.rfind("Bambu Lab ", 0) == 0)
				model.erase(0, 10);
			const std::string name = chosen && !chosen->name.empty() ? chosen->name : model;
			const std::string job = chosen && chosen->printing() && !chosen->job.empty()
							? auto_live_job_name(chosen->job)
							: T("AutoLive.SampleJob");
			add_info(live, "live_title_sample",
				 fill(T("AutoLive.TitleSample"), {{"title", auto_live_fill(ls.title, model, name, job, "", "")}}));
		}
		obs_properties_add_text(live, "live_description", T("AutoLive.Description"), OBS_TEXT_MULTILINE);
		obs_properties_add_bool(live, "live_thumbnail", T("AutoLive.Thumbnail"));
		obs_properties_add_path(live, "live_logo", T("AutoLive.Logo"), OBS_PATH_FILE, T("AutoLive.Logo.Filter"),
					nullptr);
		obs_properties_add_bool(live, "live_manual", T("AutoLive.Manual"));
		obs_properties_add_button2(live, "live_setup_key", T("AutoLive.SetupKey"), setup_key_clicked, c);
		add_info(live, "live_help", T("AutoLive.Help"));
	}
	obs_properties_add_group(props, "auto_live", T("AutoLive.Group"), OBS_GROUP_CHECKABLE, live);

	// ---------- Appearance ----------
	obs_properties_t *look = obs_properties_create();
	obs_properties_add_button2(look, "sample", T("Chat.Sample"), sample_clicked, c);
	p = obs_properties_add_int(look, "width", T("Chat.Width"), 200, 3840, 10);
	obs_property_int_set_suffix(p, " px");
	p = obs_properties_add_int(look, "height", T("Chat.Height"), 150, 2160, 10);
	obs_property_int_set_suffix(p, " px");
	obs_properties_add_int_slider(look, "max_messages", T("Chat.MaxMessages"), 1, 30, 1);
	p = obs_properties_add_int_slider(look, "visible_s", T("Chat.Visible"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	p = obs_properties_add_int_slider(look, "scale", T("Ads.Scale"), 50, 200, 5);
	obs_property_int_set_suffix(p, " %");
	obs_properties_add_bool(look, "avatars", T("Chat.Avatars"));
	obs_properties_add_bool(look, "badges", T("Chat.Badges"));
	obs_properties_add_color(look, "accent", T("Look.Accent"));
	obs_properties_add_group(props, "group_chat_look", T("Group.Look"), OBS_GROUP_NORMAL, look);

	// ---------- Filters ----------
	obs_properties_t *filter = obs_properties_create();
	obs_properties_add_bool(filter, "hide_links", T("Chat.HideLinks"));
	obs_properties_add_bool(filter, "hide_commands", T("Chat.HideCommands"));
	obs_properties_add_bool(filter, "only_members", T("Chat.OnlyMembers"));
	obs_properties_add_text(filter, "blocked", T("Chat.Blocked"), OBS_TEXT_MULTILINE);
	obs_properties_add_group(props, "group_filter", T("Chat.Group.Filter"), OBS_GROUP_NORMAL, filter);

	// ---------- Commands ----------
	obs_properties_t *cmds = obs_properties_create();
	add_printer_list(cmds, snap.get(), serial);
	p = obs_properties_add_int_slider(cmds, "cooldown_s", T("Chat.Cooldown"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(cmds, "reply_in_chat", T("Chat.ReplyInChat"));
	add_info(cmds, "commands_help", T("Chat.CommandsHelp"));
	obs_properties_add_group(props, "commands", T("Chat.Group.Commands"), OBS_GROUP_CHECKABLE, cmds);
	return props;
}

// ---------- Lifecycle ----------

void *chat_create(obs_data_t *settings, obs_source_t *source)
{
	auto *c = new Chat();
	c->source = source;
	chat_update(c, settings);
	c->st = c->settings;
	c->page.create(source, "FilMaNH Chat", "werbung/chat.html", c->st.width, c->st.height);
	return c;
}

void chat_destroy(void *data)
{
	auto *c = static_cast<Chat *>(data);
	auto_live_forget(c);
	c->page.destroy();
	if (c->job_pending.valid())
		c->job_pending.wait();
	delete c;
}

} // namespace

void register_chat_source()
{
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB;
	info.icon_type = OBS_ICON_TYPE_TEXT;
	info.get_name = [](void *) { return T("Chat.SourceName"); };
	info.create = chat_create;
	info.destroy = chat_destroy;
	info.update = chat_update;
	info.get_defaults = chat_defaults;
	info.get_properties = chat_properties;
	info.get_width = [](void *data) -> uint32_t { return static_cast<Chat *>(data)->page.width(); };
	info.get_height = [](void *data) -> uint32_t { return static_cast<Chat *>(data)->page.height(); };
	info.video_tick = chat_tick;
	info.video_render = [](void *data, gs_effect_t *) { static_cast<Chat *>(data)->page.render(); };
	info.enum_active_sources = [](void *data, obs_source_enum_proc_t cb, void *param) {
		static_cast<Chat *>(data)->page.enumerate(cb, param);
	};
	info.enum_all_sources = info.enum_active_sources;
	obs_register_source(&info);
}
