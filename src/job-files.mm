#import <Foundation/Foundation.h>

#include "job-files.h"
#include "cancel.h"
#include "filmanh-client.h"
#include "toolpath.h"
#include "utf8.h"

#include <obs-module.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>

namespace filmanh {
namespace {

NSString *ns(const std::string &s)
{
	return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

std::string utf8(NSString *s)
{
	const char *c = s.UTF8String; // NULL for invalid UTF-16
	return c ? std::string(c) : std::string();
}

bool layers_match(int total, uint32_t layers)
{
	return total > 0 && layers > 0 && std::abs(total - static_cast<int>(layers)) <= 2;
}

struct Header {
	int64_t mtime_ms = 0;
	uint64_t size = 0;
	bool ok = false;
	uint32_t layers = 0, segments = 0;
};

std::mutex header_mutex;
std::map<std::string, Header> header_cache;

bool header_of(const std::string &path, int64_t mtime_ms, uint64_t size, uint32_t &layers, uint32_t &segments)
{
	std::lock_guard<std::mutex> lock(header_mutex);
	Header &h = header_cache[path];
	if (h.mtime_ms != mtime_ms || h.size != size) {
		h = Header{mtime_ms, size, false, 0, 0};
		h.ok = read_toolpath_header(path, h.layers, h.segments);
	}
	layers = h.layers;
	segments = h.segments;
	return h.ok;
}

// Minimal ZIP reader (no ZIP64). Uses pread instead of mmap so a file that FilMaNH is rewriting cannot cause a crash;
// all bounds are checked in 64 bit.

uint16_t u16(const uint8_t *p)
{
	return uint16_t(p[0] | p[1] << 8);
}

uint32_t u32(const uint8_t *p)
{
	return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct Fd {
	int fd = -1;
	~Fd()
	{
		if (fd >= 0)
			close(fd);
	}
};

bool read_at(int fd, uint64_t offset, void *buf, uint64_t n)
{
	auto *b = static_cast<uint8_t *>(buf);
	while (n > 0) {
		const ssize_t r = pread(fd, b, n, static_cast<off_t>(offset));
		if (r <= 0)
			return false;
		b += r;
		offset += r;
		n -= r;
	}
	return true;
}

std::string zip_entry(const std::string &path, const std::string &want, uint64_t max_size)
{
	Fd f;
	f.fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	struct stat st {};
	if (f.fd < 0 || fstat(f.fd, &st) != 0 || st.st_size < 22)
		return {};
	const uint64_t len = static_cast<uint64_t>(st.st_size);

	// End of central directory record: 22 bytes plus a comment of up to 64 KB at the end of the file
	const uint64_t tail_len = std::min<uint64_t>(len, 22 + 65535);
	std::vector<uint8_t> tail(tail_len);
	if (!read_at(f.fd, len - tail_len, tail.data(), tail_len))
		return {};
	uint64_t eocd = UINT64_MAX;
	for (uint64_t i = tail_len - 22 + 1; i-- > 0;)
		if (u32(&tail[i]) == 0x06054b50) {
			eocd = i;
			break;
		}
	if (eocd == UINT64_MAX)
		return {};
	const uint16_t entries = u16(&tail[eocd + 10]);
	const uint64_t cd_size = u32(&tail[eocd + 12]), cd_off = u32(&tail[eocd + 16]);
	if (cd_size > (64ull << 20) || cd_off + cd_size > len)
		return {};
	std::vector<uint8_t> cd(cd_size);
	if (cd_size && !read_at(f.fd, cd_off, cd.data(), cd_size))
		return {};

	uint64_t p = 0;
	for (uint16_t e = 0; e < entries; e++) {
		if (p + 46 > cd_size || u32(&cd[p]) != 0x02014b50)
			return {};
		const uint16_t method = u16(&cd[p + 10]);
		const uint64_t csize = u32(&cd[p + 20]), usize = u32(&cd[p + 24]);
		const uint64_t nlen = u16(&cd[p + 28]), elen = u16(&cd[p + 30]), clen = u16(&cd[p + 32]);
		const uint64_t local = u32(&cd[p + 42]);
		if (p + 46 + nlen > cd_size)
			return {};
		if (std::string(reinterpret_cast<const char *>(&cd[p + 46]), nlen) == want) {
			if (usize > max_size || csize > max_size + 65536 || local + 30 > len)
				return {};
			uint8_t lh[30];
			if (!read_at(f.fd, local, lh, sizeof(lh)) || u32(lh) != 0x04034b50)
				return {};
			const uint64_t start = local + 30 + u16(lh + 26) + u16(lh + 28);
			if (start + csize > len)
				return {};
			std::vector<uint8_t> comp(csize);
			if (csize && !read_at(f.fd, start, comp.data(), csize))
				return {};
			if (method == 0)
				return csize == usize ? std::string(comp.begin(), comp.end()) : std::string();
			if (method != 8)
				return {};
			std::string out(usize, '\0');
			z_stream zs{};
			if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
				return {};
			zs.next_in = comp.data();
			zs.avail_in = static_cast<uInt>(csize);
			zs.next_out = reinterpret_cast<Bytef *>(out.data());
			zs.avail_out = static_cast<uInt>(usize);
			const int r = inflate(&zs, Z_FINISH);
			inflateEnd(&zs);
			return r == Z_STREAM_END ? out : std::string();
		}
		p += 46 + nlen + elen + clen;
	}
	return {};
}

bool hex_color(const std::string &c)
{
	return c.size() >= 7 && c[0] == '#' &&
	       std::all_of(c.begin() + 1, c.begin() + 7, [](char ch) { return std::isxdigit((unsigned char)ch); });
}

} // namespace

std::string filmanh_jobs_dir()
{
	if (const char *dir = getenv("FILMANH_DATA_DIR"))
		return std::string(dir) + "/drucke";
	@autoreleasepool {
		NSArray<NSString *> *dirs =
			NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
		if (!dirs.count)
			return {};
		return utf8([dirs.firstObject stringByAppendingPathComponent:@"de.nikolaushass.filmanh/drucke"]);
	}
}

std::optional<std::string> filmanh_display_of()
{
	@autoreleasepool {
		const std::string jobs = filmanh_jobs_dir();
		if (jobs.size() <= 7)
			return std::nullopt;
		// hauptgeraet.json next to the print folders; only "active" and "name" are read
		NSString *path = [ns(jobs.substr(0, jobs.size() - 7)) stringByAppendingPathComponent:@"hauptgeraet.json"];
		NSData *data = [NSData dataWithContentsOfFile:path];
		id obj = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
		if (![obj isKindOfClass:NSDictionary.class] || ![obj[@"active"] isKindOfClass:NSNumber.class] ||
		    ![obj[@"active"] boolValue])
			return std::nullopt;
		id name = obj[@"name"];
		return [name isKindOfClass:NSString.class] && [name length] ? utf8(name) : std::string("FilMaNH Station");
	}
}

namespace {

constexpr int kKeepRemoteJobs = 3;
constexpr auto kRetryFailed = std::chrono::seconds(30);
constexpr int64_t kSameStartMs = 60 * 1000;
constexpr const char *kIdentityFile = "druck.txt";

struct RemoteFile {
	const char *api;  // name in /v1/print/<id>/<name>
	const char *file; // name in the print folder
	size_t max_bytes;
	std::timed_mutex busy; // one download at a time (several sources ask for the same print at once)
};
RemoteFile remote_files[] = {
	{"toolpath", "3d.bin", 256u << 20, {}},
	{"layers", "schichten.json", 64u << 20, {}},
	{"image", "bild.png", 16u << 20, {}},
};

std::mutex remote_mutex; // guards the folders' identity and remote_failed; never held during a download
std::map<std::string, std::chrono::steady_clock::time_point> remote_failed;

bool is_file(const std::string &path)
{
	struct stat st {};
	return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

std::string remote_root()
{
	if (const char *dir = getenv("FILMANH_CACHE_DIR"))
		return dir;
	char *path = obs_module_config_path("drucke");
	std::string out = path ? path : "";
	bfree(path);
	return out;
}

// FilMaNH's own folder, if the connection goes to FilMaNH on this Mac. Paired with a station or another computer, the
// folders here belong to other prints with the same numbers.
std::string local_root()
{
	return Client::shared().on_this_mac() ? filmanh_jobs_dir() : std::string();
}

struct Offer {
	std::vector<std::string> files; // `print.files` in /v1/state
	int64_t started_ms = 0;
	bool known = false; // the print is part of the current state
};

Offer offer_of(int64_t job_id)
{
	Offer out;
	if (const auto snap = Client::shared().snapshot())
		for (const auto &p : snap->printers)
			if (p.print && p.print->job_id == job_id) {
				out.files = p.print->files;
				out.started_ms = p.print->started_ms;
				out.known = true;
			}
	return out;
}

// Which print a fetched folder holds: "<FilMaNH> <start>". FilMaNH reuses the number of a deleted last print, and
// another FilMaNH has prints with the same numbers.
bool same_print(const std::string &dir, const std::string &filmanh, int64_t started_ms)
{
	FILE *f = std::fopen((dir + "/" + kIdentityFile).c_str(), "r");
	if (!f)
		return false;
	char id[65] = "";
	long long started = 0;
	const bool ok = std::fscanf(f, "%64s %lld", id, &started) == 2;
	std::fclose(f);
	return ok && filmanh == id && std::llabs(started - (long long)started_ms) <= kSameStartMs;
}

void prune_remote(const std::string &root, const std::string &keep)
{
	@autoreleasepool {
		NSArray<NSString *> *names = [NSFileManager.defaultManager contentsOfDirectoryAtPath:ns(root) error:nil];
		std::vector<std::pair<int64_t, std::string>> dirs;
		for (NSString *name in names) {
			const std::string dir = root + "/" + utf8(name);
			struct stat st {};
			if (utf8(name).find_first_not_of("0123456789") != std::string::npos || stat(dir.c_str(), &st) != 0 ||
			    !S_ISDIR(st.st_mode))
				continue;
			dirs.emplace_back(int64_t(st.st_mtimespec.tv_sec), dir);
		}
		std::sort(dirs.rbegin(), dirs.rend());
		for (size_t i = kKeepRemoteJobs; i < dirs.size(); i++)
			if (dirs[i].second != keep)
				[NSFileManager.defaultManager removeItemAtPath:ns(dirs[i].second) error:nil];
	}
}

// Folder for a print's files fetched through the API. Files of another print with the same number are thrown away.
// Empty if there is nothing to be had.
std::string remote_job_dir(int64_t job_id, const Offer &offer)
{
	const std::string root = remote_root(), filmanh = Client::shared().pairing_id();
	if (root.empty() || job_id <= 0 || filmanh.empty() || !offer.known)
		return {};
	const std::string dir = root + "/" + std::to_string(job_id);
	std::lock_guard<std::mutex> lock(remote_mutex);
	if (same_print(dir, filmanh, offer.started_ms))
		return dir;
	@autoreleasepool {
		NSFileManager *fm = NSFileManager.defaultManager;
		[fm removeItemAtPath:ns(dir) error:nil];
		[fm createDirectoryAtPath:ns(dir) withIntermediateDirectories:YES attributes:nil error:nil];
		NSString *id_text = [NSString stringWithFormat:@"%s %lld\n", filmanh.c_str(), (long long)offer.started_ms];
		if (![id_text writeToFile:ns(dir + "/" + kIdentityFile) atomically:YES encoding:NSUTF8StringEncoding error:nil])
			return {};
	}
	std::erase_if(remote_failed, [&](const auto &e) { return e.first.rfind(std::to_string(job_id) + "/", 0) == 0; });
	prune_remote(root, dir);
	return dir;
}

// Path of one file of a print, fetched from FilMaNH if it is not here yet; empty if FilMaNH does not offer it.
// Blocking; ends early inside a CancelScope.
std::string remote_file(int64_t job_id, const std::string &file)
{
	RemoteFile *rf = nullptr;
	for (auto &r : remote_files)
		if (file == r.file)
			rf = &r;
	if (!rf)
		return {};
	while (!rf->busy.try_lock_for(std::chrono::milliseconds(100)))
		if (cancelled())
			return {};
	std::lock_guard<std::timed_mutex> busy(rf->busy, std::adopt_lock);
	const Offer offer = offer_of(job_id);
	const std::string dir = remote_job_dir(job_id, offer);
	if (dir.empty())
		return {};
	const std::string path = dir + "/" + file;
	if (is_file(path))
		return path;
	if (std::find(offer.files.begin(), offer.files.end(), rf->api) == offer.files.end())
		return {};
	const std::string key = std::to_string(job_id) + "/" + rf->api;
	{
		std::lock_guard<std::mutex> lock(remote_mutex);
		if (auto it = remote_failed.find(key);
		    it != remote_failed.end() && std::chrono::steady_clock::now() - it->second < kRetryFailed)
			return {};
	}
	const auto bytes = Client::shared().fetch_print_file(job_id, rf->api, rf->max_bytes);
	if (cancelled())
		return {};
	std::lock_guard<std::mutex> lock(remote_mutex);
	bool ok = false;
	// Meanwhile a new print with the same number, or paired with another FilMaNH: not this print's file
	if (bytes && same_print(dir, Client::shared().pairing_id(), offer.started_ms))
		@autoreleasepool {
			NSData *data = [NSData dataWithBytes:bytes->data() length:bytes->size()];
			ok = [data writeToFile:ns(path) atomically:YES];
		}
	if (ok)
		remote_failed.erase(key);
	else
		remote_failed[key] = std::chrono::steady_clock::now();
	return ok ? path : std::string();
}

} // namespace

std::string job_file_path(int64_t job_id, const std::string &file)
{
	if (job_id <= 0)
		return {};
	if (const std::string root = local_root(); !root.empty()) {
		const std::string local = root + "/" + std::to_string(job_id) + "/" + file;
		if (is_file(local))
			return local;
	}
	return remote_file(job_id, file);
}

std::optional<JobFile> find_job_file(const JobQuery &q)
{
	@autoreleasepool {
		if (q.total_layers <= 0)
			return std::nullopt;
		std::string root = local_root();
		// Known job id: only this folder; if its file is missing, return nothing rather than an older file. Not on
		// this Mac: the copy fetched from FilMaNH.
		if (q.job_id > 0 && (root.empty() || !is_file(root + "/" + std::to_string(q.job_id) + "/3d.bin"))) {
			remote_file(q.job_id, "schichten.json"); // small, first
			const std::string remote = remote_file(q.job_id, "3d.bin");
			if (remote.empty())
				return std::nullopt;
			root = remote.substr(0, remote.rfind('/'));
			root = root.substr(0, root.rfind('/'));
		}
		if (root.empty())
			return std::nullopt;
		NSArray<NSString *> *names =
			q.job_id > 0 ? @[ ns(std::to_string(q.job_id)) ]
				     : [NSFileManager.defaultManager contentsOfDirectoryAtPath:ns(root) error:nil];
		std::optional<JobFile> best;
		for (NSString *name in names) {
			const std::string n = utf8(name);
			if (n.empty() || n.find('/') != std::string::npos)
				continue;
			const std::string dir = root + "/" + n;
			const std::string file = dir + "/3d.bin";
			struct stat st {};
			if (stat(file.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
				continue;
			const int64_t mtime = int64_t(st.st_mtimespec.tv_sec) * 1000 + st.st_mtimespec.tv_nsec / 1000000;
			if (q.job_id <= 0 && mtime < q.earliest_ms)
				continue;
			uint32_t layers = 0, segments = 0;
			if (!header_of(file, mtime, st.st_size, layers, segments) || !layers_match(q.total_layers, layers))
				continue;
			if (best && best->mtime_ms >= mtime)
				continue;
			best = JobFile{dir, n, mtime, uint64_t(st.st_size), layers, segments};
		}
		return best;
	}
}

std::vector<SliceFilament> slice_filaments(const std::string &job_dir)
{
	@autoreleasepool {
		std::vector<SliceFilament> out;
		const std::string xml = zip_entry(job_dir + "/druck.gcode.3mf", "Metadata/slice_info.config", 4 << 20);
		if (xml.empty())
			return out;
		NSData *data = [NSData dataWithBytes:xml.data() length:xml.size()];
		// Never load external entities
		NSXMLDocument *doc = [[NSXMLDocument alloc] initWithData:data
								 options:NSXMLNodeLoadExternalEntitiesNever
								   error:nil];
		// The printer's print file contains only the printed plate; otherwise take the first
		NSArray<NSXMLNode *> *nodes = [doc nodesForXPath:@"(//plate)[1]/filament" error:nil];
		for (NSXMLNode *node in nodes) {
			if (![node isKindOfClass:NSXMLElement.class])
				continue;
			auto *el = (NSXMLElement *)node;
			const int id = [el attributeForName:@"id"].stringValue.intValue;
			if (id < 1 || id > 64)
				continue;
			if (out.size() < size_t(id))
				out.resize(id);
			SliceFilament &f = out[id - 1];
			const std::string color = utf8([el attributeForName:@"color"].stringValue);
			if (hex_color(color)) {
				f.color = color.substr(0, 7);
				std::transform(f.color.begin(), f.color.end(), f.color.begin(),
					       [](unsigned char ch) { return std::toupper(ch); });
			}
			f.material = cut_utf8(utf8([el attributeForName:@"type"].stringValue), 32);
			const double g = [el attributeForName:@"used_g"].stringValue.doubleValue;
			f.used_g = std::isfinite(g) && g > 0 && g < 1e6 ? g : 0;
		}
		return out;
	}
}

LayerTable read_layer_table(const std::string &job_dir)
{
	constexpr size_t kMaxLayers = 100000, kMaxFilaments = 64;
	constexpr off_t kMaxBytes = 64LL << 20;
	@autoreleasepool {
		LayerTable out;
		const std::string path = job_dir + "/schichten.json";
		struct stat st {};
		if (stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > kMaxBytes)
			return out;
		NSData *data = [NSData dataWithContentsOfFile:ns(path)];
		if (!data)
			return out;
		id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
		if (![root isKindOfClass:NSDictionary.class])
			return out;
		// [layer][filament] array; implausible numbers count as 0
		auto table = [&](id value) {
			std::vector<std::vector<float>> t;
			if (![value isKindOfClass:NSArray.class] || [(NSArray *)value count] > kMaxLayers)
				return t;
			for (id row in (NSArray *)value) {
				std::vector<float> r;
				if ([row isKindOfClass:NSArray.class])
					for (id v in (NSArray *)row) {
						if (r.size() >= kMaxFilaments)
							break;
						const double d = [v isKindOfClass:NSNumber.class] ? [(NSNumber *)v doubleValue] : 0;
						r.push_back(std::isfinite(d) && d > 0 && d < 1e9 ? float(d) : 0.f);
					}
				t.push_back(std::move(r));
			}
			return t;
		};
		auto cum = table(((NSDictionary *)root)[@"cum_mm"]);
		const auto flush = table(((NSDictionary *)root)[@"cum_flush_mm"]);
		size_t width = 0;
		for (const auto &r : cum)
			width = std::max(width, r.size());
		for (const auto &r : flush)
			width = std::max(width, r.size());
		if (cum.empty() || width == 0)
			return out;
		out.model_mm = cum.back();
		out.model_mm.resize(width, 0.f);
		out.flush_mm.assign(width, 0.f);
		if (!flush.empty())
			for (size_t f = 0; f < flush.back().size() && f < width; f++)
				out.flush_mm[f] = flush.back()[f];
		for (size_t i = 0; i < cum.size(); i++) {
			cum[i].resize(width, 0.f);
			if (i < flush.size())
				for (size_t f = 0; f < flush[i].size(); f++)
					cum[i][f] += flush[i][f];
		}
		out.cum = std::move(cum);
		id changes = ((NSDictionary *)root)[@"changes"];
		if ([changes isKindOfClass:NSArray.class])
			for (id c in (NSArray *)changes) {
				if (![c isKindOfClass:NSArray.class] || [(NSArray *)c count] < 2)
					continue;
				NSArray *a = c;
				if (![a[0] isKindOfClass:NSNumber.class] || ![a[1] isKindOfClass:NSNumber.class])
					continue;
				const long long layer = [a[0] longLongValue], fil = [a[1] longLongValue];
				if (layer < 1 || layer > (long long)kMaxLayers || fil < 0 || fil >= (long long)width)
					continue;
				LayerChange ch;
				ch.layer = uint32_t(layer);
				ch.filament = uint32_t(fil);
				if (a.count > 2 && [a[2] isKindOfClass:NSNumber.class]) {
					const long long m = [a[2] longLongValue];
					if (m >= 0 && m < 100000)
						ch.min_left = int(m);
				}
				out.changes.push_back(ch);
			}
		return out;
	}
}

std::vector<std::string> slice_colors(const std::string &job_dir)
{
	std::vector<std::string> out;
	for (const auto &f : slice_filaments(job_dir))
		out.push_back(f.color);
	return out;
}

} // namespace filmanh
