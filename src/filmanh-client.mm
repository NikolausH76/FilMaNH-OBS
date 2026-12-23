#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <CommonCrypto/CommonDigest.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>

#include "cancel.h"
#include "filmanh-client.h"
#include "filmanh-parse.h"

#include <util/base.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#define FLOG(level, format, ...) blog(level, "[filmanh] " format, ##__VA_ARGS__)

static NSString *FMPlainHost(NSString *host)
{
	return [host stringByTrimmingCharactersInSet:[NSCharacterSet characterSetWithCharactersInString:@"[]"]];
}

static NSString *FMSha256Hex(NSData *data)
{
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(data.bytes, (CC_LONG)data.length, digest);
	NSMutableString *hex = [NSMutableString stringWithCapacity:CC_SHA256_DIGEST_LENGTH * 2];
	for (unsigned char b : digest)
		[hex appendFormat:@"%02x", b];
	return hex;
}

// Certificate pinning: trusts only the leaf certificate whose SHA-256 is in the pairing link. Never follows redirects.
@interface FMPinDelegate : NSObject <NSURLSessionTaskDelegate>
- (instancetype)initWithFingerprint:(NSString *)fingerprint;
- (BOOL)wasForeign:(NSString *)host;
@end

@implementation FMPinDelegate {
	NSString *_fingerprint;
	NSMutableSet<NSString *> *_foreign;
	NSLock *_lock;
}

- (instancetype)initWithFingerprint:(NSString *)fingerprint
{
	if ((self = [super init])) {
		_fingerprint = fingerprint.lowercaseString;
		_foreign = [NSMutableSet set];
		_lock = [NSLock new];
	}
	return self;
}

- (BOOL)wasForeign:(NSString *)host
{
	[_lock lock];
	BOOL foreign = [_foreign containsObject:FMPlainHost(host)];
	[_lock unlock];
	return foreign;
}

- (void)URLSession:(NSURLSession *)session
	didReceiveChallenge:(NSURLAuthenticationChallenge *)challenge
	  completionHandler:(void (^)(NSURLSessionAuthChallengeDisposition, NSURLCredential *))completionHandler
{
	if (![challenge.protectionSpace.authenticationMethod isEqualToString:NSURLAuthenticationMethodServerTrust]) {
		completionHandler(NSURLSessionAuthChallengePerformDefaultHandling, nil);
		return;
	}
	SecTrustRef trust = challenge.protectionSpace.serverTrust;
	NSString *hex = nil;
	if (trust) {
		CFArrayRef chain = SecTrustCopyCertificateChain(trust);
		if (chain && CFArrayGetCount(chain) > 0) {
			auto leaf = (SecCertificateRef)CFArrayGetValueAtIndex(chain, 0);
			NSData *der = CFBridgingRelease(SecCertificateCopyData(leaf));
			hex = FMSha256Hex(der);
		}
		if (chain)
			CFRelease(chain);
	}
	NSString *host = FMPlainHost(challenge.protectionSpace.host);
	[_lock lock];
	BOOL ok = hex && [hex isEqualToString:_fingerprint];
	if (ok)
		[_foreign removeObject:host];
	else
		[_foreign addObject:host];
	[_lock unlock];
	if (ok)
		completionHandler(NSURLSessionAuthChallengeUseCredential, [NSURLCredential credentialForTrust:trust]);
	else
		completionHandler(NSURLSessionAuthChallengeCancelAuthenticationChallenge, nil);
}

- (void)URLSession:(NSURLSession *)session
			  task:(NSURLSessionTask *)task
	willPerformHTTPRedirection:(NSHTTPURLResponse *)response
			newRequest:(NSURLRequest *)request
		 completionHandler:(void (^)(NSURLRequest *))completionHandler
{
	// FilMaNH never redirects; a redirect could lead to plain http:// without pinning
	completionHandler(nil);
}

@end

// Streaming response (camera): hands each piece on as it arrives
@interface FMStreamDelegate : FMPinDelegate <NSURLSessionDataDelegate>
@property(nonatomic, copy) BOOL (^onResponse)(NSHTTPURLResponse *response);
@property(nonatomic, copy) BOOL (^onData)(NSData *data);
@property(nonatomic, copy) void (^onDone)(NSError *error);
@end

@implementation FMStreamDelegate

- (void)URLSession:(NSURLSession *)session
		  dataTask:(NSURLSessionDataTask *)dataTask
	didReceiveResponse:(NSURLResponse *)response
	 completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
	NSHTTPURLResponse *http = [response isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)response : nil;
	completionHandler(http && self.onResponse(http) ? NSURLSessionResponseAllow : NSURLSessionResponseCancel);
}

- (void)URLSession:(NSURLSession *)session dataTask:(NSURLSessionDataTask *)dataTask didReceiveData:(NSData *)data
{
	if (!self.onData(data))
		[dataTask cancel];
}

- (void)URLSession:(NSURLSession *)session task:(NSURLSessionTask *)task didCompleteWithError:(NSError *)error
{
	self.onDone(error);
}

@end

namespace filmanh {
namespace {

using namespace std::chrono_literals;

constexpr const char *kLoopback = "127.0.0.1";
constexpr size_t kMaxLinkHosts = 8; // FilMaNH sends at most 6
// A printer that drops out of the network in the middle of a print keeps its last values this long
constexpr int64_t kPrinterGraceMs = 20 * 1000;

int64_t now_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
		.count();
}

NSString *ns(const std::string &s)
{
	return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

// UTF8String returns NULL for invalid UTF-16
std::string std_string(NSString *s)
{
	const char *c = s.UTF8String;
	return c ? std::string(c) : std::string();
}

// Host for comparison: no brackets, no zone, lower case
NSString *comparable_host(NSString *host)
{
	NSString *h = FMPlainHost(host ?: @"").lowercaseString;
	NSRange zone = [h rangeOfString:@"%"];
	return zone.location == NSNotFound ? h : [h substringToIndex:zone.location];
}

struct Pairing {
	std::string computer;
	std::vector<std::string> hosts;
	int port = 0;
	std::string fingerprint;
	std::string token;
};

struct PairLinkData {
	std::string computer;
	std::vector<std::string> hosts;
	int port = 0;
	std::string fingerprint;
	std::string secret;
};

// filmanh://pair?v=1&n=<name>&h=<host,host,...>&p=<port>&f=<SHA-256 hex>&s=<secret>
std::optional<PairLinkData> parse_link(const std::string &text)
{
	@autoreleasepool {
		NSString *t = [ns(text) stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		NSRange start = [t rangeOfString:@"filmanh://pair?"];
		if (start.location == NSNotFound)
			return std::nullopt;
		t = [t substringFromIndex:start.location];
		NSRange end = [t rangeOfCharacterFromSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		if (end.location != NSNotFound)
			t = [t substringToIndex:end.location];
		NSURLComponents *c = [NSURLComponents componentsWithString:t];
		if (!c || ![c.scheme isEqualToString:@"filmanh"] || ![c.host isEqualToString:@"pair"])
			return std::nullopt;
		NSMutableDictionary<NSString *, NSString *> *q = [NSMutableDictionary dictionary];
		for (NSURLQueryItem *item in c.queryItems)
			if (!q[item.name])
				q[item.name] = item.value ?: @"";
		if (![q[@"v"] isEqualToString:@"1"])
			return std::nullopt;
		PairLinkData link;
		link.port = q[@"p"].intValue;
		NSString *f = q[@"f"].lowercaseString;
		NSCharacterSet *hex = [NSCharacterSet characterSetWithCharactersInString:@"0123456789abcdef"];
		if (link.port < 1 || link.port > 65535 || f.length != 64 ||
		    [f rangeOfCharacterFromSet:hex.invertedSet].location != NSNotFound || q[@"s"].length == 0)
			return std::nullopt;
		for (NSString *h in [q[@"h"] componentsSeparatedByString:@","])
			if (h.length && link.hosts.size() < kMaxLinkHosts)
				link.hosts.push_back(std_string(h));
		if (link.hosts.empty())
			return std::nullopt;
		link.computer = q[@"n"].length ? std_string(q[@"n"]) : "FilMaNH";
		link.fingerprint = std_string(f);
		link.secret = std_string(q[@"s"]);
		if (link.secret.empty())
			return std::nullopt;
		return link;
	}
}

constexpr const char *kKeychainService = "de.nikolaushass.filmanh-obs";

NSDictionary *keychain_query()
{
	return @{
		(id)kSecClass: (id)kSecClassGenericPassword,
		(id)kSecAttrService: @(kKeychainService),
		(id)kSecAttrAccount: @"pairing",
	};
}

bool save_pairing(const std::string &file, const Pairing &p)
{
	@autoreleasepool {
		NSMutableArray *hosts = [NSMutableArray array];
		for (const auto &h : p.hosts)
			[hosts addObject:ns(h)];
		NSDictionary *obj = @{
			@"computer": ns(p.computer),
			@"hosts": hosts,
			@"port": @(p.port),
			@"fingerprint": ns(p.fingerprint),
			@"token": ns(p.token),
		};
		NSData *data = [NSJSONSerialization dataWithJSONObject:obj options:0 error:nil];
		if (!data)
			return false;
		if (!file.empty()) {
			[NSFileManager.defaultManager removeItemAtPath:ns(file) error:nil];
			return [NSFileManager.defaultManager createFileAtPath:ns(file)
								     contents:data
								   attributes:@{NSFilePosixPermissions: @0600}];
		}
		NSDictionary *query = keychain_query();
		NSDictionary *update = @{(id)kSecValueData: data};
		OSStatus st = SecItemUpdate((__bridge CFDictionaryRef)query, (__bridge CFDictionaryRef)update);
		if (st == errSecItemNotFound) {
			NSMutableDictionary *add = [query mutableCopy];
			add[(id)kSecValueData] = data;
			add[(id)kSecAttrLabel] = @"FilMaNH (OBS-Plugin)";
			add[(id)kSecAttrDescription] = @"Schlüssel für die Verbindung zu FilMaNH";
			st = SecItemAdd((__bridge CFDictionaryRef)add, nullptr);
		}
		if (st != errSecSuccess)
			FLOG(LOG_WARNING, "Schlüsselbund: Speichern fehlgeschlagen (%d)", (int)st);
		return st == errSecSuccess;
	}
}

std::optional<Pairing> load_pairing(const std::string &file)
{
	@autoreleasepool {
		NSData *data = nil;
		if (!file.empty()) {
			data = [NSData dataWithContentsOfFile:ns(file)];
		} else {
			NSMutableDictionary *query = [keychain_query() mutableCopy];
			query[(id)kSecReturnData] = @YES;
			query[(id)kSecMatchLimit] = (id)kSecMatchLimitOne;
			CFTypeRef result = nullptr;
			OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
			if (st != errSecSuccess) {
				if (st != errSecItemNotFound)
					FLOG(LOG_WARNING, "Schlüsselbund: Lesen fehlgeschlagen (%d)", (int)st);
				return std::nullopt;
			}
			data = CFBridgingRelease(result);
		}
		if (!data)
			return std::nullopt;
		NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
		if (![obj isKindOfClass:NSDictionary.class])
			return std::nullopt;
		Pairing p;
		auto text = [&](NSString *key) {
			id v = obj[key];
			return [v isKindOfClass:NSString.class] ? std_string(v) : std::string();
		};
		p.computer = text(@"computer");
		p.fingerprint = text(@"fingerprint");
		p.token = text(@"token");
		id port = obj[@"port"];
		p.port = [port isKindOfClass:NSNumber.class] ? [port intValue] : 0;
		id hosts = obj[@"hosts"];
		if ([hosts isKindOfClass:NSArray.class])
			for (id h in hosts)
				if ([h isKindOfClass:NSString.class] && home_network_host(std_string(h)))
					p.hosts.push_back(std_string(h));
		if (p.token.empty() || p.fingerprint.size() != 64 || p.port <= 0 || p.port > 65535)
			return std::nullopt;
		return p;
	}
}

void delete_pairing(const std::string &file)
{
	if (!file.empty())
		[NSFileManager.defaultManager removeItemAtPath:ns(file) error:nil];
	else
		SecItemDelete((__bridge CFDictionaryRef)keychain_query());
}

NSURLSession *make_session(FMPinDelegate *pin, double resource_timeout = 15, double request_timeout = 5)
{
	NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
	cfg.timeoutIntervalForRequest = request_timeout;
	cfg.timeoutIntervalForResource = resource_timeout;
	cfg.HTTPMaximumConnectionsPerHost = 2;
	cfg.URLCache = nil;
	cfg.HTTPCookieStorage = nil;
	cfg.HTTPShouldSetCookies = NO;
	cfg.waitsForConnectivity = NO;
	// Never use a proxy for local network addresses
	cfg.connectionProxyDictionary = @{};
	NSOperationQueue *queue = [NSOperationQueue new];
	queue.maxConcurrentOperationCount = 1;
	return [NSURLSession sessionWithConfiguration:cfg delegate:pin delegateQueue:queue];
}

struct Response {
	bool reached = false; // got an HTTP response
	bool foreign = false; // certificate did not match the fingerprint
	long status = 0;
	NSData *body = nil;
	std::string error; // without the address, safe to log
};

// Called before the task starts (false = do not start) and again when it ends, so that stop() can cancel it
using TaskTracker = std::function<bool(NSURLSessionDataTask *, bool started)>;

// A request to exactly this host of the home network; nil with the reason in `error`
NSMutableURLRequest *api_request(const std::string &host, int port, NSString *method, NSString *path,
				 const std::string &token, const std::string &language, double timeout, std::string &error)
{
	if (!home_network_host(host)) {
		error = "Adresse nicht im Heimnetz";
		return nil;
	}
	NSString *h = ns(host);
	NSString *authority = h;
	if ([h containsString:@":"] && ![h hasPrefix:@"["])
		authority = [NSString
			stringWithFormat:@"[%@]", [h stringByReplacingOccurrencesOfString:@"%" withString:@"%25"]];
	NSURL *url = [NSURL URLWithString:[NSString stringWithFormat:@"https://%@:%d%@", authority, port, path]];
	// The URL must point to exactly this host (no user info, no other host)
	if (!url || url.user || url.password || ![comparable_host(url.host) isEqualToString:comparable_host(h)]) {
		error = "ungültige Adresse";
		return nil;
	}
	NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:url
							   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
						       timeoutInterval:timeout];
	req.HTTPMethod = method;
	[req setValue:@"application/json" forHTTPHeaderField:@"Accept"];
	if (!language.empty())
		[req setValue:ns(language) forHTTPHeaderField:@"Accept-Language"];
	if (!token.empty())
		[req setValue:[@"Bearer " stringByAppendingString:ns(token)] forHTTPHeaderField:@"Authorization"];
	return req;
}

// timeout: longest pause without data (s); total: limit for the whole answer (0 = the same)
Response perform(NSURLSession *session, FMPinDelegate *pin, const std::string &host, int port, NSString *method,
		 NSString *path, NSData *body, const std::string &token, const std::string &language, double timeout,
		 const TaskTracker &track = {}, double total = 0)
{
	Response r;
	NSMutableURLRequest *req = api_request(host, port, method, path, token, language, timeout, r.error);
	if (!req)
		return r;
	NSString *h = ns(host);
	if (body) {
		req.HTTPBody = body;
		[req setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
	}

	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	__block NSData *data = nil;
	__block NSHTTPURLResponse *response = nil;
	__block NSError *error = nil;
	NSURLSessionDataTask *task =
		[session dataTaskWithRequest:req
			   completionHandler:^(NSData *d, NSURLResponse *resp, NSError *e) {
				   data = d;
				   response = [resp isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)resp
											    : nil;
				   error = e;
				   dispatch_semaphore_signal(done);
			   }];
	if (track && !track(task, true)) {
		r.error = "abgebrochen";
		return r;
	}
	[task resume];
	// In short steps, so that a cancelled task (see cancel.h) does not have to wait for the answer
	const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>((total > 0 ? total : timeout) + 2);
	bool finished = false, stopped = false;
	while (!(finished = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC)) == 0)) {
		stopped = cancelled();
		if (stopped || std::chrono::steady_clock::now() >= until)
			break;
	}
	if (!finished) {
		[task cancel];
		dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)));
	}
	if (track)
		track(task, false);
	if (!finished) {
		r.error = stopped ? "abgebrochen" : "Zeitüberschreitung";
		return r;
	}
	// A connection that breaks off in the middle also has a response, but not the whole answer
	if (response && !error) {
		r.reached = true;
		r.status = response.statusCode;
		r.body = data ?: [NSData data];
		return r;
	}
	r.foreign = error.code == NSURLErrorCancelled && [pin wasForeign:h];
	r.error = r.foreign ? "anderes Zertifikat" : std_string(error.localizedDescription ?: @"keine Antwort");
	return r;
}

std::string error_message(NSData *body)
{
	if (!body.length)
		return {};
	NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:body options:0 error:nil];
	if (![obj isKindOfClass:NSDictionary.class])
		return {};
	id m = obj[@"message"];
	return [m isKindOfClass:NSString.class] ? std_string(m) : std::string();
}

// Loopback or one of this Mac's own addresses
bool own_address(const std::string &host)
{
	@autoreleasepool {
		const std::string h = std_string(comparable_host(ns(host)));
		if (h == "localhost" || h == "::1" || h.rfind("127.", 0) == 0)
			return true;
		ifaddrs *list = nullptr;
		if (getifaddrs(&list) != 0)
			return false;
		bool own = false;
		for (ifaddrs *a = list; a && !own; a = a->ifa_next) {
			if (!a->ifa_addr || !(a->ifa_flags & IFF_UP))
				continue;
			char text[INET6_ADDRSTRLEN] = "";
			if (a->ifa_addr->sa_family == AF_INET)
				inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->ifa_addr)->sin_addr, text, sizeof(text));
			else if (a->ifa_addr->sa_family == AF_INET6)
				inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6 *>(a->ifa_addr)->sin6_addr, text, sizeof(text));
			own = *text && h == text;
		}
		freeifaddrs(list);
		return own;
	}
}

void add_unique(std::vector<std::string> &list, const std::string &host)
{
	if (!host.empty() && std::find(list.begin(), list.end(), host) == list.end())
		list.push_back(host);
}

const char *link_name(Link l)
{
	switch (l) {
	case Link::Unpaired:
		return "nicht gekoppelt";
	case Link::Connecting:
		return "verbinde";
	case Link::Online:
		return "verbunden";
	case Link::Unreachable:
		return "nicht erreichbar";
	case Link::Revoked:
		return "Kopplung in FilMaNH aufgehoben";
	case Link::Foreign:
		return "anderes Zertifikat";
	}
	return "?";
}

} // namespace

bool home_network_host(const std::string &host)
{
	@autoreleasepool {
		NSString *h = FMPlainHost(ns(host)).lowercaseString;
		if (!h.length || h.length > 253)
			return false;
		// Zone (%en0) only after an IPv6 address and only with harmless characters, otherwise the rest of the
		// string could reach the URL unchecked (e.g. "192.168.1.10%41@other.example")
		NSRange pct = [h rangeOfString:@"%"];
		if (pct.location != NSNotFound) {
			NSString *addr = [h substringToIndex:pct.location];
			NSString *zone = [h substringFromIndex:pct.location + 1];
			in6_addr probe6{};
			NSCharacterSet *ok = [NSCharacterSet
				characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyz0123456789_.-"];
			if (!zone.length || [zone rangeOfCharacterFromSet:ok.invertedSet].location != NSNotFound ||
			    inet_pton(AF_INET6, addr.UTF8String, &probe6) != 1)
				return false;
			h = addr;
		}
		if ([h isEqualToString:@"localhost"])
			return true;
		in_addr v4{};
		if (inet_pton(AF_INET, h.UTF8String, &v4) == 1) {
			auto b = reinterpret_cast<const uint8_t *>(&v4.s_addr);
			return b[0] == 10 || b[0] == 127 || (b[0] == 172 && b[1] >= 16 && b[1] <= 31) ||
			       (b[0] == 192 && b[1] == 168) || (b[0] == 169 && b[1] == 254) ||
			       (b[0] == 100 && b[1] >= 64 && b[1] <= 127);
		}
		in6_addr v6{};
		if (inet_pton(AF_INET6, h.UTF8String, &v6) == 1) {
			const uint8_t *b = v6.s6_addr;
			if (IN6_IS_ADDR_LOOPBACK(&v6))
				return true;
			if (IN6_IS_ADDR_V4MAPPED(&v6))
				return home_network_host(
					std_string([NSString stringWithFormat:@"%u.%u.%u.%u", b[12], b[13], b[14], b[15]]));
			return (b[0] & 0xFE) == 0xFC || (b[0] == 0xFE && (b[1] & 0xC0) == 0x80);
		}
		if ([h hasSuffix:@"."])
			h = [h substringToIndex:h.length - 1];
		if (![h hasSuffix:@".local"] || h.length <= 6 || [h hasPrefix:@"."])
			return false;
		NSCharacterSet *allowed =
			[NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyz0123456789-."];
		return [h rangeOfCharacterFromSet:allowed.invertedSet].location == NSNotFound;
	}
}

std::optional<LinkInfo> describe_link(const std::string &text)
{
	auto link = parse_link(text);
	if (!link)
		return std::nullopt;
	return LinkInfo{link->computer, link->hosts};
}

ProbeResult probe(const std::string &host, int port, const std::string &fingerprint)
{
	@autoreleasepool {
		FMPinDelegate *pin = [[FMPinDelegate alloc] initWithFingerprint:ns(fingerprint)];
		NSURLSession *session = make_session(pin);
		Response r = perform(session, pin, host, port, @"GET", @"/v1/state", nil, "", "de", 4);
		[session invalidateAndCancel];
		return {r.reached, r.foreign, r.status, r.error};
	}
}

struct Client::Impl {
	mutable std::mutex mutex;
	std::condition_variable wake;
	std::thread worker;
	std::vector<std::thread> helpers; // e.g. revoking on unpair; joined in stop()
	bool running = false;
	bool stopping = false;
	bool poked = false;
	std::string language = "de";
	std::string storage_file; // empty = keychain
	std::mutex storage_mutex; // serializes storage access (background save vs. unpair); taken before mutex

	std::optional<Pairing> pairing;
	uint64_t pairing_epoch = 0; // changes on every pair/unpair; responses from an older epoch are discarded
	std::shared_ptr<const Snapshot> snapshot;
	NSData *last_body = nil; // identical response: no redraw
	Status status;
	std::string last_host;
	bool last_host_own = false; // last_host is this Mac
	std::map<std::string, int64_t> dropped; // serial -> since when a printing printer is missing (grace)
	std::atomic<uint64_t> generation{1};

	// In-flight requests (guarded by mutex); stop() cancels them so OBS does not wait for timeouts on shutdown
	NSMutableSet<NSURLSessionDataTask *> *tasks = [NSMutableSet set];

	// Worker thread only
	NSURLSession *session = nil;
	FMPinDelegate *pin = nil;
	std::string session_fingerprint;

	void bump() { generation.fetch_add(1); }

	TaskTracker tracker()
	{
		return [this](NSURLSessionDataTask *task, bool started) {
			std::lock_guard<std::mutex> lock(mutex);
			if (!started) {
				[tasks removeObject:task];
				return true;
			}
			if (stopping)
				return false;
			[tasks addObject:task];
			return true;
		};
	}

	bool is_stopping()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return stopping;
	}

	// Call with mutex held. log_detail must not contain addresses or names (OBS logs are often shared publicly)
	void set_status(Link link, const std::string &detail = {}, const std::string &log_detail = {})
	{
		if (status.link == link && status.detail == detail)
			return;
		if (status.link != link) {
			status.since_ms = now_ms();
			if (link == Link::Online)
				FLOG(LOG_INFO, "Verbunden mit FilMaNH");
			else
				FLOG(link == Link::Connecting || link == Link::Unpaired ? LOG_INFO : LOG_WARNING,
				     "Verbindung zu FilMaNH: %s%s%s", link_name(link), log_detail.empty() ? "" : " – ",
				     log_detail.c_str());
		}
		status.link = link;
		status.detail = detail;
		bump();
	}

	std::vector<std::string> hosts_for(const Pairing &p, const std::string &preferred) const
	{
		std::vector<std::string> out;
		add_unique(out, preferred);
		// Loopback first: fastest when FilMaNH runs on this Mac and needs no macOS local network permission
		add_unique(out, kLoopback);
		for (const auto &h : p.hosts)
			if (out.size() < kMaxLinkHosts + 2)
				add_unique(out, h);
		return out;
	}

	void ensure_session(const std::string &fingerprint)
	{
		if (session && session_fingerprint == fingerprint)
			return;
		[session invalidateAndCancel];
		pin = [[FMPinDelegate alloc] initWithFingerprint:ns(fingerprint)];
		session = make_session(pin);
		session_fingerprint = fingerprint;
	}

	// A printing printer that is briefly disconnected keeps its last values (picture, model and status would
	// otherwise vanish for a few seconds). Call with mutex held; true if what is shown differs from the answer now
	// in another way than before.
	bool bridge_gaps(Snapshot &s)
	{
		const auto before = dropped;
		for (auto &p : s.printers) {
			const Printer *prev = snapshot ? snapshot->find(p.serial) : nullptr;
			if (p.connected || !prev || !prev->connected || !prev->printing()) {
				dropped.erase(p.serial);
				continue;
			}
			const auto it = dropped.emplace(p.serial, s.received_ms).first;
			if (s.received_ms - it->second < kPrinterGraceMs && s.received_ms >= it->second)
				p = *prev;
			else
				dropped.erase(it);
		}
		return dropped != before;
	}

	void run();
	bool poll(const Pairing &p, uint64_t epoch);
};

void Client::Impl::run()
{
	@autoreleasepool {
		std::optional<Pairing> stored;
		{
			std::lock_guard<std::mutex> storage(storage_mutex);
			stored = load_pairing(storage_file);
		}
		std::lock_guard<std::mutex> lock(mutex);
		if (stored && !pairing) {
			pairing = stored;
			status.computer = stored->computer;
			set_status(Link::Connecting);
		}
	}
	for (;;) {
		Pairing p;
		uint64_t epoch;
		{
			std::unique_lock<std::mutex> lock(mutex);
			wake.wait(lock, [&] { return stopping || pairing.has_value(); });
			if (stopping)
				break;
			p = *pairing;
			epoch = pairing_epoch;
			poked = false;
		}
		bool ok;
		@autoreleasepool {
			ok = poll(p, epoch);
		}
		std::unique_lock<std::mutex> lock(mutex);
		wake.wait_for(lock, ok ? 2s : 5s, [&] { return stopping || poked; });
		if (stopping)
			break;
	}
	@autoreleasepool {
		[session invalidateAndCancel];
		session = nil;
		pin = nil;
	}
}

bool Client::Impl::poll(const Pairing &p, uint64_t epoch)
{
	std::string preferred;
	{
		std::lock_guard<std::mutex> lock(mutex);
		preferred = last_host;
	}
	ensure_session(p.fingerprint);
	bool foreign = false;
	std::string failure, failure_log;
	for (const auto &host : hosts_for(p, preferred)) {
		Response r = perform(session, pin, host, p.port, @"GET", @"/v1/state", nil, p.token, language, 5,
				     tracker());
		if (is_stopping())
			return false;
		if (r.foreign) {
			foreign = true;
			continue;
		}
		if (!r.reached) {
			failure = host + ": " + r.error;
			failure_log = r.error;
			continue;
		}
		if (r.status == 401) {
			{
				std::lock_guard<std::mutex> storage(storage_mutex);
				{
					std::lock_guard<std::mutex> lock(mutex);
					if (epoch != pairing_epoch)
						return true;
					pairing.reset();
					pairing_epoch++;
					snapshot.reset();
					last_body = nil;
					set_status(Link::Revoked, error_message(r.body));
				}
				delete_pairing(storage_file);
			}
			return false;
		}
		if (r.status != 200) {
			failure = host + ": HTTP " + std::to_string(r.status);
			failure_log = "HTTP " + std::to_string(r.status);
			auto msg = error_message(r.body);
			if (!msg.empty())
				failure += " – " + msg;
			break;
		}
		Snapshot s;
		std::string parse_error;
		if (!parse_state(r.body.bytes, r.body.length, s, &parse_error)) {
			failure = host + ": Antwort unlesbar (" + parse_error + ")";
			failure_log = "Antwort unlesbar";
			break;
		}
		s.received_ms = now_ms();
		const bool own = host != preferred && own_address(host);

		// Remember the addresses FilMaNH reports, in case its local network address changes
		std::optional<Pairing> changed;
		std::vector<std::string> addresses;
		for (const auto &a : s.addresses)
			if (home_network_host(a) && addresses.size() < kMaxLinkHosts)
				add_unique(addresses, a);
		const int port = s.port > 0 && s.port <= 65535 ? s.port : p.port;
		if ((!addresses.empty() && addresses != p.hosts) || port != p.port) {
			changed = p;
			if (!addresses.empty())
				changed->hosts = addresses;
			changed->port = port;
		}
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (epoch != pairing_epoch)
				return true;
			if (last_host != host) {
				last_host = host;
				last_host_own = own;
			}
			if (!s.computer.empty())
				status.computer = s.computer;
			const bool gap = bridge_gaps(s);
			// Identical response: replace the snapshot (new timestamp) but do not report a change
			const bool same = !gap && last_body && [last_body isEqualToData:r.body];
			last_body = r.body;
			snapshot = std::make_shared<const Snapshot>(std::move(s));
			if (!same)
				bump();
			set_status(Link::Online);
		}
		if (changed) {
			std::lock_guard<std::mutex> storage(storage_mutex);
			std::lock_guard<std::mutex> lock(mutex);
			// Unpaired or re-paired meanwhile: do not write back
			if (epoch == pairing_epoch && pairing) {
				changed->computer = status.computer;
				pairing = changed;
				save_pairing(storage_file, *changed);
			}
		}
		return true;
	}
	std::lock_guard<std::mutex> lock(mutex);
	if (epoch == pairing_epoch) {
		if (foreign && failure.empty())
			set_status(Link::Foreign, "anderes Zertifikat", "anderes Zertifikat");
		else
			set_status(Link::Unreachable, failure, failure_log);
	}
	return false;
}

Client &Client::shared()
{
	static Client client;
	return client;
}

Client::Client() : impl(std::make_unique<Impl>()) {}

Client::~Client()
{
	stop();
}

void Client::set_storage_file(const std::string &path)
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	impl->storage_file = path;
}

void Client::start(const std::string &language)
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	if (impl->running)
		return;
	if (!language.empty())
		impl->language = language;
	impl->stopping = false;
	impl->running = true;
	impl->worker = std::thread([this] { impl->run(); });
}

void Client::stop()
{
	NSArray<NSURLSessionDataTask *> *tasks = nil;
	std::vector<std::thread> helpers;
	{
		std::lock_guard<std::mutex> lock(impl->mutex);
		if (!impl->running)
			return;
		impl->stopping = true;
		tasks = impl->tasks.allObjects;
		helpers.swap(impl->helpers);
	}
	for (NSURLSessionDataTask *t in tasks)
		[t cancel];
	impl->wake.notify_all();
	if (impl->worker.joinable())
		impl->worker.join();
	for (auto &t : helpers)
		if (t.joinable())
			t.join();
	std::lock_guard<std::mutex> lock(impl->mutex);
	impl->running = false;
}

std::shared_ptr<const Snapshot> Client::snapshot() const
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->snapshot;
}

Status Client::status() const
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->status;
}

bool Client::paired() const
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->pairing.has_value();
}

bool Client::on_this_mac() const
{
	if (getenv("FILMANH_TEST_REMOTE")) // tests: the mock on this Mac plays a station
		return false;
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->pairing && impl->last_host_own;
}

std::string Client::pairing_id() const
{
	std::lock_guard<std::mutex> lock(impl->mutex);
	return impl->pairing ? impl->pairing->fingerprint.substr(0, 16) : std::string();
}

uint64_t Client::generation() const
{
	return impl->generation.load();
}

namespace {
constexpr double kFileIdle = 20, kFileTotal = 600; // print files: longest pause without data, limit in total (s)
}

std::optional<std::vector<uint8_t>> Client::fetch_print_file(int64_t job_id, const std::string &name,
								size_t max_bytes)
{
	if (job_id <= 0 || (name != "toolpath" && name != "layers" && name != "image"))
		return std::nullopt;
	std::optional<Pairing> p;
	std::string preferred, language;
	{
		std::lock_guard<std::mutex> lock(impl->mutex);
		if (impl->stopping)
			return std::nullopt;
		p = impl->pairing;
		preferred = impl->last_host;
		language = impl->language;
	}
	if (!p)
		return std::nullopt;
	std::optional<std::vector<uint8_t>> out;
	@autoreleasepool {
		FMPinDelegate *pin = [[FMPinDelegate alloc] initWithFingerprint:ns(p->fingerprint)];
		// Slow Wi-Fi: as long as data keeps coming, a large 3D file may take its time
		NSURLSession *session = make_session(pin, kFileTotal, kFileIdle);
		NSString *path = [NSString stringWithFormat:@"/v1/print/%lld/%s", (long long)job_id, name.c_str()];
		for (const auto &host : impl->hosts_for(*p, preferred)) {
			if (cancelled() || impl->is_stopping())
				break;
			Response r = perform(session, pin, host, p->port, @"GET", path, nil, p->token, language, kFileIdle,
					     impl->tracker(), kFileTotal);
			if (!r.reached)
				continue;
			if (r.status == 200 && r.body.length > 0 && r.body.length <= max_bytes) {
				const auto *b = static_cast<const uint8_t *>(r.body.bytes);
				out.emplace(b, b + r.body.length);
			}
			break;
		}
		[session invalidateAndCancel];
	}
	return out;
}

namespace {
constexpr const char *kCameraBoundary = "filmanhobs";
}

CameraResult Client::stream_camera(const std::string &serial, const std::function<bool(const std::string &)> &on_start,
				   const std::function<bool(const uint8_t *, size_t)> &on_data,
				   const std::atomic<bool> &cancel)
{
	for (char c : serial)
		if (!isalnum((unsigned char)c) && c != '-' && c != '_')
			return CameraResult::Unavailable;
	if (serial.empty() || serial.size() > 64)
		return CameraResult::Unavailable;
	std::optional<Pairing> p;
	std::string preferred, language;
	{
		std::lock_guard<std::mutex> lock(impl->mutex);
		if (impl->stopping)
			return CameraResult::Unavailable;
		p = impl->pairing;
		preferred = impl->last_host;
		language = impl->language;
	}
	if (!p)
		return CameraResult::Unavailable;
	CameraResult result = CameraResult::Unavailable;
	@autoreleasepool {
		NSString *path = [NSString stringWithFormat:@"/v1/station/camera/%s", serial.c_str()];
		for (const auto &host : impl->hosts_for(*p, preferred)) {
			if (cancel.load() || impl->is_stopping())
				break;
			std::string error;
			// FilMaNH answers once the first picture is there (up to ~15 s)
			NSMutableURLRequest *req = api_request(host, p->port, @"GET", path, p->token, language, 25, error);
			if (!req)
				continue;
			[req setValue:@"*/*" forHTTPHeaderField:@"Accept"];
			FMStreamDelegate *d = [[FMStreamDelegate alloc] initWithFingerprint:ns(p->fingerprint)];
			__block long status = 0;
			__block bool started = false;
			// JPEG frames: macOS splits multipart/x-mixed-replace itself (one response per frame, without the
			// boundaries), so each frame is put back into a multipart stream of our own, with its length
			struct Frames {
				bool multipart = false;
				std::vector<uint8_t> part;
				std::string part_type = "image/jpeg";
			};
			auto frames = std::make_shared<Frames>();
			auto flush = [frames, &on_data]() {
				Frames &f = *frames;
				if (f.part.empty())
					return true;
				// One call per frame (the relay paces whole frames)
				const std::string head = "--" + std::string(kCameraBoundary) + "\r\nContent-Type: " + f.part_type +
							 "\r\nContent-Length: " + std::to_string(f.part.size()) + "\r\n\r\n";
				f.part.insert(f.part.begin(), head.begin(), head.end());
				f.part.push_back('\r');
				f.part.push_back('\n');
				const bool ok = on_data(f.part.data(), f.part.size());
				f.part.clear();
				return ok;
			};
			dispatch_semaphore_t done = dispatch_semaphore_create(0);
			d.onResponse = ^BOOL(NSHTTPURLResponse *r) {
				if (started) { // next frame of a multipart stream
					if (!frames->multipart || !flush())
						return NO;
					frames->part_type = std_string(r.MIMEType ?: @"image/jpeg");
					return !cancel.load();
				}
				status = r.statusCode;
				if (status != 200)
					return NO;
				const std::string type = std_string(r.MIMEType ?: @"");
				frames->multipart = type == "multipart/x-mixed-replace";
				started = on_start(frames->multipart ? "multipart/x-mixed-replace; boundary=" +
									      std::string(kCameraBoundary)
								     : type);
				return started;
			};
			d.onData = ^BOOL(NSData *data) {
				if (cancel.load())
					return NO;
				const auto *b = static_cast<const uint8_t *>(data.bytes);
				if (!frames->multipart)
					return on_data(b, data.length);
				Frames &f = *frames;
				f.part.insert(f.part.end(), b, b + data.length);
				if (f.part.size() > 16 * 1024 * 1024)
					return NO;
				// A JPEG ends with FF D9: pass the frame on at once instead of waiting for the next one
				const size_t n = f.part.size();
				return n >= 2 && f.part[n - 2] == 0xFF && f.part[n - 1] == 0xD9 ? flush() : YES;
			};
			d.onDone = ^(NSError *) {
				if (frames->multipart && !cancel.load())
					flush();
				dispatch_semaphore_signal(done);
			};
			// No overall limit: the picture runs as long as someone watches
			NSURLSession *session = make_session(d, 7 * 24 * 3600.0, 25);
			NSURLSessionDataTask *task = [session dataTaskWithRequest:req];
			const TaskTracker track = impl->tracker();
			if (!track(task, true)) {
				[session invalidateAndCancel];
				break;
			}
			[task resume];
			while (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 200 * NSEC_PER_MSEC)))
				if (cancel.load())
					[task cancel];
			track(task, false);
			[session invalidateAndCancel];
			if (status == 0 && !started)
				continue; // not reached: next address
			result = started ? CameraResult::Ended : CameraResult::Unavailable;
			break;
		}
	}
	return result;
}

void Client::poke()
{
	{
		std::lock_guard<std::mutex> lock(impl->mutex);
		impl->poked = true;
	}
	impl->wake.notify_all();
}

PairOutcome Client::pair(const std::string &text, const std::string &device_name)
{
	@autoreleasepool {
		PairOutcome out;
		auto link = parse_link(text);
		if (!link) {
			out.result = PairResult::InvalidLink;
			return out;
		}
		for (const auto &h : link->hosts)
			if (!home_network_host(h)) {
				out.result = PairResult::NotLocal;
				out.message = h;
				return out;
			}
		std::string language, storage;
		{
			std::lock_guard<std::mutex> lock(impl->mutex);
			if (impl->stopping) {
				out.result = PairResult::Cancelled;
				return out;
			}
			language = impl->language;
			storage = impl->storage_file;
		}
		FMPinDelegate *pin = [[FMPinDelegate alloc] initWithFingerprint:ns(link->fingerprint)];
		NSURLSession *session = make_session(pin);
		NSData *body = [NSJSONSerialization dataWithJSONObject:@{@"secret": ns(link->secret), @"device": ns(device_name)}
							       options:0
								 error:nil];
		std::vector<std::string> hosts;
		add_unique(hosts, kLoopback);
		for (const auto &h : link->hosts)
			add_unique(hosts, h);

		bool foreign = false;
		std::string failure;
		for (const auto &host : hosts) {
			if (impl->is_stopping()) {
				[session invalidateAndCancel];
				out.result = PairResult::Cancelled;
				return out;
			}
			Response r = perform(session, pin, host, link->port, @"POST", @"/v1/pair", body, "", language, 4,
					     impl->tracker());
			if (r.foreign) {
				foreign = true;
				continue;
			}
			if (!r.reached) {
				failure = host + ": " + r.error;
				continue;
			}
			[session finishTasksAndInvalidate];
			if (r.status == 403) {
				out.result = PairResult::Closed;
				out.message = error_message(r.body);
				return out;
			}
			if (r.status != 200) {
				out.result = PairResult::Failed;
				out.message = error_message(r.body);
				if (out.message.empty())
					out.message = "HTTP " + std::to_string(r.status);
				return out;
			}
			NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:r.body options:0 error:nil];
			id token = [obj isKindOfClass:NSDictionary.class] ? obj[@"token"] : nil;
			id computer = [obj isKindOfClass:NSDictionary.class] ? obj[@"computer"] : nil;
			if (![token isKindOfClass:NSString.class] || [token length] < 32) {
				out.result = PairResult::Failed;
				out.message = "Antwort ohne Schlüssel";
				return out;
			}
			Pairing p;
			p.computer = [computer isKindOfClass:NSString.class] && [computer length] ? std_string(computer)
												 : link->computer;
			p.hosts = link->hosts;
			p.port = link->port;
			p.fingerprint = link->fingerprint;
			p.token = std_string(token);
			{
				std::lock_guard<std::mutex> storage_lock(impl->storage_mutex);
				if (!save_pairing(storage, p)) {
					out.result = PairResult::Storage;
					return out;
				}
				std::lock_guard<std::mutex> lock(impl->mutex);
				impl->pairing = p;
				impl->pairing_epoch++;
				impl->snapshot.reset();
				impl->last_body = nil;
				impl->last_host = host;
				impl->last_host_own = own_address(host);
				impl->dropped.clear();
				impl->status.computer = p.computer;
				impl->set_status(Link::Connecting);
				impl->poked = true;
			}
			impl->wake.notify_all();
			FLOG(LOG_INFO, "Gekoppelt (%s)", host == kLoopback ? "FilMaNH auf diesem Mac" : "Heimnetz");
			out.result = PairResult::Ok;
			out.computer = p.computer;
			return out;
		}
		[session invalidateAndCancel];
		if (impl->is_stopping())
			out.result = PairResult::Cancelled;
		else
			out.result = foreign && failure.empty() ? PairResult::Foreign : PairResult::Unreachable;
		out.message = failure;
		return out;
	}
}

void Client::unpair()
{
	std::optional<Pairing> p;
	std::string preferred, storage, language;
	{
		std::lock_guard<std::mutex> storage_lock(impl->storage_mutex);
		{
			std::lock_guard<std::mutex> lock(impl->mutex);
			p = impl->pairing;
			preferred = impl->last_host;
			storage = impl->storage_file;
			language = impl->language;
			impl->pairing.reset();
			impl->pairing_epoch++;
			impl->snapshot.reset();
			impl->last_body = nil;
			impl->last_host.clear();
			impl->last_host_own = false;
			impl->dropped.clear();
			impl->set_status(Link::Unpaired);
		}
		delete_pairing(storage);
	}
	impl->wake.notify_all();
	if (!p)
		return;
	// Revoke the token in FilMaNH too, on a helper thread so the UI does not wait; stop() cancels and joins it
	std::lock_guard<std::mutex> lock(impl->mutex);
	if (impl->stopping || !impl->running)
		return;
	const std::vector<std::string> hosts = impl->hosts_for(*p, preferred);
	impl->helpers.emplace_back([this, p, hosts, language] {
		@autoreleasepool {
			FMPinDelegate *pin = [[FMPinDelegate alloc] initWithFingerprint:ns(p->fingerprint)];
			NSURLSession *session = make_session(pin);
			for (const auto &host : hosts) {
				if (impl->is_stopping())
					break;
				Response r = perform(session, pin, host, p->port, @"DELETE", @"/v1/pair", nil, p->token,
						     language, 3, impl->tracker());
				if (r.reached) {
					FLOG(LOG_INFO, "Kopplung in FilMaNH aufgehoben (HTTP %ld)", r.status);
					break;
				}
			}
			[session invalidateAndCancel];
		}
	});
}

} // namespace filmanh
