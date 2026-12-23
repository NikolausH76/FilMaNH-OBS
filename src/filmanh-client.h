// Client for the FilMaNH phone API (HTTPS on the local network): pairs via the QR link (POST /v1/pair), trusts only
// the certificate whose SHA-256 is in the link, keeps the token in the keychain and polls GET /v1/state.
#pragma once

#include "filmanh-model.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace filmanh {

enum class Link {
	Unpaired,
	Connecting,  // paired, no response yet
	Online,
	Unreachable,
	Revoked,     // FilMaNH no longer accepts the token
	Foreign,     // a service with a different certificate answers
};

struct Status {
	Link link = Link::Unpaired;
	std::string computer; // properties dialog only, never rendered
	std::string detail;   // last error including the address; properties dialog only
	int64_t since_ms = 0;
};

enum class PairResult {
	Ok,
	InvalidLink,
	NotLocal,    // a link host is outside the allowed address ranges
	Unreachable,
	Foreign,     // certificate does not match the fingerprint in the link
	Closed,      // FilMaNH refused: QR code expired, already used or too many attempts
	Failed,      // see message
	Storage,     // keychain not writable
	Cancelled,   // OBS is shutting down
};

struct PairOutcome {
	PairResult result = PairResult::Failed;
	std::string computer;
	std::string message;
};

// What a pairing link points to, shown for confirmation before the secret is sent
struct LinkInfo {
	std::string computer;
	std::vector<std::string> hosts;
};

enum class CameraResult {
	Ended,       // the picture ran and ended (closed, cancelled, FilMaNH stopped it)
	Unavailable, // not paired, not reachable, no camera or the camera delivers nothing
};

class Client {
public:
	static Client &shared();

	// language: two-letter code for messages from FilMaNH. stop() cancels in-flight requests (including a running
	// pairing) and joins all helper threads.
	void start(const std::string &language);
	void stop();

	// Tests outside OBS only: keep the pairing in this file (0600) instead of the keychain, so the keychain item is
	// only ever created by OBS (another owner makes macOS prompt for access later). Call before start().
	void set_storage_file(const std::string &path);

	std::shared_ptr<const Snapshot> snapshot() const;
	Status status() const;
	bool paired() const;
	// The connection goes to FilMaNH on this Mac (its print folder is right here)
	bool on_this_mac() const;
	// Which FilMaNH this is (part of the certificate fingerprint); empty = not paired
	std::string pairing_id() const;
	// Changes only when the snapshot or status really changes (redraw trigger).
	uint64_t generation() const;

	// Blocks (up to 8 hosts × ~6 s): never call on the UI thread. Cancelled by stop().
	PairOutcome pair(const std::string &link, const std::string &device_name);
	// Deletes the pairing locally at once; a helper thread revokes it in FilMaNH (non-blocking).
	void unpair();

	void poke();

	// A file of a print from FilMaNH 1.2.7+ (name: toolpath, layers or image), over the paired, pinned connection.
	// Blocking – never on the UI or graphics thread; ends early inside a CancelScope (cancel.h).
	std::optional<std::vector<uint8_t>> fetch_print_file(int64_t job_id, const std::string &name, size_t max_bytes);
	// Live picture of a printer (GET /v1/station/camera/{serial}, FilMaNH 1.4.15+) over the paired, pinned
	// connection: on_start(content type) once, then on_data for each piece (multipart: one whole part per call),
	// until either returns false, `cancel` is set, FilMaNH ends the stream or stop() is called. Blocking – own
	// thread only.
	CameraResult stream_camera(const std::string &serial, const std::function<bool(const std::string &)> &on_start,
				   const std::function<bool(const uint8_t *, size_t)> &on_data,
				   const std::atomic<bool> &cancel);

	Client(const Client &) = delete;
	Client &operator=(const Client &) = delete;
	~Client();

private:
	Client();
	struct Impl;
	std::unique_ptr<Impl> impl;
};

// Hosts accepted like FilMaNH's phone apps do: private, link-local, CGNAT/VPN, ULA, .local, plus loopback.
// Strict: only valid IP addresses or names; a zone (%en0) only for IPv6.
bool home_network_host(const std::string &host);

std::optional<LinkInfo> describe_link(const std::string &link);

// Diagnostics: GET /v1/state without a token. HTTP 401 means address and certificate are correct.
struct ProbeResult {
	bool reached = false;
	bool foreign = false;
	long status = 0;
	std::string error;
};
ProbeResult probe(const std::string &host, int port, const std::string &fingerprint);

} // namespace filmanh
