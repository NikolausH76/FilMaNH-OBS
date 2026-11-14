// YouTube Data API v3 client: OAuth 2.0 sign-in (PKCE, loopback redirect), live chat polling and broadcast setup.
// Client ID, secret and refresh token are kept in the macOS Keychain, never in the scene settings.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace youtube {

struct Message {
	uint64_t seq = 0; // plugin-local sequence number
	std::string id;
	// text, superchat, supersticker, member, milestone, gifting, gift_received, deleted (target = message ID),
	// banned (target = channel), ended
	std::string type;
	std::string author, channel, avatar;
	bool owner = false, moderator = false, member = false, verified = false;
	std::string text;   // message, or the comment of a Super Chat / milestone
	std::string amount; // display string, e.g. "5,00 €" (Super Chat/Sticker)
	int tier = 0;       // Super Chat tier (color)
	std::string level;  // membership level
	int months = 0;     // milestone months
	int count = 0;      // gifted memberships
	std::string target;
	int64_t published_ms = 0;
};

enum class State {
	NotConfigured,
	SigningIn,     // browser open, waiting for Google
	Idle,          // signed in, OBS is not streaming
	Searching,     // streaming, but no live broadcast found on YouTube
	Connected,
	ChatEnded,
	QuotaExhausted,
	Revoked,       // sign-in revoked or expired: sign in again
	Error,
};

struct Status {
	State state = State::NotConfigured;
	std::string detail;  // error text, stream title etc.
	std::string message; // result of the last sign-in attempt
	bool can_write = false; // sign-in grants write access to the chat
	int units_today = 0, budget = 0;
	double interval_s = 0;
	// When the sign-in was stored (ms since epoch, 0 = unknown); in Google's testing mode it expires after 7 days.
	int64_t signed_in_ms = 0;
};

// ---------- Broadcast setup (auto go-live) ----------
// The plugin streams to its own persistent stream key "FilMaNH" and creates one broadcast per print bound to it.
// Cost per print: 3-5 quota units, plus 50 for the thumbnail.

struct BroadcastRequest {
	std::string key; // identifies the print: same key -> same broadcast (e.g. after an OBS restart)
	std::string title, description;
	std::string privacy = "public"; // public, unlisted, private
};

// The stream key is secret: never log it or show it in the properties.
struct StreamTarget {
	std::string server, key;
};

enum class LiveJob {
	None,
	Working,
	Ready,   // broadcast (or key) ready
	Failed,
};

struct LiveStatus {
	uint64_t ticket = 0; // job this status belongs to
	LiveJob job = LiveJob::None;
	std::string video_id, title;
	bool adopted = false; // took over a broadcast already bound to the key (e.g. prepared in YouTube Studio)
	bool created = false; // newly created (an existing one gets no new thumbnail)
	std::string error;    // user-facing text for the properties
	bool retry = true;    // false: retrying only helps after signing in again or similar
	std::optional<StreamTarget> target;
	std::string thumbnail; // empty = none (yet), "ok" or error text
};

struct Config {
	int budget_units = 9000;     // use at most this much of the daily quota
	double expected_hours = 4;   // expected stream duration; the quota is spread over it
	std::string video_id;        // fixed broadcast (video ID); empty = find the channel's live broadcast
	bool write_access = false;   // request chat write access at sign-in
};

class Client {
public:
	static Client &shared();

	void start();
	void stop();
	void configure(const Config &config);

	Status status() const;
	// Changes on every state change (used to refresh the properties).
	uint64_t generation() const;

	// Non-blocking: opens the browser. Client ID and secret come from Google Cloud.
	void sign_in(const std::string &client_id, const std::string &client_secret);
	void sign_out();

	std::vector<Message> messages_since(uint64_t seq) const;
	uint64_t last_seq() const;
	// Background, 20 quota units. false: not connected, no write access or no quota left.
	bool send(const std::string &text);

	// Background: fetches or creates the own stream key, then adopts a broadcast already bound to it or creates and
	// binds a new one. Returns a job ticket; the result is in live_status(). The chat then follows this broadcast.
	uint64_t prepare_broadcast(const BroadcastRequest &request);
	// Only fetches or creates the own stream key.
	uint64_t prepare_stream();
	LiveStatus live_status() const;
	// Deletes an unused broadcast (background, 1-2 units), only if it never went live. Otherwise it would go live
	// with its old title on the next stream, since it starts automatically with the video signal.
	void discard_broadcast(const std::string &video_id);
	// Background, 50 quota units; mime: image/jpeg or image/png
	void set_thumbnail(const std::string &video_id, std::vector<uint8_t> image, const std::string &mime);

	// Tests outside OBS only: keep the sign-in in this file instead of the Keychain; Google endpoints can be
	// replaced via FILMANH_YOUTUBE_*; the browser is not opened. Call before start().
	void set_test_file(const std::string &path);

	Client(const Client &) = delete;
	Client &operator=(const Client &) = delete;
	~Client();

private:
	Client();
	struct Impl;
	std::unique_ptr<Impl> impl;
};

// Color of a Super Chat tier as on YouTube ("#RRGGBB")
std::string tier_color(int tier);

} // namespace youtube
