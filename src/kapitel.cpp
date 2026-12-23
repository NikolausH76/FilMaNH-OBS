#include "kapitel.h"

#include <obs-module.h>

#include "finale.h"
#include "settings-store.h"
#include "source-common.h"
#include "spot-common.h"
#include "youtube-client.h"

#include <algorithm>
#include <cstdlib>
#include <string>
#include <vector>

namespace filmanh_obs::kapitel {

namespace {

constexpr size_t kMaxMarks = 60;
constexpr int64_t kMaxNoteAgeMs = 48LL * 3600 * 1000; // chapters not written by then are dropped
constexpr int64_t kLeftoverWaitMs = 3 * 60 * 1000;    // after the OBS start: the stream may continue in the same video

using Marks = std::vector<youtube::Chapter>;

// Print followed: number (0 = FilMaNH doesn't know it yet) and name
struct Print {
	int64_t id = 0;
	std::string job;
};

// The last stream's moments, kept in a file: OBS closed right after the stream (or crashed) loses nothing, and a
// stream continued in the same video continues its list
struct Note {
	std::string video_id;
	int64_t started_ms = 0;
	bool settled = false; // written (or impossible)
	Print print;
	Marks marks;
};

struct State {
	bool streaming = false;
	int64_t started_ms = 0;
	std::string video_id;
	Marks earlier; // from before an interruption, same video
	int64_t earlier_started_ms = 0;
	Marks marks;
	bool opened_in_print = false; // the first mark only says that this print was already running …
	Print opening_print;          // … this one
	bool continues = false;       // … and `earlier` has it already
	bool dirty = false;
	Print print;
	bool following = false;
	bool first_layer = false, last_layer = false;
	int quarter = 0; // 25/50/75 % already marked
	std::string state;
	int64_t result_at = 0; // finale card: mark it when it shows
} st;

Note note;
Note previous; // as it was when this stream began
bool note_loaded = false;
int64_t first_tick_ms = 0;

std::string note_file()
{
	if (const char *f = getenv("FILMANH_OBS_PAIRING_FILE")) // tests: never the real configuration
		return std::string(f) + ".kapitel";
	char *path = obs_module_config_path("kapitel.json");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

void load_note()
{
	note_loaded = true;
	const std::string file = note_file();
	obs_data_t *d = file.empty() ? nullptr : obs_data_create_from_json_file_safe(file.c_str(), ".bak");
	if (!d)
		return;
	note.video_id = obs_data_get_string(d, "video");
	note.started_ms = obs_data_get_int(d, "beginn_ms");
	note.settled = obs_data_get_bool(d, "erledigt");
	note.print = {obs_data_get_int(d, "nummer"), obs_data_get_string(d, "druck")};
	obs_data_array_t *a = obs_data_get_array(d, "momente");
	for (size_t i = 0, n = a ? obs_data_array_count(a) : 0; i < n && i < kMaxMarks; i++) {
		obs_data_t *o = obs_data_array_item(a, i);
		note.marks.push_back({int64_t(obs_data_get_int(o, "ms")), obs_data_get_string(o, "titel")});
		obs_data_release(o);
	}
	obs_data_array_release(a);
	obs_data_release(d);
	if (note.marks.empty() || now_ms() - note.marks.back().at_ms > kMaxNoteAgeMs)
		note = {};
}

void save_note()
{
	const std::string file = note_file();
	if (file.empty())
		return;
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "video", note.video_id.c_str());
	obs_data_set_int(d, "beginn_ms", note.started_ms);
	obs_data_set_bool(d, "erledigt", note.settled);
	obs_data_set_int(d, "nummer", note.print.id);
	obs_data_set_string(d, "druck", note.print.job.c_str());
	obs_data_array_t *a = obs_data_array_create();
	for (const auto &m : note.marks) {
		obs_data_t *o = obs_data_create();
		obs_data_set_int(o, "ms", m.at_ms);
		obs_data_set_string(o, "titel", m.title.c_str());
		obs_data_array_push_back(a, o);
		obs_data_release(o);
	}
	obs_data_set_array(d, "momente", a);
	obs_data_array_release(a);
	if (!obs_data_save_json_safe(d, file.c_str(), ".tmp", ".bak"))
		blog(LOG_WARNING, "[filmanh] Kapitel: Momente nicht gespeichert");
	obs_data_release(d);
}

bool enabled()
{
	obs_data_t *s = settings::effective(settings::kYouTube);
	const bool on = obs_data_get_bool(s, "yt_chapters");
	obs_data_release(s);
	return on;
}

// The same print? FilMaNH's number arrives a few seconds after the start; until then the name decides.
bool same_print(const Print &a, const Print &b)
{
	if (a.id > 0 && b.id > 0)
		return a.id == b.id;
	return a.job.empty() || b.job.empty() || a.job == b.job;
}

void mark(int64_t at, const std::string &title)
{
	if (st.marks.size() < kMaxMarks && !title.empty()) {
		st.marks.push_back({at, title});
		st.dirty = true;
	}
}

// Whole list for the video: before an interruption and since
Marks all_marks()
{
	Marks out = st.earlier;
	out.insert(out.end(), st.marks.begin() + (st.continues && !out.empty() && !st.marks.empty() ? 1 : 0), st.marks.end());
	return out;
}

void remember()
{
	note = {st.video_id, st.earlier_started_ms ? st.earlier_started_ms : st.started_ms, false, st.print, all_marks()};
	save_note();
	st.dirty = false;
}

void write(const Note &n, int delay_s)
{
	blog(LOG_INFO, "[filmanh] Kapitel: %zu Momente, Beschreibung folgt in %d s", n.marks.size(), delay_s);
	youtube::Client::shared().set_chapters(n.video_id, n.marks, n.started_ms, T("Chapters.Heading"), delay_s);
}

// A list left from the last OBS run that never reached the video
void write_leftover(const Note &n, int delay_s)
{
	if (n.settled || n.video_id.empty() || n.marks.size() < 3 || !enabled())
		return;
	blog(LOG_INFO, "[filmanh] Kapitel: vom letzten Stream noch offen");
	write(n, delay_s);
}

// (may change once: an older broadcast still open is found before our own one)
void video_known(const std::string &id)
{
	st.video_id = id;
	st.earlier.clear();
	st.earlier_started_ms = 0;
	st.continues = false;
	if (previous.video_id == id) {
		st.earlier = previous.marks;
		st.earlier_started_ms = previous.started_ms;
		// The print that was running before goes on: no second "printing" line
		st.continues = st.opened_in_print && same_print(previous.print, st.opening_print);
		blog(LOG_INFO, "[filmanh] Kapitel: Stream geht im selben Video weiter (%zu Momente von vorher)", st.earlier.size());
	} else {
		write_leftover(previous, 5);
	}
	st.dirty = true;
}

void follow(const filmanh::Printer &p, int64_t now)
{
	if (p.printing()) {
		const filmanh::PrintInfo *pr = p.current_print();
		const Print cur{pr ? pr->job_id : 0, p.job};
		if (!st.following || !same_print(st.print, cur)) {
			// While preparing, the printer may still report the previous print's layer and percent
			const bool preparing = p.state == "PREPARE";
			const bool fresh = preparing || !p.layer || *p.layer <= 1;
			const bool opening = st.marks.empty();
			st.following = true;
			st.print = cur;
			st.first_layer = !fresh;
			st.last_layer = false;
			st.quarter = p.percent && !fresh ? std::min(3, *p.percent / 25) : 0;
			if (opening && !fresh) {
				st.opened_in_print = true;
				st.opening_print = cur;
			}
			mark(now, fill(T(fresh ? "Chapters.PrintStart" : "Chapters.Printing"),
				       {{"job", p.job.empty() ? std::string(T("Chapters.Print")) : p.job}}));
		} else {
			if (cur.id > 0)
				st.print.id = cur.id;
			if (!cur.job.empty())
				st.print.job = cur.job;
		}
	}
	if (p.state == "RUNNING") {
		if (!st.first_layer && p.layer && *p.layer >= 2) {
			st.first_layer = true;
			mark(now, T("Chapters.FirstLayer"));
		}
		if (const int q = p.percent ? std::min(3, *p.percent / 25) : 0; q > st.quarter) {
			st.quarter = q;
			mark(now, fill(T("Chapters.Percent"), {{"n", std::to_string(q * 25)}}));
		}
		if (!st.last_layer && p.layer && p.total_layers && *p.total_layers > 2 && *p.layer >= *p.total_layers) {
			st.last_layer = true;
			mark(now, T("Chapters.LastLayer"));
		}
	}
	if (!st.following)
		return;
	if (p.state != st.state) {
		if (p.state == "PAUSE")
			mark(now, T("Chapters.Pause"));
		else if (p.state == "RUNNING" && st.state == "PAUSE")
			mark(now, T("Chapters.Resume"));
		else if (p.state == "FAILED")
			mark(now, T("Chapters.Failed"));
		else if (p.state == "FINISH" && (st.state == "RUNNING" || st.state == "PAUSE")) {
			mark(now, T("Chapters.Finished"));
			if (finale::enabled())
				st.result_at = now + int64_t(finale::kCardDelaySeconds * 1000);
		}
		st.state = p.state;
	}
	if (!p.printing())
		st.following = false;
}

} // namespace

void tick(const filmanh::Printer *p, bool streaming)
{
	const int64_t now = now_ms();
	youtube::Client &yt = youtube::Client::shared();
	if (!note_loaded) {
		load_note();
		first_tick_ms = now;
	}
	if (const std::string id = yt.take_chapters_done(); !id.empty()) {
		if (id == previous.video_id)
			previous.settled = true;
		if (id == note.video_id && !streaming) { // while streaming, the list still grows
			note.settled = true;
			save_note();
		}
	}
	if (first_tick_ms && now - first_tick_ms > (getenv("FILMANH_TEST_GOLIVE") ? 5000 : kLeftoverWaitMs)) {
		first_tick_ms = 0;
		if (!streaming)
			write_leftover(note, 1);
	}
	if (streaming && !st.streaming) {
		st = State{};
		st.streaming = true;
		st.started_ms = now;
		previous = note;
		if (!p || !p->printing())
			mark(now, T("Chapters.Begin"));
	}
	if (!streaming && st.streaming) {
		st.streaming = false;
		first_tick_ms = 0;
		if (!st.video_id.empty())
			remember();
		if (!enabled() || st.video_id.empty() || note.marks.size() < 3) {
			blog(LOG_INFO, "[filmanh] Kapitel: keine geschrieben (%s)",
			     !enabled() ? "ausgeschaltet" : st.video_id.empty() ? "kein YouTube-Video" : "zu wenige Momente");
			if (!st.video_id.empty()) { // decided: not made up for at the next OBS start
				note.settled = true;
				save_note();
			}
			return;
		}
		// Shortly after the end the recording may not be ready for changes yet
		write(note, getenv("FILMANH_TEST_GOLIVE") ? 3 : 90);
		return;
	}
	if (!streaming)
		return;
	if (p)
		follow(*p, now);
	if (st.result_at && now >= st.result_at) {
		st.result_at = 0;
		mark(now, T("Chapters.Result"));
	}
	if (const youtube::Status s = yt.status(); !s.video_id.empty() && s.video_id != st.video_id)
		video_known(s.video_id);
	if (st.dirty && !st.video_id.empty())
		remember();
}

} // namespace filmanh_obs::kapitel
