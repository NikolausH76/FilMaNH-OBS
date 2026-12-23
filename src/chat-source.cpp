// "FilMaNH Chat" source: YouTube live chat rendered by a private browser source (data/werbung/chat.html), plus chat
// commands answered with FilMaNH data. Commands only display data, they never control the printer.

#include <obs-module.h>

#include "chat-source.h"
#include "auto-live.h"
#include "filmanh-client.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"
#include "spot-common.h"
#include "tippspiel.h"
#include "umfrage.h"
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
	uint64_t poll_seen = 0; // state of the poll this page has (umfrage.h)
	// Print file, for !kosten
	filmanh::CancelFlag cancel = filmanh::make_cancel();
	std::future<JobInfo> job_pending;
	JobInfo job;
	int job_layers = 0;
	double scan_timer = kScanSeconds;
	int sample_step = 0;
};

// Shared by all chat sources (one per scene is possible); graphics thread only
std::deque<std::string> sent;         // own replies come back as messages; don't show them twice
std::deque<std::string> replied_to;   // messages already answered in the YouTube chat

void remember(std::deque<std::string> &list, const std::string &value)
{
	list.push_back(value);
	while (list.size() > 50)
		list.pop_front();
}

bool known(const std::deque<std::string> &list, const std::string &value)
{
	return std::find(list.begin(), list.end(), value) != list.end();
}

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
	if (out.empty() && cmd == Command::Time && f.preparing)
		return T("Chat.Answer.Preparing"); // the time left is only reliable once the print runs
	return out.empty() ? T("Chat.Answer.NoData") : out;
}

// ---------- Filters ----------

// Also Ä, Ö, Ü, É … (U+00C0–U+00DE)
std::string lower(const std::string &s)
{
	std::string out;
	for (char ch : s) {
		const auto u = static_cast<unsigned char>(ch);
		if (!out.empty() && static_cast<unsigned char>(out.back()) == 0xC3 && u >= 0x80 && u <= 0x9E && u != 0x97)
			out += char(u + 0x20);
		else
			out += u < 0x80 ? char(std::tolower(u)) : ch;
	}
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
		.str("sprache", std::string(obs_get_locale()).rfind("de", 0) == 0 ? "de" : "en")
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
		tipps::remove_message(m.target);
		return;
	}
	if (m.type == "banned") {
		c->pending_removed.push_back(Json().str("kanal", m.target).done());
		tipps::remove_channel(m.target);
		return;
	}
	if (m.type == "ended" || m.type == "gift_received")
		return;
	std::string text = m.text;
	// The plugin's own reply comes back as a channel message; its card is already shown.
	if (m.owner && m.type == "text" && known(sent, text))
		return;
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
				if (st.reply_in_chat && !known(replied_to, m.id)) {
					const std::string at = !m.author.empty() && m.author[0] == '@' ? m.author : "@" + m.author;
					const std::string line = at + " " + reply;
					if (youtube::Client::shared().send(line)) {
						remember(sent, youtube::chat_text(line));
						remember(replied_to, m.id);
					}
				}
				blog(LOG_INFO, "[filmanh] Chat: Befehl !%s beantwortet", name.c_str());
				return;
			}
			if (st.hide_commands)
				return;
		} else if (tipps::enabled() && tipps::is_command(text)) {
			// Guessing game (tippspiel.cpp): a short card instead of the message; filtered like any message
			if (st.only_members && !m.member && !m.owner && !m.moderator)
				return;
			const auto end = tipps::parse(text, now_ms());
			std::string reply = T("Chat.Tip.HowTo");
			if (end && tipps::submit(m.id, m.channel, m.author, *end))
				reply = fill(T("Chat.Tip.Noted"), {{"zeit", tipps::clock(*end)}});
			else if (end)
				reply = T("Chat.Tip.Closed");
			if (!st.hide_commands)
				c->pending.push_back(message_json(st, m, "text", text));
			c->pending.push_back(answer_json(m, "tipp", reply));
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
	if (c->page.tick(seconds))
		c->poll_seen = 0; // the page reloaded
	c->clock += seconds;

	youtube::Client &yt = youtube::Client::shared();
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
	tipps::tick(p);
	umfrage::tick(p ? snap.get() : nullptr, p);
	if (c->page.ready())
		if (const std::string poll = umfrage::news(c->poll_seen); !poll.empty())
			c->page.send("filmanhUmfrage", poll);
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
			c->job_pending = std::async(std::launch::async, lookup_job, q, c->cancel);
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

void chat_apply(void *data, obs_data_t *s)
{
	auto *c = static_cast<Chat *>(data);
	Settings st;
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
	std::lock_guard<std::mutex> lock(c->mutex);
	c->settings = std::move(st);
	c->settings_changed = true;
}

void chat_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	chat_apply(data, s);
	obs_data_release(s);
}

void chat_defaults(obs_data_t *s)
{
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
	obs_data_set_default_bool(s, "tippspiel", true);
	obs_data_set_default_bool(s, "umfragen", false);
	obs_data_set_default_string(s, "printer", "@");
}

bool sample_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	static_cast<Chat *>(data)->sample = true;
	return false;
}

// Settings in the FilMaNH window
obs_properties_t *chat_settings(void *data)
{
	auto *c = static_cast<Chat *>(data);
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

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
	obs_properties_add_group(props, "group_chat_look", T("Group.Look"), OBS_GROUP_NORMAL, look);

	obs_properties_t *filter = obs_properties_create();
	obs_properties_add_bool(filter, "hide_links", T("Chat.HideLinks"));
	obs_properties_add_bool(filter, "hide_commands", T("Chat.HideCommands"));
	obs_properties_add_bool(filter, "only_members", T("Chat.OnlyMembers"));
	obs_properties_add_text(filter, "blocked", T("Chat.Blocked"), OBS_TEXT_MULTILINE);
	obs_properties_add_group(props, "group_filter", T("Chat.Group.Filter"), OBS_GROUP_NORMAL, filter);

	obs_properties_t *cmds = obs_properties_create();
	p = obs_properties_add_int_slider(cmds, "cooldown_s", T("Chat.Cooldown"), 0, 600, 5);
	obs_property_int_set_suffix(p, " s");
	obs_properties_add_bool(cmds, "reply_in_chat", T("Chat.ReplyInChat"));
	p = obs_properties_add_text(cmds, "commands_help", T("Chat.CommandsHelp"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "commands", T("Chat.Group.Commands"), OBS_GROUP_CHECKABLE, cmds);

	obs_properties_t *join = obs_properties_create();
	obs_properties_add_bool(join, "tippspiel", T("Chat.Tips"));
	p = obs_properties_add_text(join, "tips_help", T("Chat.TipsHelp"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_bool(join, "umfragen", T("Chat.Polls"));
	p = obs_properties_add_text(join, "polls_help", T("Chat.PollsHelp"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_group(props, "group_join", T("Chat.Group.Join"), OBS_GROUP_NORMAL, join);
	return props;
}

obs_properties_t *chat_properties(void *data)
{
	return source_properties(static_cast<Chat *>(data)->source, settings::kChat);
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
	c->page.destroy();
	c->cancel->store(true);
	if (c->job_pending.valid())
		c->job_pending.wait();
	delete c;
}

} // namespace

void register_chat_source()
{
	settings::register_kind({kSourceId, settings::kChat, chat_defaults, chat_settings});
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
