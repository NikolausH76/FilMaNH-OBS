#include "umfrage.h"

#include <obs-module.h>

#include "settings-store.h"
#include "source-common.h"
#include "spot-common.h"
#include "utf8.h"
#include "youtube-client.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <strings.h>
#include <vector>

namespace filmanh_obs::umfrage {

using namespace spot;

namespace {

constexpr int kMinLeadMin = 3;      // at least this long to vote
constexpr int kMaxLeadMin = 30;     // not too long before the change
constexpr int64_t kGapMs = 20 * 60000; // between two polls
constexpr int kMaxPerStream = 10;   // quota: about 40 units per poll
constexpr int64_t kResultMs = 25000; // result shown this long
constexpr int64_t kGraceMs = 10 * 60000; // change didn't come: close anyway

struct Option {
	std::string name, color;
	int idx = 0; // filament (1-based)
};

struct State {
	bool streaming = false;
	int count = 0;
	uint64_t seq = 0;    // poll state already handled
	bool ours = false;   // the current poll was started here
	int64_t opened_ms = 0, closed_ms = 0, deadline_ms = 0;
	int target_idx = 0;  // filament that comes next
	int planned_layer = 0;
	std::vector<Option> options;
	std::string shown;   // current JSON for the pages …
	uint64_t version = 0; // … and its number (0 = nothing yet)
	int64_t ticked_ms = 0;
	int64_t hide_at = 0;
	int64_t enabled_ms = 0;
	bool enabled = false;
} st;

bool enabled(int64_t now)
{
	if (now - st.enabled_ms > 2000) {
		st.enabled_ms = now;
		obs_data_t *s = settings::effective(settings::kChat);
		st.enabled = obs_data_get_bool(s, "umfragen");
		obs_data_release(s);
	}
	return st.enabled;
}

// Plain name for a color without a name in FilMaNH
std::string color_word(const std::string &hex)
{
	if (hex.size() < 7 || hex[0] != '#')
		return T("Poll.Color.Other");
	const long v = strtol(hex.c_str() + 1, nullptr, 16);
	const double r = ((v >> 16) & 255) / 255.0, g = ((v >> 8) & 255) / 255.0, b = (v & 255) / 255.0;
	const double mx = std::max({r, g, b}), mn = std::min({r, g, b}), l = (mx + mn) / 2, d = mx - mn;
	const double s = d < 1e-6 ? 0 : d / (1 - std::fabs(2 * l - 1));
	if (s < 0.18 || d < 0.08)
		return T(l < 0.2 ? "Poll.Color.Black" : l > 0.85 ? "Poll.Color.White" : "Poll.Color.Grey");
	double h = mx == r ? std::fmod((g - b) / d, 6.0) : mx == g ? (b - r) / d + 2 : (r - g) / d + 4;
	h *= 60;
	if (h < 0)
		h += 360;
	if (h < 15 || h >= 345)
		return T("Poll.Color.Red");
	if (h < 40)
		return T(l < 0.35 ? "Poll.Color.Brown" : "Poll.Color.Orange");
	if (h < 66)
		return T(l < 0.3 ? "Poll.Color.Brown" : "Poll.Color.Yellow");
	if (h < 165)
		return T("Poll.Color.Green");
	if (h < 195)
		return T("Poll.Color.Turquoise");
	if (h < 255)
		return T("Poll.Color.Blue");
	if (h < 290)
		return T("Poll.Color.Purple");
	return T("Poll.Color.Pink");
}

std::string current_color(const filmanh::Snapshot &snap, const filmanh::Printer &p)
{
	const filmanh::Slot *slot = p.printing_slot();
	if (!slot)
		return {};
	if (const filmanh::Spool *sp = snap.slot_spool(*slot); sp && !sp->colors.empty())
		return sp->colors.front();
	return slot->color;
}

// Up to 4 colors of the print, the next one included, without the one printing now
std::vector<Option> choices(const filmanh::Snapshot &snap, const filmanh::Printer &p, const filmanh::PrintInfo &pr)
{
	const std::string now_color = current_color(snap, p);
	std::vector<const filmanh::PrintFilament *> list;
	const filmanh::PrintFilament *next = nullptr;
	for (const auto &f : pr.filaments) {
		if (f.color.empty() || (!now_color.empty() && strcasecmp(f.color.c_str(), now_color.c_str()) == 0))
			continue;
		if (std::any_of(list.begin(), list.end(),
				[&](const auto *o) { return strcasecmp(o->color.c_str(), f.color.c_str()) == 0; }))
			continue;
		list.push_back(&f);
		if (f.idx == *pr.next_idx)
			next = &f;
	}
	if (!next || list.size() < 2)
		return {};
	// The next one plus the most used others
	std::stable_sort(list.begin(), list.end(), [&](const auto *a, const auto *b) {
		return (a == next) != (b == next) ? a == next : a->planned_g > b->planned_g;
	});
	list.resize(std::min<size_t>(list.size(), 4));
	std::sort(list.begin(), list.end(), [](const auto *a, const auto *b) { return a->idx < b->idx; });
	std::vector<Option> out;
	for (const auto *f : list) {
		const filmanh::Spool *sp = snap.spool(f->spool_id);
		std::string name = sp && !sp->color_name.empty() ? sp->color_name : color_word(f->color);
		name = filmanh::cut_utf8(name, 30);
		int n = 2;
		const std::string base = name;
		while (std::any_of(out.begin(), out.end(), [&](const Option &o) { return o.name == name; }))
			name = base + " " + std::to_string(n++);
		out.push_back({name, f->color, f->idx});
	}
	return out;
}

std::string page_json(const youtube::Poll &poll, bool open)
{
	std::string opts = "[";
	int64_t total = 0, best = 0;
	for (const auto &o : poll.options)
		if (o.votes > 0) {
			total += o.votes;
			best = std::max(best, o.votes);
		}
	for (size_t i = 0; i < poll.options.size() && i < st.options.size(); i++) {
		const auto &o = poll.options[i];
		Json j;
		j.str("text", st.options[i].name).str("farbe", st.options[i].color);
		if (!open && o.votes >= 0) {
			j.num("stimmen", o.votes);
			j.num("promille", total > 0 ? o.votes * 1000 / total : 0);
			j.raw("vorn", o.votes > 0 && o.votes == best ? "true" : "false");
		}
		if (!open)
			j.raw("richtig", st.options[i].idx == st.target_idx ? "true" : "false");
		opts += (i ? "," : "") + j.done();
	}
	opts += "]";
	Json j;
	j.str("titel", T("Poll.Title")).str("frage", poll.question).raw("optionen", opts).raw("offen", open ? "true" : "false");
	if (open) {
		j.str("hinweis", T("Poll.Vote"));
	} else {
		j.str("hinweis", total > 0 ? fill(T(total == 1 ? "Poll.OneVote" : "Poll.Votes"), {{"n", std::to_string(total)}})
					   : std::string(T("Poll.NoVotes")));
		j.num("sichtbarMs", kResultMs);
	}
	return j.done();
}

} // namespace

std::string news(uint64_t &seen)
{
	if (seen == st.version)
		return {};
	seen = st.version;
	return st.shown;
}

void tick(const filmanh::Snapshot *snap, const filmanh::Printer *p)
{
	const int64_t now = now_ms();
	if (std::llabs(now - st.ticked_ms) < 200)
		return;
	st.ticked_ms = now;
	youtube::Client &yt = youtube::Client::shared();
	const bool streaming = live_output();
	if (streaming != st.streaming) {
		st.streaming = streaming;
		st.count = 0;
	}
	const youtube::Poll poll = yt.current_poll();
	const bool on = enabled(now);
	const filmanh::PrintInfo *pr = p && p->printing() ? p->current_print() : nullptr;
	using Phase = youtube::Poll::Phase;
	std::string out;

	if (poll.seq != st.seq) {
		st.seq = poll.seq;
		if (st.ours && poll.phase == Phase::Open) {
			out = page_json(poll, true);
		} else if (st.ours && poll.phase == Phase::Closed) {
			out = page_json(poll, false);
			st.ours = false;
			st.closed_ms = now;
			st.hide_at = now + kResultMs;
		} else if (st.ours && poll.phase == Phase::Failed) {
			st.ours = false;
			st.closed_ms = now; // don't retry at once
			out = R"({"aus":true})";
		}
	}
	// Close: the change came (or should have), the print stopped, or polls were switched off
	if (st.ours && poll.phase == Phase::Open) {
		const bool changed = !pr || (p->layer && *p->layer >= st.planned_layer) ||
				     (pr->next_layer && *pr->next_layer != st.planned_layer) || now > st.deadline_ms;
		if (changed || !on || !streaming)
			yt.close_poll();
	}
	// Open a new one
	const auto status = yt.status();
	if (on && streaming && !st.ours && snap && pr && p->state == "RUNNING" && st.count < kMaxPerStream &&
	    (!st.closed_ms || now - st.closed_ms >= kGapMs) && status.state == youtube::State::Connected && status.can_write &&
	    pr->next_idx && pr->next_layer && pr->next_in_min && *pr->next_in_min >= kMinLeadMin &&
	    *pr->next_in_min <= kMaxLeadMin) {
		std::vector<Option> opts = choices(*snap, *p, *pr);
		std::vector<std::string> names;
		for (const Option &o : opts)
			names.push_back(o.name);
		if (const uint64_t number = opts.size() >= 2 ? yt.start_poll(T("Poll.Question"), names) : 0) {
			st.seq = number; // a failure right after it has the next number
			st.ours = true;
			st.count++;
			st.options = std::move(opts);
			st.target_idx = *pr->next_idx;
			st.planned_layer = *pr->next_layer;
			st.opened_ms = now;
			st.deadline_ms = now + int64_t(*pr->next_in_min) * 60000 + kGraceMs;
			blog(LOG_INFO, "[filmanh] Umfrage: nächste Farbe in %d min, %zu Antworten", *pr->next_in_min,
			     st.options.size());
		} else {
			st.closed_ms = now; // not possible now (e.g. a poll of the channel is open): try again later
		}
	}
	if (st.hide_at && now >= st.hide_at) {
		st.hide_at = 0;
		out = R"({"aus":true})";
	}
	if (!out.empty()) {
		st.shown = out;
		st.version++;
	}
}

} // namespace filmanh_obs::umfrage
