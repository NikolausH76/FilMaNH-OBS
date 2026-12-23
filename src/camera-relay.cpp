#include "camera-relay.h"

#include "filmanh-client.h"

#include <obs-module.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>

namespace filmanh_obs::camera_relay {

namespace {

std::mutex m;
std::condition_variable idle;
int listen_fd = -1;
int port = 0;
std::string secret;
std::thread acceptor;
std::atomic<bool> stopping{false};
std::set<int> clients;
int workers = 0;
std::map<std::string, std::string> printers; // address id -> serial (OBS logs the address: no serial in it)
std::map<std::string, std::string> delivered; // serial -> "h264" / "jpeg": what FilMaNH actually sent last
std::map<std::string, int64_t> arrived;       // serial -> when data last came (steady clock, µs)

bool send_all(int fd, const void *data, size_t size)
{
	const auto *p = static_cast<const char *>(data);
	while (size) {
		const ssize_t n = send(fd, p, size, 0);
		if (n <= 0)
			return false;
		p += n;
		size -= size_t(n);
	}
	return true;
}

// ---------- Even pace ----------
// FilMaNH's picture (a station over Wi-Fi in between) arrives in bursts: frames wait up to a few hundred ms, then
// several come at once. The stream has no timestamps, so OBS's media source stamps each frame with its arrival time
// – bursts show as stutter. The pacer holds about kHoldUs of picture and passes whole frames on at the stream's own
// average rate, steering gently so the held time stays put.
constexpr double kHoldUs = 1e6;    // a live stream: one second later costs nothing
constexpr double kSlowStreamUs = 200e3; // slower than 5 frames/s (A1/P1 pictures): passed on as they come
constexpr size_t kMaxQueued = 300;      // ~10 s: OBS stopped reading
constexpr size_t kPaceFrames = 900;     // pace from the last ~30 s
// A stall counts (FilMaNH delivers the frames afterwards: left out, the pace ran fast and the hold drained), but at
// most this long, so that a long outage cannot slow the picture down much
constexpr int64_t kStallUs = 2000000;

int64_t now_us()
{
	return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch())
		.count();
}

class Pacer {
public:
	Pacer(int fd, bool h264) : fd_(fd), h264_(h264), writer_([this] { run(); }) {}
	~Pacer() { finish(); }
	Pacer(const Pacer &) = delete;
	Pacer &operator=(const Pacer &) = delete;

	// Data as it arrives (FilMaNH's thread); false: the picture ends
	bool push(const uint8_t *data, size_t size)
	{
		if (!h264_) { // multipart: one whole frame per call
			frame(std::vector<uint8_t>(data, data + size));
			return ok();
		}
		acc_.insert(acc_.end(), data, data + size);
		// Split into access units: a new picture starts with AUD/SPS/PPS/SEI or its first slice after a slice
		size_t start = 0, i = scan_;
		while (i + 4 < acc_.size()) {
			if (acc_[i] == 0 && acc_[i + 1] == 0 && acc_[i + 2] == 1) {
				const int type = acc_[i + 3] & 0x1F;
				const bool vcl = type == 1 || type == 5;
				const bool opens = (type >= 6 && type <= 9) || (type >= 14 && type <= 18) ||
						   (vcl && (acc_[i + 4] & 0x80)); // first_mb_in_slice == 0
				if (has_vcl_ && opens) {
					const size_t cut = i > start && acc_[i - 1] == 0 ? i - 1 : i;
					frame(std::vector<uint8_t>(acc_.begin() + long(start), acc_.begin() + long(cut)));
					start = cut;
					has_vcl_ = false;
				}
				has_vcl_ = has_vcl_ || vcl;
				i += 3;
			} else {
				i++;
			}
		}
		acc_.erase(acc_.begin(), acc_.begin() + long(start));
		scan_ = i - start;
		if (acc_.size() > 16 * 1024 * 1024) { // no picture structure: not H.264
			std::lock_guard<std::mutex> lock(m_);
			failed_ = true;
			cv_.notify_all();
		}
		return ok();
	}

	void finish()
	{
		{
			std::lock_guard<std::mutex> lock(m_);
			ended_ = true;
		}
		cv_.notify_all();
		if (writer_.joinable())
			writer_.join();
	}

private:
	bool ok()
	{
		std::lock_guard<std::mutex> lock(m_);
		return !failed_;
	}

	void frame(std::vector<uint8_t> f)
	{
		std::lock_guard<std::mutex> lock(m_);
		const int64_t now = now_us();
		if (last_) {
			gaps_.push_back(std::min(now - last_, kStallUs));
			gap_sum_ += gaps_.back();
			if (gaps_.size() > kPaceFrames) {
				gap_sum_ -= gaps_.front();
				gaps_.pop_front();
			}
		}
		last_ = now;
		q_.push_back(std::move(f));
		if (q_.size() > kMaxQueued)
			failed_ = true;
		cv_.notify_all();
	}

	// Average time between frames over the last kPaceFrames; 0 = not known yet. Short windows are biased by the
	// bursts (the picture ran ~5 % fast and the hold drained).
	double period_locked() const
	{
		if (gaps_.size() < 10 || gap_sum_ < 500000)
			return 0;
		return double(gap_sum_) / double(gaps_.size());
	}

	void run()
	{
		std::unique_lock<std::mutex> lock(m_);
		int64_t next = 0; // when the next frame goes out; 0 = fill the buffer first
		while (true) {
			cv_.wait(lock, [&] { return failed_ || ended_ || !q_.empty(); });
			if (failed_ || ended_)
				break;
			const double period = period_locked();
			const bool paced = period > 0 && period < kSlowStreamUs;
			if (paced && next == 0) {
				cv_.wait_for(lock, std::chrono::seconds(2), [&] {
					return failed_ || ended_ || double(q_.size()) * period_locked() >= kHoldUs;
				});
				next = now_us();
			}
			while (paced && !failed_ && !ended_ && now_us() < next)
				cv_.wait_for(lock, std::chrono::microseconds(next - now_us()));
			if (failed_ || ended_)
				break;
			std::vector<uint8_t> f = std::move(q_.front());
			q_.pop_front();
			const size_t left = q_.size();
			lock.unlock();
			const bool sent = send_all(fd_, f.data(), f.size());
			lock.lock();
			if (!sent)
				break;
			if (!paced || left == 0) {
				next = 0; // nothing held (slow stream or a gap longer than the hold): fill again
				continue;
			}
			// Up to 10 % faster while more than kHoldUs is held, slower while less (not visible on a print camera)
			const double held = double(left) * period;
			next += int64_t(period * (1.0 + std::clamp((kHoldUs - held) / kHoldUs, -1.0, 1.0) * 0.1));
			if (now_us() - next > int64_t(3 * period))
				next = now_us(); // fell behind: never catch up in a burst
		}
		failed_ = true;
		cv_.notify_all();
	}

	const int fd_;
	const bool h264_;
	std::vector<uint8_t> acc_; // H.264 not yet split (reader thread only)
	size_t scan_ = 0;
	bool has_vcl_ = false;
	std::mutex m_;
	std::condition_variable cv_;
	std::deque<std::vector<uint8_t>> q_;
	std::deque<int64_t> gaps_; // time between arrivals
	int64_t gap_sum_ = 0, last_ = 0;
	bool ended_ = false, failed_ = false;
	std::thread writer_; // last: starts once everything above exists
};

bool valid_serial(const std::string &s)
{
	if (s.empty() || s.size() > 64)
		return false;
	for (char c : s)
		if (!isalnum((unsigned char)c) && c != '-' && c != '_')
			return false;
	return true;
}

void serve(int fd)
{
	std::string req;
	char buf[1024];
	while (req.find("\r\n\r\n") == std::string::npos && req.size() < 8192) {
		const ssize_t n = recv(fd, buf, sizeof(buf), 0);
		if (n <= 0)
			break;
		req.append(buf, size_t(n));
	}
	// "GET /<secret>/<id> HTTP/1.1"
	std::string serial;
	const std::string prefix = "GET /" + secret + "/";
	if (req.compare(0, prefix.size(), prefix) == 0) {
		const auto end = req.find(' ', prefix.size());
		if (end != std::string::npos) {
			std::lock_guard<std::mutex> lock(m);
			const auto it = printers.find(req.substr(prefix.size(), end - prefix.size()));
			if (it != printers.end())
				serial = it->second;
		}
	}
	bool started = false;
	std::unique_ptr<Pacer> pacer;
	if (valid_serial(serial)) {
		filmanh::Client::shared().stream_camera(
			serial,
			[&](const std::string &type) {
				std::string t = type;
				for (char &c : t)
					if (c == '\r' || c == '\n')
						c = ' ';
				{
					std::lock_guard<std::mutex> lock(m);
					delivered[serial] = t.rfind("video/h264", 0) == 0 ? "h264" : "jpeg";
				}
				const std::string head = "HTTP/1.1 200 OK\r\nContent-Type: " + t +
							 "\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n";
				started = send_all(fd, head.data(), head.size());
				if (started)
					pacer = std::make_unique<Pacer>(fd, t.rfind("video/h264", 0) == 0);
				return started;
			},
			[&](const uint8_t *data, size_t size) {
				{
					std::lock_guard<std::mutex> lock(m);
					arrived[serial] = now_us();
				}
				return pacer && pacer->push(data, size);
			},
			stopping);
	}
	if (pacer)
		pacer->finish();
	if (!started) {
		const char *head = valid_serial(serial) ? "HTTP/1.1 503 Service Unavailable\r\n" : "HTTP/1.1 404 Not Found\r\n";
		const char *tail = "Content-Length: 0\r\nConnection: close\r\n\r\n";
		send_all(fd, head, strlen(head));
		send_all(fd, tail, strlen(tail));
	}
	std::lock_guard<std::mutex> lock(m);
	clients.erase(fd);
	close(fd);
	workers--;
	idle.notify_all();
}

void accept_loop(int lfd)
{
	while (!stopping.load()) {
		// Wake up regularly: closing the socket does not reliably end a waiting accept()
		pollfd pfd = {lfd, POLLIN, 0};
		if (poll(&pfd, 1, 250) <= 0)
			continue;
		const int fd = accept(lfd, nullptr, nullptr);
		if (fd < 0) {
			if (errno == EBADF || errno == EINVAL)
				break; // the listening socket is gone
			// Aborted connection, nothing pending, out of descriptors: keep serving
			if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM)
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
			continue;
		}
		fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK); // inherited from the listening socket
		const int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
		timeval tv{5, 0};
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		// A reader that stops reading ends the picture instead of blocking it forever
		timeval sv{10, 0};
		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sv, sizeof(sv));
		{
			std::lock_guard<std::mutex> lock(m);
			if (stopping.load()) {
				close(fd);
				break;
			}
			clients.insert(fd);
			workers++;
		}
		std::thread(serve, fd).detach();
	}
}

bool start_locked()
{
	if (listen_fd >= 0)
		return true;
	const int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return false;
	const int one = 1;
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	a.sin_port = 0;
	socklen_t len = sizeof(a);
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); // accept() never waits for a connection that went away
	if (bind(fd, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0 || listen(fd, 8) != 0 ||
	    getsockname(fd, reinterpret_cast<sockaddr *>(&a), &len) != 0) {
		close(fd);
		blog(LOG_WARNING, "[filmanh] Kamera: lokaler Zugang nicht möglich");
		return false;
	}
	uint8_t raw[16];
	arc4random_buf(raw, sizeof(raw));
	char hex[33];
	for (size_t i = 0; i < sizeof(raw); i++)
		snprintf(hex + 2 * i, 3, "%02x", raw[i]);
	secret = hex;
	port = ntohs(a.sin_port);
	listen_fd = fd;
	stopping = false;
	acceptor = std::thread(accept_loop, fd);
	return true;
}

} // namespace

std::string url(const std::string &serial)
{
	std::lock_guard<std::mutex> lock(m);
	if (stopping.load() || !valid_serial(serial) || !start_locked())
		return {};
	std::string id;
	for (const auto &[i, s] : printers)
		if (s == serial)
			id = i;
	if (id.empty()) {
		id = std::to_string(printers.size() + 1);
		printers[id] = serial;
	}
	return "http://127.0.0.1:" + std::to_string(port) + "/" + secret + "/" + id;
}

int64_t since_data_ms(const std::string &serial)
{
	std::lock_guard<std::mutex> lock(m);
	const auto it = arrived.find(serial);
	return it == arrived.end() ? -1 : (now_us() - it->second) / 1000;
}

std::string delivered_type(const std::string &serial)
{
	std::lock_guard<std::mutex> lock(m);
	const auto it = delivered.find(serial);
	return it == delivered.end() ? std::string() : it->second;
}

void stop()
{
	std::unique_lock<std::mutex> lock(m);
	if (listen_fd < 0)
		return;
	stopping = true;
	for (int fd : clients)
		shutdown(fd, SHUT_RDWR);
	lock.unlock();
	if (acceptor.joinable())
		acceptor.join();
	lock.lock();
	close(listen_fd);
	listen_fd = -1;
	idle.wait_for(lock, std::chrono::seconds(5), [] { return workers == 0; });
}

} // namespace filmanh_obs::camera_relay
