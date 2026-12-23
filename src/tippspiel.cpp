#include "tippspiel.h"

#include <obs-module.h>

#include "print-key.h"
#include "settings-store.h"
#include "source-common.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <vector>

namespace filmanh_obs::tipps {

namespace {

constexpr int kClosesAtPercent = 50;          // tips count until half the print
constexpr size_t kMaxTips = 5000;
constexpr int64_t kMaxAheadMs = 7LL * 24 * 3600 * 1000;
constexpr int64_t kTickMs = 500;
constexpr int64_t kSaveGapMs = 3000;

struct Tip {
	std::string channel, name, msg_id;
	int64_t end_ms = 0, at_ms = 0;
};

std::mutex mutex;
bool loaded = false;
int64_t job = 0;      // print the tips belong to (0 = none) …
int64_t job_start = 0; // … and its start: FilMaNH reuses the number of a deleted print
bool open_now = false;
int64_t forecast_ms = 0; // FilMaNH's predicted end
std::vector<Tip> tips;
bool dirty = false;
int64_t saved_ms = 0, ticked_ms = 0, enabled_ms = 0;
bool enabled_cache = true;
bool was_printing = false; // the game's print was running at the last tick

std::string file()
{
	if (const char *f = getenv("FILMANH_OBS_PAIRING_FILE")) // tests: never the real configuration
		return std::string(f) + ".tipps";
	char *path = obs_module_config_path("tippspiel.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

void load_locked()
{
	loaded = true;
	const std::string f = file();
	obs_data_t *d = f.empty() ? nullptr : obs_data_create_from_json_file_safe(f.c_str(), ".bak");
	if (!d)
		return;
	job = obs_data_get_int(d, "nummer");
	job_start = obs_data_get_int(d, "beginn_ms");
	obs_data_array_t *a = obs_data_get_array(d, "tipps");
	for (size_t i = 0, n = a ? obs_data_array_count(a) : 0; i < n && tips.size() < kMaxTips; i++) {
		obs_data_t *t = obs_data_array_item(a, i);
		Tip tip{obs_data_get_string(t, "kanal"), obs_data_get_string(t, "name"), obs_data_get_string(t, "id"),
			obs_data_get_int(t, "ende_ms"), obs_data_get_int(t, "am_ms")};
		if (tip.end_ms > 0)
			tips.push_back(std::move(tip));
		obs_data_release(t);
	}
	obs_data_array_release(a);
	obs_data_release(d);
}

void save_locked(int64_t now)
{
	dirty = false;
	saved_ms = now;
	const std::string f = file();
	if (f.empty())
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_int(d, "nummer", job);
	obs_data_set_int(d, "beginn_ms", job_start);
	obs_data_array_t *a = obs_data_array_create();
	for (const Tip &tip : tips) {
		obs_data_t *t = obs_data_create();
		obs_data_set_string(t, "kanal", tip.channel.c_str());
		obs_data_set_string(t, "name", tip.name.c_str());
		obs_data_set_string(t, "id", tip.msg_id.c_str());
		obs_data_set_int(t, "ende_ms", tip.end_ms);
		obs_data_set_int(t, "am_ms", tip.at_ms);
		obs_data_array_push_back(a, t);
		obs_data_release(t);
	}
	obs_data_set_array(d, "tipps", a);
	obs_data_array_release(a);
	if (!obs_data_save_json_safe(d, f.c_str(), ".tmp", ".bak"))
		blog(LOG_WARNING, "[filmanh] Tippspiel: nicht gespeichert");
	obs_data_release(d);
}

// Digits from position i on; -1 = none
int number(const std::string &s, size_t &i)
{
	int v = -1;
	while (i < s.size() && std::isdigit((unsigned char)s[i]) && v < 100000)
		v = (v < 0 ? 0 : v * 10) + (s[i++] - '0');
	return v;
}

const Tip *closest(int64_t to)
{
	const Tip *best = nullptr;
	for (const Tip &t : tips)
		if (!best || std::llabs(t.end_ms - to) < std::llabs(best->end_ms - to) ||
		    (std::llabs(t.end_ms - to) == std::llabs(best->end_ms - to) && t.at_ms < best->at_ms))
			best = &t;
	return best;
}

bool this_print(int64_t id, int64_t started_ms)
{
	return id > 0 && id == job && same_start(started_ms, job_start);
}

} // namespace

std::string clock(int64_t ms)
{
	const std::time_t t = std::time_t(ms / 1000);
	std::tm tm = {};
	localtime_r(&t, &tm);
	char buf[16];
	std::strftime(buf, sizeof(buf), "%H:%M", &tm);
	return buf;
}

bool is_command(const std::string &text)
{
	std::string s;
	for (char c : text.substr(0, 16))
		s += char(std::tolower((unsigned char)c));
	const size_t i = s.find_first_not_of(' ');
	if (i == std::string::npos)
		return false;
	for (const char *cmd : {"!tipp", "!tip", "!guess"}) {
		const size_t n = std::char_traits<char>::length(cmd);
		if (s.compare(i, n, cmd) == 0 && (i + n == s.size() || s[i + n] == ' '))
			return true;
	}
	return false;
}

std::optional<int64_t> parse(const std::string &text, int64_t now)
{
	std::string s;
	for (char c : text)
		s += char(std::tolower((unsigned char)c));
	size_t i = s.find_first_not_of(' ');
	if (i == std::string::npos || s[i] != '!')
		return std::nullopt;
	bool command = false;
	for (const char *cmd : {"!tipp", "!tip", "!guess"}) {
		const size_t n = std::char_traits<char>::length(cmd);
		if (s.compare(i, n, cmd) == 0 && (i + n == s.size() || s[i + n] == ' ')) {
			i += n;
			command = true;
			break;
		}
	}
	if (!command)
		return std::nullopt;
	auto skip = [&] {
		while (i < s.size() && s[i] == ' ')
			i++;
	};
	skip();
	bool relative = false;
	if (i < s.size() && s[i] == '+') {
		relative = true;
		i++;
		skip();
	} else if (s.compare(i, 3, "in ") == 0) {
		relative = true;
		i += 3;
		skip();
	}
	const int a = number(s, i);
	if (a < 0)
		return std::nullopt;
	int hours = a, minutes = 0;
	if (i < s.size() && (s[i] == ':' || s[i] == '.' || s[i] == 'h')) {
		relative = relative || s[i] == 'h';
		i++;
		const int b = number(s, i);
		if (b > 59)
			return std::nullopt;
		minutes = std::max(0, b);
	} else if (i < s.size() && s[i] == 'm') {
		relative = true;
		hours = 0;
		minutes = a;
	}
	// Words after it ("min", "uhr", "h") are fine
	while (i < s.size() && std::isalpha((unsigned char)s[i]))
		i++;
	skip();
	if (i < s.size())
		return std::nullopt;
	if (relative) {
		const int64_t ms = (int64_t(hours) * 60 + minutes) * 60000;
		return ms >= 60000 && ms <= kMaxAheadMs ? std::optional<int64_t>(now + ms) : std::nullopt;
	}
	if (hours > 23)
		return std::nullopt;
	// Clock time: the next time it is that late here
	const std::time_t t = std::time_t(now / 1000);
	std::tm tm = {};
	localtime_r(&t, &tm);
	tm.tm_hour = hours;
	tm.tm_min = minutes;
	tm.tm_sec = 0;
	tm.tm_isdst = -1;
	int64_t end = int64_t(std::mktime(&tm)) * 1000;
	if (end <= now) {
		tm.tm_mday += 1;
		tm.tm_isdst = -1;
		end = int64_t(std::mktime(&tm)) * 1000;
	}
	return end;
}

bool enabled()
{
	const int64_t now = now_ms();
	std::lock_guard<std::mutex> lock(mutex);
	if (now - enabled_ms > 2000) {
		enabled_ms = now;
		obs_data_t *s = settings::effective(settings::kChat);
		enabled_cache = obs_data_get_bool(s, "tippspiel");
		obs_data_release(s);
	}
	return enabled_cache;
}

void tick(const filmanh::Printer *p)
{
	const bool on = enabled();
	const int64_t now = now_ms();
	std::lock_guard<std::mutex> lock(mutex);
	if (now - ticked_ms < kTickMs)
		return;
	ticked_ms = now;
	if (!loaded)
		load_locked();
	const filmanh::PrintInfo *pr = p && p->printing() ? p->current_print() : nullptr;
	if (on && pr && pr->job_id > 0 && !this_print(pr->job_id, pr->started_ms)) {
		job = pr->job_id;
		job_start = pr->started_ms;
		tips.clear();
		dirty = true;
		blog(LOG_INFO, "[filmanh] Tippspiel: neuer Druck, Tipps offen bis %d %%", kClosesAtPercent);
	}
	if (pr && pr->job_id == job && pr->started_ms > 0) // known only now, or corrected a little by FilMaNH
		job_start = this_print(pr->job_id, pr->started_ms) ? pr->started_ms : job_start;
	const bool current = pr && this_print(pr->job_id, pr->started_ms);
	open_now = on && current && (!p->percent || *p->percent < kClosesAtPercent);
	// The print ended: say how it went (without names: the log may be shared)
	if (was_printing && !pr && p && p->state == "FINISH" && !tips.empty()) {
		const Tip *t = closest(now);
		blog(LOG_INFO, "[filmanh] Tippspiel: Druck fertig, %zu Tipps, der beste lag %lld min daneben", tips.size(),
		     (long long)(std::llabs(t->end_ms - now) / 60000));
	}
	was_printing = current;
	if (current) {
		const auto left = p->remaining_min_corrected ? p->remaining_min_corrected : p->remaining_min;
		forecast_ms = left && p->state != "PREPARE" ? now + int64_t(*left) * 60000 : 0;
	}
	if (dirty && now - saved_ms >= kSaveGapMs)
		save_locked(now);
}

bool submit(const std::string &message_id, const std::string &channel, const std::string &name, int64_t end_ms)
{
	const int64_t now = now_ms();
	std::lock_guard<std::mutex> lock(mutex);
	if (!open_now || end_ms <= 0)
		return false;
	const std::string who = channel.empty() ? name : channel;
	auto it = std::find_if(tips.begin(), tips.end(), [&](const Tip &t) { return t.channel == who; });
	if (it != tips.end()) { // the last tip counts
		it->end_ms = end_ms;
		it->at_ms = now;
		it->name = name;
		it->msg_id = message_id;
	} else if (tips.size() < kMaxTips) {
		tips.push_back({who, name, message_id, end_ms, now});
		blog(LOG_INFO, "[filmanh] Tippspiel: %zu Tipps", tips.size());
	} else {
		return false;
	}
	dirty = true;
	return true;
}

void remove_message(const std::string &message_id)
{
	std::lock_guard<std::mutex> lock(mutex);
	const auto n = std::erase_if(tips, [&](const Tip &t) { return !message_id.empty() && t.msg_id == message_id; });
	dirty = dirty || n > 0;
}

void remove_channel(const std::string &channel)
{
	std::lock_guard<std::mutex> lock(mutex);
	const auto n = std::erase_if(tips, [&](const Tip &t) { return !channel.empty() && t.channel == channel; });
	dirty = dirty || n > 0;
}

std::optional<Standing> standing(int64_t job_id, int64_t started_ms)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (!this_print(job_id, started_ms))
		return std::nullopt;
	Standing s;
	s.open = open_now;
	s.count = int(tips.size());
	if (const Tip *t = forecast_ms ? closest(forecast_ms) : nullptr) {
		s.leader = t->name;
		s.leader_guess = clock(t->end_ms);
	}
	return s;
}

std::optional<Result> winner(int64_t job_id, int64_t started_ms, int64_t end_ms)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (!loaded)
		load_locked();
	if (!this_print(job_id, started_ms) || end_ms <= 0)
		return std::nullopt;
	const Tip *t = closest(end_ms);
	if (!t)
		return std::nullopt;
	return Result{t->name, clock(t->end_ms), int(std::llabs(t->end_ms - end_ms) / 60000)};
}

} // namespace filmanh_obs::tipps
