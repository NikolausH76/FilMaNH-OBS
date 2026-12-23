// Guessing game: viewers write "!tipp 21:35" (or "!tip", "!guess", also "+2:15" / "2h15" from now) in the YouTube
// chat, guessing when the print will be done. One tip per viewer (the last one counts) until half the print; the
// ticker shows the count and who is closest to FilMaNH's forecast, the finale names the winner. Kept per print in a
// file, so an OBS restart loses nothing.
#pragma once

#include "filmanh-model.h"

#include <cstdint>
#include <optional>
#include <string>

namespace filmanh_obs::tipps {

// Switched on (Chat › Join in)
bool enabled();

// Graphics thread (chat source only): the state of the printer the chat follows
void tick(const filmanh::Printer *p);

// A tip that passed the chat's moderation (blocked words, members only); false = not taken (closed)
bool submit(const std::string &message_id, const std::string &channel, const std::string &name, int64_t end_ms);
// Moderation on YouTube: a deleted message or a banned viewer loses the tip
void remove_message(const std::string &message_id);
void remove_channel(const std::string &channel);

struct Standing {
	bool open = false; // tips still accepted
	int count = 0;
	std::string leader, leader_guess; // closest to FilMaNH's forecast ("" = none yet)
};
std::optional<Standing> standing(int64_t job_id, int64_t started_ms);

struct Result {
	std::string name, guess; // "Clara", "21:35"
	int off_min = 0;
};
// The tip closest to the actual end (nullopt: no tips for this print)
std::optional<Result> winner(int64_t job_id, int64_t started_ms, int64_t end_ms);

// Clock time "21:35" (local)
std::string clock(int64_t ms);

// The message starts with one of the commands (also when the time after it is not understood)
bool is_command(const std::string &text);

// Tests: parse a tip relative to now (ms since 1970); nullopt = not a tip
std::optional<int64_t> parse(const std::string &text, int64_t now);

} // namespace filmanh_obs::tipps
