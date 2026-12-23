#include "youtube-client.h"
#include "print-key.h"
#include "stream-state.h"

#import <AppKit/AppKit.h>
#import <CommonCrypto/CommonDigest.h>
#import <Foundation/Foundation.h>
#import <Security/Security.h>

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#define YLOG(level, fmt, ...) blog(level, "[filmanh] YouTube: " fmt, ##__VA_ARGS__)

namespace youtube {
namespace {

constexpr const char *kKeychainService = "de.nikolaushass.filmanh-obs";
constexpr const char *kKeychainAccount = "youtube";
constexpr int kListCost = 5;      // liveChatMessages.list
constexpr int kInsertCost = 20;   // liveChatMessages.insert
constexpr int kBroadcastCost = 1; // liveBroadcasts.list
constexpr int kVideoCost = 1;     // videos.list, channels.list
constexpr int kLiveCost = 1;      // liveStreams.*, liveBroadcasts.insert/bind/list/delete/transition
constexpr int kThumbnailCost = 50; // thumbnails.set
constexpr int kUpdateCost = 50;    // videos.update
constexpr const char *kStreamTitle = "FilMaNH"; // own persistent stream key
constexpr auto kOwnChatValid = std::chrono::minutes(30); // prepared broadcast: how long to wait for the stream
constexpr int64_t kDueAheadMs = 3600 * 1000; // broadcast prepared in Studio: belongs to a stream starting this much earlier
constexpr int kDiscardTries = 8, kThumbTries = 3, kCloseTries = 3;
constexpr int kReserve = 100;     // always kept in reserve (search, channel name)
constexpr double kMinInterval = 3.0;
constexpr double kMaxInterval = 60.0;
constexpr size_t kKeep = 500; // messages kept

NSString *ns(const std::string &s)
{
	return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

std::string str(NSString *s)
{
	const char *c = s.UTF8String;
	return c ? c : "";
}

std::string text(NSDictionary *d, NSString *key)
{
	id v = [d isKindOfClass:NSDictionary.class] ? d[key] : nil;
	return [v isKindOfClass:NSString.class] ? str(v) : std::string();
}

NSDictionary *dict(NSDictionary *d, NSString *key)
{
	id v = [d isKindOfClass:NSDictionary.class] ? d[key] : nil;
	return [v isKindOfClass:NSDictionary.class] ? v : nil;
}

bool boolean(NSDictionary *d, NSString *key)
{
	id v = [d isKindOfClass:NSDictionary.class] ? d[key] : nil;
	return [v respondsToSelector:@selector(boolValue)] && [v boolValue];
}

long long integer(NSDictionary *d, NSString *key)
{
	id v = [d isKindOfClass:NSDictionary.class] ? d[key] : nil;
	return [v respondsToSelector:@selector(longLongValue)] ? [v longLongValue] : 0;
}

std::string form_escape(const std::string &s)
{
	NSMutableCharacterSet *allowed = [NSMutableCharacterSet alphanumericCharacterSet];
	[allowed addCharactersInString:@"-._~"];
	return str([ns(s) stringByAddingPercentEncodingWithAllowedCharacters:allowed]);
}

std::string random_token(size_t bytes)
{
	std::vector<uint8_t> buf(bytes);
	if (SecRandomCopyBytes(kSecRandomDefault, buf.size(), buf.data()) != errSecSuccess)
		arc4random_buf(buf.data(), buf.size());
	NSString *b64 = [[NSData dataWithBytes:buf.data() length:buf.size()] base64EncodedStringWithOptions:0];
	std::string out = str(b64);
	for (char &c : out)
		c = c == '+' ? '-' : c == '/' ? '_' : c;
	out.erase(std::remove(out.begin(), out.end(), '='), out.end());
	return out;
}

std::string s256(const std::string &verifier)
{
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	CC_SHA256(verifier.data(), CC_LONG(verifier.size()), digest);
	NSString *b64 = [[NSData dataWithBytes:digest length:sizeof(digest)] base64EncodedStringWithOptions:0];
	std::string out = str(b64);
	for (char &c : out)
		c = c == '+' ? '-' : c == '/' ? '_' : c;
	out.erase(std::remove(out.begin(), out.end(), '='), out.end());
	return out;
}

// Day in Pacific time: Google's quota resets at midnight there
std::string pacific_day()
{
	@autoreleasepool {
		NSDateFormatter *f = [NSDateFormatter new];
		f.locale = [NSLocale localeWithLocaleIdentifier:@"en_US_POSIX"];
		f.timeZone = [NSTimeZone timeZoneWithName:@"America/Los_Angeles"];
		f.dateFormat = @"yyyy-MM-dd";
		return str([f stringFromDate:NSDate.date]);
	}
}

std::string iso_now()
{
	@autoreleasepool {
		NSISO8601DateFormatter *f = [NSISO8601DateFormatter new];
		f.formatOptions = NSISO8601DateFormatWithInternetDateTime;
		return str([f stringFromDate:NSDate.date]);
	}
}

// Keep only valid UTF-8 (invalid bytes are dropped); otherwise ns() would turn the whole text into @""
std::string valid_utf8(const std::string &in)
{
	std::string out;
	const auto *s = reinterpret_cast<const unsigned char *>(in.data());
	const size_t n = in.size();
	for (size_t i = 0; i < n;) {
		const unsigned char c = s[i];
		size_t len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 0;
		bool ok = len > 0 && i + len <= n && !(c >= 0xF5) && !(c == 0xC0 || c == 0xC1);
		for (size_t k = 1; ok && k < len; k++)
			ok = (s[i + k] & 0xC0) == 0x80;
		if (ok && len == 3) {
			const unsigned cp = (c & 0x0F) << 12 | (s[i + 1] & 0x3F) << 6 | (s[i + 2] & 0x3F);
			ok = cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF);
		} else if (ok && len == 4) {
			const unsigned cp = (c & 0x07) << 18 | (s[i + 1] & 0x3F) << 12 | (s[i + 2] & 0x3F) << 6 | (s[i + 3] & 0x3F);
			ok = cp >= 0x10000 && cp <= 0x10FFFF;
		}
		if (ok)
			out.append(in, i, len);
		i += ok ? len : 1;
	}
	return out;
}

// For YouTube titles/descriptions: YouTube rejects "<" and ">"; control characters except newlines are removed, NFC.
// Truncates only at whole characters, to max_units UTF-16 units (conservative, YouTube counts characters) and
// max_bytes UTF-8 bytes.
std::string youtube_text(const std::string &in, NSUInteger max_units, bool multiline, size_t max_bytes = SIZE_MAX)
{
	@autoreleasepool {
		NSMutableString *s = [[ns(valid_utf8(in)) precomposedStringWithCanonicalMapping] mutableCopy];
		[s replaceOccurrencesOfString:@"\r\n" withString:@"\n" options:0 range:NSMakeRange(0, s.length)];
		NSMutableString *out = [NSMutableString string];
		for (NSUInteger i = 0; i < s.length; i++) {
			const unichar c = [s characterAtIndex:i];
			if (c == '<' || c == '>' || c == 0xFEFF)
				continue;
			if (c == '\n' || c == 0x2028 || c == 0x2029 || c == '\r')
				[out appendString:multiline ? @"\n" : @" "];
			else if (c < 0x20 || (c >= 0x7F && c <= 0x9F))
				[out appendString:@" "];
			else
				[out appendFormat:@"%C", c];
		}
		NSString *trimmed = [out stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
		__block NSUInteger cut = 0;
		__block size_t bytes = 0;
		[trimmed enumerateSubstringsInRange:NSMakeRange(0, trimmed.length)
					    options:NSStringEnumerationByComposedCharacterSequences
					 usingBlock:^(NSString *ch, NSRange range, NSRange, BOOL *stop) {
						 const size_t b = [ch lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
						 if (NSMaxRange(range) > max_units || bytes + b > max_bytes) {
							 *stop = YES;
							 return;
						 }
						 bytes += b;
						 cut = NSMaxRange(range);
					 }];
		return str([[trimmed substringToIndex:cut]
			stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]);
	}
}

int64_t parse_time_ms(const std::string &iso)
{
	@autoreleasepool {
		NSISO8601DateFormatter *f = [NSISO8601DateFormatter new];
		f.formatOptions = NSISO8601DateFormatWithInternetDateTime | NSISO8601DateFormatWithFractionalSeconds;
		NSDate *d = [f dateFromString:ns(iso)];
		if (!d) {
			f.formatOptions = NSISO8601DateFormatWithInternetDateTime;
			d = [f dateFromString:ns(iso)];
		}
		return d ? int64_t(d.timeIntervalSince1970 * 1000) : 0;
	}
}


// ---------- Storage: Keychain (in OBS) or file (tests only) ----------

struct Credentials {
	std::string client_id, client_secret, refresh_token, scope, channel;
	int64_t saved_ms = 0; // when stored (Keychain or file)
	bool usable() const { return !client_id.empty() && !refresh_token.empty(); }
	bool can_write() const
	{
		return scope.find("auth/youtube.force-ssl") != std::string::npos ||
		       scope.find("auth/youtube ") != std::string::npos ||
		       (scope.size() >= 12 && scope.compare(scope.size() - 12, 12, "auth/youtube") == 0);
	}
};

NSDictionary *keychain_query()
{
	return @{
		(id)kSecClass: (id)kSecClassGenericPassword,
		(id)kSecAttrService: @(kKeychainService),
		(id)kSecAttrAccount: @(kKeychainAccount),
	};
}

bool save_credentials(const std::string &file, const Credentials &c)
{
	@autoreleasepool {
		NSDictionary *obj = @{
			@"client_id": ns(c.client_id),
			@"client_secret": ns(c.client_secret),
			@"refresh_token": ns(c.refresh_token),
			@"scope": ns(c.scope),
			@"channel": ns(c.channel),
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
		OSStatus st = SecItemUpdate((__bridge CFDictionaryRef)query,
					    (__bridge CFDictionaryRef) @{(id)kSecValueData: data});
		if (st == errSecItemNotFound) {
			NSMutableDictionary *add = [query mutableCopy];
			add[(id)kSecValueData] = data;
			add[(id)kSecAttrLabel] = @"FilMaNH (OBS-Plugin) – YouTube";
			add[(id)kSecAttrDescription] = @"Anmeldung für den Live-Chat von YouTube";
			st = SecItemAdd((__bridge CFDictionaryRef)add, nullptr);
		}
		if (st != errSecSuccess)
			YLOG(LOG_WARNING, "Schlüsselbund: Speichern fehlgeschlagen (%d)", (int)st);
		return st == errSecSuccess;
	}
}

std::optional<Credentials> load_credentials(const std::string &file)
{
	@autoreleasepool {
		NSData *data = nil;
		int64_t saved = 0;
		if (!file.empty()) {
			data = [NSData dataWithContentsOfFile:ns(file)];
			NSDate *when = [NSFileManager.defaultManager attributesOfItemAtPath:ns(file) error:nil].fileModificationDate;
			if (when)
				saved = int64_t(when.timeIntervalSince1970 * 1000);
		} else {
			NSMutableDictionary *query = [keychain_query() mutableCopy];
			query[(id)kSecReturnData] = @YES;
			query[(id)kSecReturnAttributes] = @YES;
			query[(id)kSecMatchLimit] = (id)kSecMatchLimitOne;
			CFTypeRef result = nullptr;
			OSStatus st = SecItemCopyMatching((__bridge CFDictionaryRef)query, &result);
			if (st != errSecSuccess) {
				if (st != errSecItemNotFound)
					YLOG(LOG_WARNING, "Schlüsselbund: Lesen fehlgeschlagen (%d)", (int)st);
				return std::nullopt;
			}
			NSDictionary *item = CFBridgingRelease(result);
			if ([item isKindOfClass:NSDictionary.class]) {
				id d = item[(id)kSecValueData];
				data = [d isKindOfClass:NSData.class] ? d : nil;
				id when = item[(id)kSecAttrModificationDate];
				if ([when isKindOfClass:NSDate.class])
					saved = int64_t([when timeIntervalSince1970] * 1000);
			}
		}
		if (!data)
			return std::nullopt;
		NSDictionary *obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
		if (![obj isKindOfClass:NSDictionary.class])
			return std::nullopt;
		Credentials c;
		c.client_id = text(obj, @"client_id");
		c.client_secret = text(obj, @"client_secret");
		c.refresh_token = text(obj, @"refresh_token");
		c.scope = text(obj, @"scope");
		c.channel = text(obj, @"channel");
		c.saved_ms = saved;
		return c;
	}
}

void delete_credentials(const std::string &file)
{
	if (!file.empty())
		[NSFileManager.defaultManager removeItemAtPath:ns(file) error:nil];
	else
		SecItemDelete((__bridge CFDictionaryRef)keychain_query());
}

// ---------- HTTP ----------

struct Response {
	long status = 0;
	NSData *body = nil;
	std::string error; // network error
	NSDictionary *json() const
	{
		id obj = body ? [NSJSONSerialization JSONObjectWithData:body options:0 error:nil] : nil;
		return [obj isKindOfClass:NSDictionary.class] ? obj : nil;
	}
	// Reason from Google's error response ("quotaExceeded", "liveChatEnded", "invalid_grant" ...)
	std::string reason() const
	{
		NSDictionary *j = json();
		if (!j)
			return {};
		id err = j[@"error"];
		if ([err isKindOfClass:NSString.class])
			return str(err); // OAuth
		NSDictionary *e = [err isKindOfClass:NSDictionary.class] ? err : nil;
		id list = e[@"errors"];
		if ([list isKindOfClass:NSArray.class] && [list count] > 0)
			return text([list firstObject], @"reason");
		return text(e, @"status");
	}
	std::string message() const
	{
		NSDictionary *j = json();
		NSDictionary *e = dict(j, @"error");
		std::string m = text(e, @"message");
		if (m.empty())
			m = text(j, @"error_description");
		return m;
	}
};

} // namespace

std::string tier_color(int tier)
{
	static const char *colors[] = {"#1E88E5", "#1E88E5", "#00B8D4", "#00BFA5", "#FFB300", "#F57C00", "#E91E63",
				       "#E62117"};
	return colors[std::clamp(tier, 0, 7)];
}

struct Client::Impl {
	mutable std::mutex m;
	std::condition_variable cv;
	std::thread worker, signer;
	std::atomic<bool> stopping{false};
	bool started = false;

	std::string test_file; // empty = Keychain
	std::string api = "https://www.googleapis.com/youtube/v3";
	std::string auth_url = "https://accounts.google.com/o/oauth2/v2/auth";
	std::string token_url = "https://oauth2.googleapis.com/token";
	std::string revoke_url = "https://oauth2.googleapis.com/revoke";

	Config config;
	Status status;
	std::atomic<uint64_t> gen{1};

	std::optional<Credentials> creds;
	bool creds_loaded = false;
	// Access token: only the polling thread reads and writes it; other threads set drop_access
	std::string access_token;
	std::chrono::steady_clock::time_point access_until{};
	std::atomic<bool> drop_access{false};
	std::shared_ptr<std::atomic<bool>> sign_in_given_up; // UI thread only

	std::deque<Message> messages;
	uint64_t seq = 0;
	std::vector<std::string> outbox;

	// Quota
	std::string quota_day;
	int units = 0;

	// Current chat
	std::string chat_id, video_id, page_token, chat_title;
	bool backlog_skipped = false;
	int64_t last_message_ms = 0; // when YouTube rejects the page token: go on after this message
	std::chrono::steady_clock::time_point connected_since{};

	NSURLSession *session = nil;
	NSMutableSet<NSURLSessionTask *> *tasks = [NSMutableSet set];

	// Broadcast setup (guarded by m)
	struct LiveTask {
		uint64_t ticket = 0;
		bool stream_only = false;
		BroadcastRequest req;
	};
	std::optional<LiveTask> live_task; // waiting for the polling thread
	LiveStatus live;
	uint64_t next_ticket = 0;
	struct Thumb {
		std::string video_id, mime;
		std::vector<uint8_t> data;
		int tries = 0;
		std::chrono::steady_clock::time_point at{}; // not before
	};
	std::vector<Thumb> thumbs;
	struct Discard {
		std::string id;
		int tries = 0;
		std::chrono::steady_clock::time_point at{};
	};
	std::vector<Discard> discards; // unused broadcasts to delete
	struct GoLive {
		std::string video_id;
		int tries = 0;
		bool other_way = false; // ready -> live/testing refused: try the other way
		std::chrono::steady_clock::time_point at{};
	};
	std::optional<GoLive> go_live_job;
	struct Chapters {
		std::string video_id, heading;
		std::vector<Chapter> list;
		int64_t fallback_start_ms = 0;
		int tries = 0;
		std::chrono::steady_clock::time_point at{};
	};
	std::vector<Chapters> chapter_jobs;
	std::vector<std::string> chapters_done; // videos settled, for take_chapters_done()
	Poll poll_state;
	std::string poll_id; // message ID of the open poll
	int poll_close_tries = 0;
	std::chrono::steady_clock::time_point poll_retry_at{};
	// Broadcast prepared by the plugin: its chat is read as soon as OBS streams (no search)
	std::string own_chat_id, own_video_id, own_title;
	std::chrono::steady_clock::time_point own_until{};

	// ---------- Helpers (under m or without contention) ----------

	void set_state(State s, const std::string &detail = {})
	{
		std::lock_guard<std::mutex> lock(m);
		if (status.state != s || status.detail != detail) {
			status.state = s;
			status.detail = detail;
			gen++;
		}
	}

	std::string quota_file() const
	{
		if (!test_file.empty())
			return test_file + ".kontingent";
		char *path = obs_module_config_path("youtube-kontingent.json");
		std::string out = path ? path : "";
		bfree(path);
		return out;
	}

	void load_quota()
	{
		quota_day = pacific_day();
		units = 0;
		const std::string file = quota_file();
		if (file.empty())
			return;
		NSData *data = [NSData dataWithContentsOfFile:ns(file)];
		NSDictionary *obj = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
		if ([obj isKindOfClass:NSDictionary.class] && text(obj, @"day") == quota_day)
			units = int(integer(obj, @"units"));
	}

	void spend(int cost)
	{
		const std::string day = pacific_day();
		int used;
		{
			std::lock_guard<std::mutex> lock(m);
			if (day != quota_day) {
				quota_day = day;
				units = 0;
			}
			units += cost;
			used = status.units_today = units;
		}
		const std::string file = quota_file();
		if (file.empty())
			return;
		[NSFileManager.defaultManager createDirectoryAtPath:[ns(file) stringByDeletingLastPathComponent]
					withIntermediateDirectories:YES
							 attributes:nil
							      error:nil];
		NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"day": ns(day), @"units": @(used)}
							       options:0
								 error:nil];
		[data writeToFile:ns(file) atomically:YES];
	}

	int units_left()
	{
		const std::string day = pacific_day();
		std::lock_guard<std::mutex> lock(m);
		if (day != quota_day) {
			quota_day = day;
			units = 0;
			status.units_today = 0;
		}
		return config.budget_units - units;
	}

	Response request(NSString *method, const std::string &url, NSDictionary *headers, NSData *body,
			 double timeout = 20)
	{
		Response r;
		@autoreleasepool {
			NSURL *u = [NSURL URLWithString:ns(url)];
			if (!u) {
				r.error = "ungültige Adresse";
				return r;
			}
			NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:u
									   cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
								       timeoutInterval:timeout];
			req.HTTPMethod = method;
			for (NSString *k in headers)
				[req setValue:headers[k] forHTTPHeaderField:k];
			req.HTTPBody = body;
			dispatch_semaphore_t done = dispatch_semaphore_create(0);
			__block NSData *data = nil;
			__block NSHTTPURLResponse *resp = nil;
			__block NSError *error = nil;
			NSURLSessionDataTask *task =
				[session dataTaskWithRequest:req
					   completionHandler:^(NSData *d, NSURLResponse *rs, NSError *e) {
						   data = d;
						   resp = [rs isKindOfClass:NSHTTPURLResponse.class] ? (NSHTTPURLResponse *)rs
												     : nil;
						   error = e;
						   dispatch_semaphore_signal(done);
					   }];
			{
				std::lock_guard<std::mutex> lock(m);
				if (stopping) {
					r.error = "abgebrochen";
					return r;
				}
				[tasks addObject:task];
			}
			[task resume];
			if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW,
									 (int64_t)((timeout + 2) * NSEC_PER_SEC)))) {
				[task cancel];
				dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(2 * NSEC_PER_SEC)));
			}
			{
				std::lock_guard<std::mutex> lock(m);
				[tasks removeObject:task];
			}
			if (resp && !error) { // (a connection that broke off in the middle also has a response)
				r.status = resp.statusCode;
				r.body = data ?: [NSData data];
				if (r.status == 401)
					drop_access = true; // no longer accepted: get a new one before the next request
			} else {
				r.error = str(error.localizedDescription ?: @"keine Antwort");
			}
		}
		return r;
	}

	Response post_form(const std::string &url, const std::vector<std::pair<std::string, std::string>> &fields)
	{
		std::string body;
		for (const auto &[k, v] : fields)
			body += (body.empty() ? "" : "&") + form_escape(k) + "=" + form_escape(v);
		return request(@"POST", url, @{@"Content-Type": @"application/x-www-form-urlencoded"},
			       [NSData dataWithBytes:body.data() length:body.size()]);
	}

	Response api_get(const std::string &path, const std::string &token)
	{
		return request(@"GET", api + path,
			       @{@"Authorization": [@"Bearer " stringByAppendingString:ns(token)],
				 @"Accept": @"application/json"},
			       nil);
	}

	Response api_send(NSString *method, const std::string &path, NSDictionary *body)
	{
		// Always send "Content-Length: 0" without a body: Google rejects a POST without a length (411)
		NSData *data = body ? [NSJSONSerialization dataWithJSONObject:body options:0 error:nil] : [NSData data];
		NSMutableDictionary *headers = [@{
			@"Authorization": [@"Bearer " stringByAppendingString:ns(access_token)],
			@"Accept": @"application/json",
		} mutableCopy];
		if (body)
			headers[@"Content-Type"] = @"application/json";
		return request(method, api + path, headers, [method isEqualToString:@"DELETE"] ? nil : data);
	}

	// Uploads (thumbnails.set) use /upload/youtube/v3 instead of /youtube/v3
	std::string upload_base() const
	{
		std::string base = api;
		const std::string marker = "/youtube/v3";
		const size_t pos = base.rfind(marker);
		if (pos != std::string::npos)
			base.insert(pos, "/upload");
		return base;
	}

	// Gets or refreshes the access token; false = none (state set)
	bool ensure_access()
	{
		if (drop_access.exchange(false))
			access_token.clear();
		if (!access_token.empty() && std::chrono::steady_clock::now() < access_until)
			return true;
		Credentials c;
		{
			std::lock_guard<std::mutex> lock(m);
			if (!creds || !creds->usable())
				return false;
			c = *creds;
		}
		std::vector<std::pair<std::string, std::string>> fields = {
			{"grant_type", "refresh_token"}, {"refresh_token", c.refresh_token}, {"client_id", c.client_id}};
		if (!c.client_secret.empty())
			fields.push_back({"client_secret", c.client_secret});
		const Response r = post_form(token_url, fields);
		NSDictionary *j = r.json();
		if (r.status == 200 && !text(j, @"access_token").empty()) {
			access_token = text(j, @"access_token");
			const long long ttl = std::max(60LL, integer(j, @"expires_in"));
			access_until = std::chrono::steady_clock::now() + std::chrono::seconds(ttl - 30);
			return true;
		}
		if (r.status == 400 || r.status == 401) {
			// invalid_grant: revoked or expired (e.g. after 7 days in Google's testing mode)
			YLOG(LOG_WARNING, "Anmeldung ungültig (%s) – bitte neu anmelden", r.reason().c_str());
			{
				std::lock_guard<std::mutex> lock(m);
				if (creds) {
					creds->refresh_token.clear();
					save_credentials(test_file, *creds);
				}
				status.signed_in_ms = 0;
			}
			set_state(State::Revoked, r.reason());
			return false;
		}
		set_state(State::Error, r.error.empty() ? "Anmeldung: HTTP " + std::to_string(r.status) : r.error);
		return false;
	}

	// ---------- Broadcast setup ----------

	// What the plugin persists (no secrets; the stream key itself stays with YouTube)
	struct LiveFile {
		std::string stream_id, broadcast_id, broadcast_key;
	};

	std::string live_file() const
	{
		if (!test_file.empty())
			return test_file + ".live";
		char *path = obs_module_config_path("youtube-live.json");
		std::string out = path ? path : "";
		bfree(path);
		return out;
	}

	LiveFile load_live() const
	{
		LiveFile lf;
		const std::string file = live_file();
		NSData *data = file.empty() ? nil : [NSData dataWithContentsOfFile:ns(file)];
		NSDictionary *obj = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:nil] : nil;
		if ([obj isKindOfClass:NSDictionary.class]) {
			lf.stream_id = text(obj, @"stream_id");
			lf.broadcast_id = text(obj, @"broadcast_id");
			lf.broadcast_key = text(obj, @"broadcast_key");
		}
		return lf;
	}

	void save_live(const LiveFile &lf) const
	{
		const std::string file = live_file();
		if (file.empty())
			return;
		[NSFileManager.defaultManager createDirectoryAtPath:[ns(file) stringByDeletingLastPathComponent]
					withIntermediateDirectories:YES
							 attributes:nil
							      error:nil];
		NSData *data = [NSJSONSerialization dataWithJSONObject:@{
			@"stream_id": ns(lf.stream_id),
			@"broadcast_id": ns(lf.broadcast_id),
			@"broadcast_key": ns(lf.broadcast_key),
		}
							       options:0
								 error:nil];
		[data writeToFile:ns(file) atomically:YES];
	}

	void set_live(const LiveStatus &ls)
	{
		{
			std::lock_guard<std::mutex> lock(m);
			if (ls.ticket != next_ticket)
				return; // a newer job exists by now; its status wins
			live = ls;
		}
		// No gen++: auto go-live shows its own status; a refresh per step would steal the focus while typing
	}

	// YouTube error as readable text; retry: trying again later is worthwhile
	std::string live_error(const Response &r, bool &retry)
	{
		retry = true;
		const std::string reason = r.reason(), msg = r.message();
		if (!r.error.empty())
			return "keine Verbindung zu YouTube (" + r.error + ")";
		if (r.status == 401) {
			access_token.clear();
			return "Anmeldung bei YouTube abgelehnt (401)";
		}
		if (reason == "quotaExceeded" || reason == "dailyLimitExceeded")
			return "Kontingent von YouTube für heute aufgebraucht";
		if (reason == "rateLimitExceeded" || reason == "userRequestsExceedRateLimit" ||
		    reason == "uploadRateLimitExceeded" || r.status == 429 || r.status >= 500)
			return "YouTube ist gerade überlastet (" + (reason.empty() ? std::to_string(r.status) : reason) + ")";
		retry = false;
		if (reason == "liveStreamingNotEnabled")
			return "Live-Streaming ist für den Kanal nicht freigeschaltet";
		if (reason == "insufficientPermissions" || r.status == 403)
			return "YouTube verweigert das (" + (reason.empty() ? "403" : reason) + ")" +
			       (msg.empty() ? "" : ": " + msg);
		return "YouTube lehnt ab: " + (msg.empty() ? reason.empty() ? "HTTP " + std::to_string(r.status) : reason : msg);
	}

	struct OwnStream {
		std::string id;
		StreamTarget target;
	};

	static std::optional<OwnStream> stream_from(NSDictionary *item)
	{
		NSDictionary *ing = dict(dict(item, @"cdn"), @"ingestionInfo");
		OwnStream s;
		s.id = text(item, @"id");
		s.target.key = text(ing, @"streamName");
		s.target.server = text(ing, @"rtmpsIngestionAddress");
		if (s.target.server.empty())
			s.target.server = text(ing, @"ingestionAddress");
		if (s.id.empty() || s.target.key.empty())
			return std::nullopt;
		return s;
	}

	static NSArray *items_of(const Response &r)
	{
		id items = r.json()[@"items"];
		return [items isKindOfClass:NSArray.class] ? items : @[];
	}

	// Gets the own stream key: remembered, found by title or newly created
	std::optional<OwnStream> ensure_stream(LiveFile &lf, Response &failed)
	{
		if (!lf.stream_id.empty()) {
			const Response r = api_get("/liveStreams?part=id,snippet,cdn&id=" + form_escape(lf.stream_id), access_token);
			spend(kLiveCost);
			if (r.status != 200) {
				failed = r;
				return std::nullopt;
			}
			for (NSDictionary *item in items_of(r))
				if (auto s = stream_from(item))
					return s;
			YLOG(LOG_INFO, "eigener Stream-Schlüssel nicht mehr da – wird neu gesucht");
		}
		const Response r = api_get("/liveStreams?part=id,snippet,cdn&mine=true&maxResults=50", access_token);
		spend(kLiveCost);
		if (r.status != 200) {
			failed = r;
			return std::nullopt;
		}
		for (NSDictionary *item in items_of(r))
			if (text(dict(item, @"snippet"), @"title") == kStreamTitle)
				if (auto s = stream_from(item)) {
					lf.stream_id = s->id;
					save_live(lf);
					return s;
				}
		NSDictionary *body = @{
			@"snippet": @{@"title": @(kStreamTitle), @"description": @"Stream-Schlüssel des OBS-Plugins FilMaNH"},
			@"cdn": @{@"frameRate": @"variable", @"resolution": @"variable", @"ingestionType": @"rtmp"},
			@"contentDetails": @{@"isReusable": @YES},
		};
		const Response c = api_send(@"POST", "/liveStreams?part=id,snippet,cdn,contentDetails,status", body);
		spend(kLiveCost);
		auto s = c.status == 200 ? stream_from(c.json()) : std::nullopt;
		if (!s) {
			failed = c;
			return std::nullopt;
		}
		YLOG(LOG_INFO, "eigener Stream-Schlüssel „%s“ angelegt", kStreamTitle);
		lf.stream_id = s->id;
		save_live(lf);
		return s;
	}

	struct Broadcast {
		std::string id, title, chat_id, status, bound;
		int64_t scheduled_ms = 0;
	};

	static Broadcast broadcast_from(NSDictionary *b)
	{
		Broadcast out;
		out.id = text(b, @"id");
		out.title = text(dict(b, @"snippet"), @"title");
		out.chat_id = text(dict(b, @"snippet"), @"liveChatId");
		out.status = text(dict(b, @"status"), @"lifeCycleStatus");
		out.bound = text(dict(b, @"contentDetails"), @"boundStreamId");
		out.scheduled_ms = parse_time_ms(text(dict(b, @"snippet"), @"scheduledStartTime"));
		return out;
	}

	// Adopts a broadcast already bound to our key. Our own broadcast from another print is deleted if it never went
	// live, or ended if still running. false = error (failed set).
	bool find_bound(const OwnStream &stream, const std::string &key, LiveFile &lf, std::optional<Broadcast> &out,
			Response &failed, bool &reused_unbound)
	{
		reused_unbound = false;
		for (const char *which : {"active", "upcoming"}) {
			const Response r = api_get(std::string("/liveBroadcasts?part=id,snippet,status,contentDetails"
							       "&broadcastType=all&maxResults=50&broadcastStatus=") +
							   which,
						   access_token);
			spend(kLiveCost);
			if (r.status != 200) {
				failed = r;
				return false;
			}
			for (NSDictionary *item in items_of(r)) {
				const Broadcast b = broadcast_from(item);
				if (b.bound != stream.id || b.status == "complete" || b.status == "revoked")
					continue;
				const bool ours = !lf.broadcast_id.empty() && b.id == lf.broadcast_id;
				if (!ours || filmanh_obs::same_print_key(lf.broadcast_key, key)) {
					out = b;
					return true;
				}
				// Our own broadcast from another print
				const bool active = std::string(which) == "active";
				const Response d =
					active ? api_send(@"POST",
							  "/liveBroadcasts/transition?broadcastStatus=complete&part=id,status&id=" +
								  form_escape(b.id),
							  nil)
					       : api_send(@"DELETE", "/liveBroadcasts?id=" + form_escape(b.id), nil);
				spend(kLiveCost);
				if (d.status < 200 || d.status >= 300) {
					// Otherwise two auto-start broadcasts would be bound to the same key
					YLOG(LOG_WARNING, "alte Übertragung eines anderen Drucks nicht %s (%ld)",
					     active ? "beendet" : "gelöscht", d.status);
					failed = d;
					return false;
				}
				YLOG(LOG_INFO, "alte Übertragung eines anderen Drucks %s", active ? "beendet" : "gelöscht");
			}
		}
		// Created by us but never bound (aborted while binding): reuse it
		if (!lf.broadcast_id.empty() && filmanh_obs::same_print_key(lf.broadcast_key, key)) {
			const Response r = api_get("/liveBroadcasts?part=id,snippet,status,contentDetails&id=" +
							   form_escape(lf.broadcast_id),
						   access_token);
			spend(kLiveCost);
			for (NSDictionary *item in items_of(r)) {
				const Broadcast b = broadcast_from(item);
				if (b.status == "created" || b.status == "ready") {
					out = b;
					reused_unbound = true; // never bound, so no thumbnail yet either
				}
			}
		}
		return true;
	}

	void run_live_task(const LiveTask &task, bool usable, bool can_write)
	{
		LiveStatus ls;
		ls.ticket = task.ticket;
		ls.job = LiveJob::Working;
		set_live(ls);
		// A prepared chat is only valid until the next job (otherwise a deleted one could linger)
		if (!task.stream_only)
			forget_own_chat();
		auto fail = [&](const std::string &error, bool retry) {
			ls.job = LiveJob::Failed;
			ls.error = error;
			ls.retry = retry;
			YLOG(LOG_WARNING, "Übertragung nicht eingerichtet: %s", error.c_str());
			set_live(ls);
		};
		if (!usable)
			return fail("nicht bei YouTube angemeldet", false);
		if (!can_write)
			return fail("Anmeldung ohne Schreibrecht – bitte abmelden und mit „Antworten in den Chat schreiben erlauben“ neu "
				    "anmelden",
				    false);
		if (!ensure_access()) {
			State st;
			{
				std::lock_guard<std::mutex> lock(m);
				st = status.state;
			}
			return st == State::Revoked ? fail("Anmeldung bei YouTube abgelaufen – bitte neu anmelden", false)
						    : fail("keine Verbindung zu Google", true);
		}
		bool retry = true;
		Response failed;
		LiveFile lf = load_live();
		const auto stream = ensure_stream(lf, failed);
		if (!stream)
			return fail(live_error(failed, retry), retry);
		ls.target = stream->target;
		if (task.stream_only) {
			ls.job = LiveJob::Ready;
			set_live(ls);
			return;
		}

		std::optional<Broadcast> b;
		bool reused_unbound = false;
		if (!find_bound(*stream, task.req.key, lf, b, failed, reused_unbound))
			return fail(live_error(failed, retry), retry);
		if (b && b.value().bound == stream->id) {
			ls.adopted = lf.broadcast_id != b->id;
			// Prepared in YouTube Studio, possibly without auto-start; one planned for later stays as it is
			ls.due = b->scheduled_ms <= int64_t(NSDate.date.timeIntervalSince1970 * 1000) + kDueAheadMs;
			YLOG(LOG_INFO, "%s Übertragung übernommen", ls.adopted ? "vorbereitete" : "eigene");
		} else {
			if (!b) {
				std::string title = youtube_text(task.req.title, 100, false);
				if (title.empty())
					title = "3D-Druck live";
				const std::string desc = youtube_text(task.req.description, 5000, true, 5000);
				const std::string privacy = task.req.privacy == "private" || task.req.privacy == "unlisted"
								    ? task.req.privacy
								    : "public";
				NSDictionary *body = @{
					@"snippet": @{
						@"title": ns(title),
						@"description": ns(desc),
						@"scheduledStartTime": ns(iso_now()),
					},
					@"status": @{@"privacyStatus": ns(privacy), @"selfDeclaredMadeForKids": @NO},
					@"contentDetails": @{@"enableAutoStart": @YES, @"enableAutoStop": @YES},
				};
				const Response r =
					api_send(@"POST", "/liveBroadcasts?part=id,snippet,status,contentDetails", body);
				spend(kLiveCost);
				if (r.status != 200 || text(r.json(), @"id").empty())
					return fail(live_error(r, retry), retry);
				b = broadcast_from(r.json());
				lf.broadcast_id = b->id;
				lf.broadcast_key = task.req.key;
				save_live(lf);
				ls.created = true;
				YLOG(LOG_INFO, "Übertragung angelegt (%s)", privacy.c_str());
			}
			ls.created = ls.created || reused_unbound;
			const Response r = api_send(@"POST",
						    "/liveBroadcasts/bind?part=id,contentDetails&id=" + form_escape(b->id) +
							    "&streamId=" + form_escape(stream->id),
						    nil);
			spend(kLiveCost);
			if (r.status != 200)
				return fail(live_error(r, retry), retry);
		}
		ls.job = LiveJob::Ready;
		ls.video_id = b->id;
		ls.title = b->title;
		{
			std::lock_guard<std::mutex> lock(m);
			own_chat_id = b->chat_id;
			own_video_id = b->id;
			own_title = b->title;
			own_until = std::chrono::steady_clock::now() + kOwnChatValid;
		}
		// If the chat is reading a different broadcast (e.g. an older one found on a manual start), switch
		if (!chat_id.empty() && chat_id != b->chat_id) {
			reset_chat();
			set_state(State::Searching);
		}
		set_live(ls);
	}

	// Deletes unused broadcasts. Until that has worked the file remembers that the broadcast is ours: otherwise the
	// next print would take it for one prepared in YouTube Studio and go live with the old title.
	void run_discards()
	{
		const auto now = std::chrono::steady_clock::now();
		std::vector<Discard> list;
		{
			std::lock_guard<std::mutex> lock(m);
			for (auto it = discards.begin(); it != discards.end();)
				if (it->at <= now) {
					list.push_back(std::move(*it));
					it = discards.erase(it);
				} else {
					++it;
				}
		}
		for (auto &job : list) {
			{
				std::lock_guard<std::mutex> lock(m);
				if (own_video_id == job.id) {
					own_chat_id.clear();
					own_video_id.clear();
					own_title.clear();
				}
			}
			const Response r = api_get("/liveBroadcasts?part=id,status&id=" + form_escape(job.id), access_token);
			spend(kLiveCost);
			if (r.status != 200) {
				postpone_discard(std::move(job), live_error_text(r));
				continue;
			}
			std::string status;
			for (NSDictionary *item in items_of(r))
				status = broadcast_from(item).status;
			if (status == "created" || status == "ready") {
				const Response d = api_send(@"DELETE", "/liveBroadcasts?id=" + form_escape(job.id), nil);
				spend(kLiveCost);
				if (d.status != 404 && (d.status < 200 || d.status >= 300)) {
					postpone_discard(std::move(job), live_error_text(d));
					continue;
				}
				YLOG(LOG_INFO, "ungenutzte Übertragung gelöscht");
			} else if (!status.empty()) {
				YLOG(LOG_INFO, "ungenutzte Übertragung bleibt (%s)", status.c_str());
				if (status != "complete" && status != "revoked")
					continue; // on air after all: still ours
			}
			LiveFile lf = load_live();
			if (lf.broadcast_id == job.id) {
				lf.broadcast_id.clear();
				lf.broadcast_key.clear();
				save_live(lf);
			}
		}
	}

	void postpone_discard(Discard job, const std::string &why)
	{
		if (++job.tries >= kDiscardTries) { // the next broadcast's setup clears it away
			YLOG(LOG_WARNING, "ungenutzte Übertragung nicht gelöscht: %s", why.c_str());
			return;
		}
		job.at = std::chrono::steady_clock::now() + std::chrono::seconds(std::min(15 << job.tries, 600));
		std::lock_guard<std::mutex> lock(m);
		discards.push_back(std::move(job));
	}

	// One step towards live per call: ready -> (testing ->) live. Repeats until live or about two minutes passed.
	void run_go_live()
	{
		constexpr int kTries = 24;
		GoLive job;
		{
			std::lock_guard<std::mutex> lock(m);
			if (!go_live_job)
				return;
			job = *go_live_job;
		}
		const auto later = [&](int seconds) {
			std::lock_guard<std::mutex> lock(m);
			if (go_live_job && go_live_job->video_id == job.video_id) {
				go_live_job->tries = job.tries + 1;
				go_live_job->other_way = job.other_way;
				go_live_job->at = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
			}
		};
		const auto done = [&] {
			std::lock_guard<std::mutex> lock(m);
			if (go_live_job && go_live_job->video_id == job.video_id)
				go_live_job.reset();
		};
		if (job.tries >= kTries) {
			YLOG(LOG_WARNING, "Übertragung nicht live geschaltet – in YouTube Studio „Live gehen“ klicken");
			{
				std::lock_guard<std::mutex> lock(m);
				if (live.video_id == job.video_id)
					live.go_live_failed = true;
			}
			gen++; // once: shows the hint in the window
			return done();
		}
		const Response r =
			api_get("/liveBroadcasts?part=id,status,contentDetails&id=" + form_escape(job.video_id), access_token);
		spend(kLiveCost);
		NSDictionary *item = nil;
		for (NSDictionary *i in items_of(r))
			item = i;
		if (r.status != 200)
			return later(5);
		if (!item)
			return done(); // deleted meanwhile
		const std::string status = broadcast_from(item).status;
		if (status == "live" || status == "liveStarting") {
			YLOG(LOG_INFO, "Übertragung ist live");
			return done();
		}
		if (status == "complete" || status == "revoked")
			return done();
		std::string to;
		if (status == "testing") {
			to = "live";
		} else if (status == "ready") {
			// With a monitor stream YouTube wants "testing" first
			const bool monitor =
				boolean(dict(dict(item, @"contentDetails"), @"monitorStream"), @"enableMonitorStream");
			to = monitor != job.other_way ? "testing" : "live";
		} else {
			return later(3); // created, testStarting: not yet
		}
		const Response t = api_send(@"POST",
					    "/liveBroadcasts/transition?broadcastStatus=" + to +
						    "&part=id,status&id=" + form_escape(job.video_id),
					    nil);
		spend(kLiveCost);
		if (t.status == 200) {
			YLOG(LOG_INFO, "Übertragung wird %s", to == "live" ? "live geschaltet" : "zum Testen geschaltet");
			return later(3);
		}
		// errorStreamInactive: YouTube doesn't see the video signal yet; try again shortly
		const std::string reason = t.reason();
		if (status == "ready" && reason == "invalidTransition")
			job.other_way = !job.other_way;
		YLOG(LOG_INFO, "Übertragung noch nicht live (%s)", reason.empty() ? std::to_string(t.status).c_str() : reason.c_str());
		later(5);
	}

	void send_thumbnails()
	{
		const auto now = std::chrono::steady_clock::now();
		std::vector<Thumb> list;
		{
			std::lock_guard<std::mutex> lock(m);
			for (auto it = thumbs.begin(); it != thumbs.end();)
				if (it->at <= now) {
					list.push_back(std::move(*it));
					it = thumbs.erase(it);
				} else {
					++it;
				}
		}
		for (auto &th : list) {
			NSData *data = [NSData dataWithBytes:th.data.data() length:th.data.size()];
			const Response r = request(@"POST", upload_base() + "/thumbnails/set?videoId=" + form_escape(th.video_id),
						   @{@"Authorization": [@"Bearer " stringByAppendingString:ns(access_token)],
						     @"Content-Type": ns(th.mime)},
						   data, 60);
			spend(kThumbnailCost);
			bool retry = false;
			const std::string result = r.status == 200 ? "ok" : live_error(r, retry);
			if (r.status == 200)
				YLOG(LOG_INFO, "Vorschaubild gesetzt (%zu KB)", th.data.size() / 1024);
			else
				YLOG(LOG_WARNING, "Vorschaubild nicht gesetzt: %s", result.c_str());
			{
				std::lock_guard<std::mutex> lock(m);
				if (live.video_id == th.video_id)
					live.thumbnail = result;
			}
			gen++;
			if (retry)
				postpone_thumbnail(std::move(th));
		}
	}

	void postpone_thumbnail(Thumb th)
	{
		if (++th.tries >= kThumbTries)
			return;
		th.at = std::chrono::steady_clock::now() + std::chrono::seconds(th.tries == 1 ? 20 : 60);
		std::lock_guard<std::mutex> lock(m);
		// A newer image for the same video wins
		if (std::none_of(thumbs.begin(), thumbs.end(), [&](const Thumb &t) { return t.video_id == th.video_id; }))
			thumbs.push_back(std::move(th));
	}

	void set_video(const std::string &id)
	{
		std::lock_guard<std::mutex> lock(m);
		status.video_id = id;
	}

	// ---------- Chapters (after the stream) ----------

	static std::string offset_text(int64_t ms)
	{
		const int64_t s = ms / 1000;
		char buf[32];
		if (s >= 3600)
			snprintf(buf, sizeof(buf), "%lld:%02lld:%02lld", (long long)(s / 3600), (long long)(s / 60 % 60),
				 (long long)(s % 60));
		else
			snprintf(buf, sizeof(buf), "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
		return buf;
	}

	static int64_t iso_ms(const std::string &iso)
	{
		@autoreleasepool {
			NSISO8601DateFormatter *f = [NSISO8601DateFormatter new];
			f.formatOptions = NSISO8601DateFormatWithInternetDateTime | NSISO8601DateFormatWithFractionalSeconds;
			NSDate *d = [f dateFromString:ns(iso)];
			if (!d) {
				f.formatOptions = NSISO8601DateFormatWithInternetDateTime;
				d = [f dateFromString:ns(iso)];
			}
			return d ? int64_t(d.timeIntervalSince1970 * 1000) : 0;
		}
	}

	// Lines "0:00 Title": first at 0:00, at least 10 s apart (YouTube's rules); empty = fewer than 3
	static std::string chapter_lines(const std::vector<Chapter> &list, int64_t start)
	{
		std::string out;
		int64_t last = -1;
		int count = 0;
		for (const Chapter &c : list) {
			int64_t off = count == 0 ? 0 : std::max<int64_t>(0, c.at_ms - start);
			if (count > 0 && off < last + 10000)
				continue;
			std::string title = youtube_text(c.title, 80, false);
			if (title.empty())
				continue;
			out += offset_text(off) + " " + title + "\n";
			last = off;
			count++;
		}
		return count >= 3 ? out : std::string();
	}

	// Description without our chapter block (heading and its time lines); the user's text around it stays
	static std::string without_chapters(const std::string &desc, const std::string &heading)
	{
		size_t from = 0, at = std::string::npos;
		while ((at = desc.find(heading + "\n", from)) != std::string::npos) {
			size_t end = at + heading.size() + 1;
			int lines = 0;
			while (end < desc.size() && std::isdigit(static_cast<unsigned char>(desc[end]))) {
				const size_t nl = desc.find('\n', end), stop = nl == std::string::npos ? desc.size() : nl;
				const size_t colon = desc.find(':', end);
				if (colon == std::string::npos || colon > end + 3)
					break;
				end = nl == std::string::npos ? stop : nl + 1;
				lines++;
			}
			if ((at == 0 || desc[at - 1] == '\n') && lines > 0) {
				std::string before = desc.substr(0, at), after = desc.substr(end);
				while (!before.empty() && before.back() == '\n')
					before.pop_back();
				after.erase(0, std::min(after.find_first_not_of('\n'), after.size()));
				return before + (before.empty() || after.empty() ? "" : "\n\n") + after;
			}
			from = at + 1;
		}
		return desc;
	}

	void retry_chapters(Chapters job, const char *why)
	{
		if (++job.tries >= 4) { // stays noted (kapitel.cpp): the next OBS start tries again
			YLOG(LOG_WARNING, "Kapitel nicht geschrieben: %s", why);
			return;
		}
		YLOG(LOG_INFO, "Kapitel: %s – neuer Versuch in 2 min", why);
		job.at = std::chrono::steady_clock::now() + std::chrono::minutes(2);
		std::lock_guard<std::mutex> lock(m);
		// A newer list for the same video wins
		if (std::none_of(chapter_jobs.begin(), chapter_jobs.end(),
				 [&](const Chapters &c) { return c.video_id == job.video_id; }))
			chapter_jobs.push_back(std::move(job));
	}

	void run_chapters(Chapters job)
	{
		auto again = [&](const char *why) { retry_chapters(std::move(job), why); };
		auto settled = [&] {
			std::lock_guard<std::mutex> lock(m);
			chapters_done.push_back(job.video_id);
		};
		// 0:00 of the recording is the moment the broadcast went live
		int64_t start = 0;
		{
			const Response r = api_get("/liveBroadcasts?part=id,snippet&id=" + form_escape(job.video_id), access_token);
			spend(kBroadcastCost);
			bool retry = false;
			if (r.status != 200) {
				const std::string why = live_error(r, retry);
				if (retry) // all times would be off by the seconds until YouTube went live
					return again(why.c_str());
			}
			id items = r.json()[@"items"];
			if (r.status == 200 && [items isKindOfClass:NSArray.class] && [items count] > 0)
				start = iso_ms(text(dict([items firstObject], @"snippet"), @"actualStartTime"));
		}
		if (start <= 0)
			start = job.fallback_start_ms;
		const std::string lines = chapter_lines(job.list, start);
		if (lines.empty()) {
			YLOG(LOG_INFO, "Kapitel: zu wenige Momente im Video");
			settled();
			return;
		}
		const Response v = api_get("/videos?part=snippet&id=" + form_escape(job.video_id), access_token);
		spend(kVideoCost);
		id items = v.json()[@"items"];
		NSDictionary *snippet =
			v.status == 200 && [items isKindOfClass:NSArray.class] && [items count] > 0 ? dict([items firstObject], @"snippet") : nil;
		if (!snippet || text(snippet, @"title").empty())
			return again(v.status == 200 ? "Video nicht gefunden" : live_error_text(v).c_str());
		// videos.update replaces the whole snippet: send it back unchanged except the description
		NSMutableDictionary *s = [snippet mutableCopy];
		for (NSString *k in @[@"publishedAt", @"channelId", @"thumbnails", @"channelTitle", @"liveBroadcastContent",
				      @"localized"])
			[s removeObjectForKey:k];
		if (!s[@"categoryId"])
			s[@"categoryId"] = @"28"; // Science & Technology
		// Written before (stream interrupted, second attempt): replace our block only
		const std::string desc = without_chapters(text(snippet, @"description"), job.heading);
		std::string full = desc + (desc.empty() ? "" : "\n\n") + job.heading + "\n" + lines;
		while (!full.empty() && full.back() == '\n')
			full.pop_back();
		const std::string clean = youtube_text(full, 5000, true, 5000);
		if (clean.size() < full.size() - 8) { // never cut the user's own text
			YLOG(LOG_WARNING, "Kapitel nicht geschrieben: Beschreibung wäre zu lang");
			settled();
			return;
		}
		s[@"description"] = ns(clean);
		const Response u = api_send(@"PUT", "/videos?part=snippet", @{@"id": ns(job.video_id), @"snippet": s});
		spend(kUpdateCost);
		if (u.status == 200) {
			YLOG(LOG_INFO, "Kapitel in die Beschreibung geschrieben");
			settled();
			return;
		}
		again(live_error_text(u).c_str());
	}

	std::string live_error_text(const Response &r)
	{
		bool retry;
		return live_error(r, retry);
	}

	// ---------- Sign-in ----------

	// given_up: the button was clicked again (e.g. the browser window was closed); a new sign-in has taken over
	void run_sign_in(std::string client_id, std::string client_secret, bool write, std::shared_ptr<std::atomic<bool>> given_up)
	{
		auto finish = [&](State s, const std::string &msg) {
			if (*given_up)
				return;
			{
				std::lock_guard<std::mutex> lock(m);
				status.message = msg;
			}
			set_state(s);
			gen++;
			cv.notify_all();
		};
		// Loopback receiver on 127.0.0.1 with any free port (Google's desktop clients accept any port)
		const int sock = socket(AF_INET, SOCK_STREAM, 0);
		if (sock < 0) {
			finish(State::NotConfigured, "Anmeldung: kein Empfänger möglich");
			return;
		}
		int one = 1;
		setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		sockaddr_in addr = {};
		addr.sin_family = AF_INET;
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		addr.sin_port = 0;
		socklen_t len = sizeof(addr);
		if (bind(sock, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(sock, 4) != 0 ||
		    getsockname(sock, (sockaddr *)&addr, &len) != 0) {
			close(sock);
			finish(State::NotConfigured, "Anmeldung: kein Empfänger möglich");
			return;
		}
		const std::string redirect = "http://127.0.0.1:" + std::to_string(ntohs(addr.sin_port));
		const std::string verifier = random_token(48), state = random_token(18);
		const std::string scope = write ? "https://www.googleapis.com/auth/youtube.force-ssl"
						: "https://www.googleapis.com/auth/youtube.readonly";
		const std::string url = auth_url + "?client_id=" + form_escape(client_id) +
					"&redirect_uri=" + form_escape(redirect) + "&response_type=code" +
					"&scope=" + form_escape(scope) + "&code_challenge=" + s256(verifier) +
					"&code_challenge_method=S256&state=" + state + "&access_type=offline&prompt=consent";

		// Open the browser; in tests fetch the page directly (it redirects straight to the receiver)
		std::thread fetcher;
		if (!test_file.empty()) {
			fetcher = std::thread([this, url] { request(@"GET", url, @{}, nil, 30); });
		} else {
			NSURL *u = [NSURL URLWithString:ns(url)];
			dispatch_async(dispatch_get_main_queue(), ^{
				[NSWorkspace.sharedWorkspace openURL:u];
			});
		}

		std::string code, error;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
		while (!stopping && !*given_up && code.empty() && error.empty() && std::chrono::steady_clock::now() < deadline) {
			pollfd p = {sock, POLLIN, 0};
			if (poll(&p, 1, 250) <= 0)
				continue;
			const int c = accept(sock, nullptr, nullptr);
			if (c < 0)
				continue;
			timeval tv = {5, 0};
			setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
			std::string req;
			char buf[2048];
			while (req.find("\r\n\r\n") == std::string::npos && req.size() < 16384) {
				const ssize_t n = recv(c, buf, sizeof(buf), 0);
				if (n <= 0)
					break;
				req.append(buf, size_t(n));
			}
			// GET /?state=…&code=…&scope=… HTTP/1.1
			std::string target;
			if (req.rfind("GET ", 0) == 0)
				target = req.substr(4, req.find(' ', 4) - 4);
			NSURLComponents *comp = [NSURLComponents componentsWithString:ns("http://127.0.0.1" + target)];
			std::map<std::string, std::string> q;
			for (NSURLQueryItem *item in comp.queryItems)
				q[str(item.name)] = str(item.value ?: @"");
			bool relevant = q.count("code") || q.count("error");
			std::string page;
			if (relevant && q["state"] != state) {
				relevant = false; // state mismatch: ignore (CSRF protection)
			}
			if (relevant && q.count("code")) {
				code = q["code"];
				page = "Angemeldet. Du kannst dieses Fenster schließen und zu OBS zurückkehren.";
			} else if (relevant) {
				error = q["error"];
				page = "Anmeldung abgebrochen (" + error + "). Du kannst dieses Fenster schließen.";
			} else {
				page = "FilMaNH für OBS wartet auf die Anmeldung bei Google.";
			}
			const std::string html = "<!doctype html><meta charset=utf-8><title>FilMaNH für OBS</title>"
						 "<body style=\"font:16px -apple-system,sans-serif;margin:3em\"><p>" +
						 page + "</p></body>";
			const std::string resp = "HTTP/1.1 " + std::string(relevant ? "200 OK" : "404 Not Found") +
						 "\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: " +
						 std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
			::send(c, resp.data(), resp.size(), 0);
			close(c);
		}
		close(sock);
		if (fetcher.joinable())
			fetcher.join();
		if (code.empty()) {
			finish(State::NotConfigured, error.empty() ? "Anmeldung: keine Antwort von Google (Zeit abgelaufen)"
								   : "Anmeldung abgebrochen: " + error);
			return;
		}

		std::vector<std::pair<std::string, std::string>> fields = {{"grant_type", "authorization_code"},
									    {"code", code},
									    {"client_id", client_id},
									    {"redirect_uri", redirect},
									    {"code_verifier", verifier}};
		if (!client_secret.empty())
			fields.push_back({"client_secret", client_secret});
		const Response r = post_form(token_url, fields);
		NSDictionary *j = r.json();
		if (r.status != 200 || text(j, @"refresh_token").empty()) {
			finish(State::NotConfigured, "Anmeldung fehlgeschlagen: " +
							     (r.error.empty() ? r.reason() + " " + r.message() : r.error));
			return;
		}
		Credentials c;
		c.client_id = client_id;
		c.client_secret = client_secret;
		c.refresh_token = text(j, @"refresh_token");
		c.scope = text(j, @"scope");
		// Channel name for the properties (1 unit), using the fresh token (the polling thread gets its own)
		const Response ch = api_get("/channels?part=snippet&mine=true", text(j, @"access_token"));
		spend(kVideoCost);
		NSDictionary *cj = ch.json();
		id items = cj[@"items"];
		if ([items isKindOfClass:NSArray.class] && [items count] > 0)
			c.channel = text(dict([items firstObject], @"snippet"), @"title");
		if (!save_credentials(test_file, c)) {
			finish(State::NotConfigured, "Anmeldung: Schlüsselbund nicht beschreibbar");
			return;
		}
		c.saved_ms = int64_t(NSDate.date.timeIntervalSince1970 * 1000);
		drop_access = true; // the old sign-in's token may have fewer rights or belong to another channel
		{
			std::lock_guard<std::mutex> lock(m);
			creds = c;
			status.can_write = c.can_write();
			status.signed_in_ms = c.saved_ms;
		}
		YLOG(LOG_INFO, "angemeldet%s", c.can_write() ? " (mit Schreibrecht)" : "");
		finish(State::Idle, c.channel.empty() ? "Angemeldet." : "Angemeldet als „" + c.channel + "“.");
	}

	// ---------- Chat ----------

	void reset_chat()
	{
		chat_id.clear();
		video_id.clear();
		page_token.clear();
		chat_title.clear();
		backlog_skipped = false;
		last_message_ms = 0;
		std::lock_guard<std::mutex> lock(m);
		outbox.clear(); // replies belong to the old chat
		status.video_id.clear();
		if (poll_state.phase == Poll::Phase::Opening || poll_state.phase == Poll::Phase::Open ||
		    poll_state.phase == Poll::Phase::Closing) {
			poll_state.phase = Poll::Phase::Closed; // ends with the chat, votes unknown
			poll_state.seq++;
		}
		poll_id.clear();
	}

	// Finds the live broadcast and its chat; false = none
	bool find_chat(const std::string &fixed_video)
	{
		if (!fixed_video.empty()) {
			const Response r =
				api_get("/videos?part=liveStreamingDetails,snippet&id=" + form_escape(fixed_video), access_token);
			spend(kVideoCost);
			NSDictionary *j = r.json();
			id items = j[@"items"];
			if (r.status == 200 && [items isKindOfClass:NSArray.class] && [items count] > 0) {
				NSDictionary *v = [items firstObject];
				chat_id = text(dict(v, @"liveStreamingDetails"), @"activeLiveChatId");
				video_id = fixed_video;
				set_video(video_id);
				chat_title = text(dict(v, @"snippet"), @"title");
				set_state(chat_id.empty() ? State::Searching : State::Connected, chat_title);
				return !chat_id.empty();
			}
			handle_error(r);
			return false;
		}
		{
			// Broadcast prepared by the plugin: use its chat directly
			std::unique_lock<std::mutex> lock(m);
			if (!own_chat_id.empty() && std::chrono::steady_clock::now() < own_until) {
				chat_id = own_chat_id;
				video_id = own_video_id;
				status.video_id = video_id; // m is held
				chat_title = own_title;
				own_until = std::chrono::steady_clock::time_point::max(); // until the stream ends
				lock.unlock();
				set_state(State::Connected, chat_title);
				YLOG(LOG_INFO, "Chat der eigenen Übertragung verbunden");
				return true;
			}
		}
		const Response r =
			api_get("/liveBroadcasts?part=id,snippet&broadcastStatus=active&broadcastType=all", access_token);
		spend(kBroadcastCost);
		NSDictionary *j = r.json();
		id items = j[@"items"];
		if (r.status == 200 && [items isKindOfClass:NSArray.class]) {
			for (NSDictionary *b in items) {
				const std::string id = text(dict(b, @"snippet"), @"liveChatId");
				if (!id.empty()) {
					chat_id = id;
					video_id = text(b, @"id");
					set_video(video_id);
					chat_title = text(dict(b, @"snippet"), @"title");
					set_state(State::Connected, chat_title);
					YLOG(LOG_INFO, "Chat des laufenden Streams gefunden");
					return true;
				}
			}
			set_state(State::Searching);
			return false;
		}
		handle_error(r);
		return false;
	}

	// Classifies an error; returns the delay until the next attempt
	double handle_error(const Response &r)
	{
		const std::string reason = r.reason();
		if (r.status == 401) {
			access_token.clear();
			return 1;
		}
		if (reason == "quotaExceeded" || reason == "dailyLimitExceeded") {
			set_state(State::QuotaExhausted);
			return 300;
		}
		if (reason == "liveChatEnded" || reason == "liveChatDisabled") {
			set_state(State::ChatEnded);
			return 30;
		}
		// Too many requests: says nothing about the chat itself
		if (reason == "rateLimitExceeded" || reason == "userRequestsExceedRateLimit" || r.status == 429)
			return 30;
		if (reason == "liveChatNotFound" || ((r.status == 403 || r.status == 404) && own_chat_active())) {
			// The prepared chat may be gone too (broadcast deleted): search again
			forget_own_chat();
			reset_chat();
			set_state(State::Searching);
			return 15;
		}
		const std::string detail = !r.error.empty()      ? r.error
					   : !r.message().empty() ? r.message()
								  : "HTTP " + std::to_string(r.status);
		YLOG(LOG_WARNING, "Fehler: %s", detail.c_str());
		set_state(State::Error, detail);
		return 30;
	}

	Message parse_message(NSDictionary *item)
	{
		Message msg;
		msg.id = text(item, @"id");
		NSDictionary *sn = dict(item, @"snippet");
		NSDictionary *au = dict(item, @"authorDetails");
		const std::string t = text(sn, @"type");
		msg.published_ms = parse_time_ms(text(sn, @"publishedAt"));
		msg.author = text(au, @"displayName");
		msg.channel = text(au, @"channelId");
		msg.avatar = text(au, @"profileImageUrl");
		msg.owner = boolean(au, @"isChatOwner");
		msg.moderator = boolean(au, @"isChatModerator");
		msg.member = boolean(au, @"isChatSponsor");
		msg.verified = boolean(au, @"isVerified");
		msg.text = text(sn, @"displayMessage");
		if (t == "textMessageEvent") {
			msg.type = "text";
			const std::string raw = text(dict(sn, @"textMessageDetails"), @"messageText");
			if (!raw.empty())
				msg.text = raw;
		} else if (t == "superChatEvent") {
			NSDictionary *d = dict(sn, @"superChatDetails");
			msg.type = "superchat";
			msg.amount = text(d, @"amountDisplayString");
			msg.tier = int(integer(d, @"tier"));
			msg.text = text(d, @"userComment");
		} else if (t == "superStickerEvent") {
			NSDictionary *d = dict(sn, @"superStickerDetails");
			msg.type = "supersticker";
			msg.amount = text(d, @"amountDisplayString");
			msg.tier = int(integer(d, @"tier"));
			msg.text = text(dict(d, @"superStickerMetadata"), @"altText");
		} else if (t == "newSponsorEvent") {
			msg.type = "member";
			msg.level = text(dict(sn, @"newSponsorDetails"), @"memberLevelName");
		} else if (t == "memberMilestoneChatEvent") {
			NSDictionary *d = dict(sn, @"memberMilestoneChatDetails");
			msg.type = "milestone";
			msg.level = text(d, @"memberLevelName");
			msg.months = int(integer(d, @"memberMonth"));
			msg.text = text(d, @"userComment");
		} else if (t == "membershipGiftingEvent") {
			NSDictionary *d = dict(sn, @"membershipGiftingDetails");
			msg.type = "gifting";
			msg.count = int(integer(d, @"giftMembershipsCount"));
			msg.level = text(d, @"giftMembershipsLevelName");
		} else if (t == "giftMembershipReceivedEvent") {
			msg.type = "gift_received";
			msg.level = text(dict(sn, @"giftMembershipReceivedDetails"), @"memberLevelName");
		} else if (t == "messageDeletedEvent") {
			msg.type = "deleted";
			msg.target = text(dict(sn, @"messageDeletedDetails"), @"deletedMessageId");
		} else if (t == "tombstone") {
			msg.type = "deleted"; // deleted message: the entry carries its ID
			msg.target = msg.id;
		} else if (t == "userBannedEvent") {
			msg.type = "banned";
			msg.target = text(dict(dict(sn, @"userBannedDetails"), @"bannedUserDetails"), @"channelId");
		} else if (t == "chatEndedEvent") {
			msg.type = "ended";
		} else {
			msg.type = ""; // other events (polls, members-only mode, gifts ...): not passed on
		}
		return msg;
	}

	// Polls the chat once; returns the delay until the next poll
	double poll_chat()
	{
		std::string path = "/liveChat/messages?liveChatId=" + form_escape(chat_id) +
				   "&part=id,snippet,authorDetails&maxResults=200&profileImageSize=64";
		if (!page_token.empty())
			path += "&pageToken=" + form_escape(page_token);
		const Response r = api_get(path, access_token);
		spend(kListCost);
		if (r.status == 400 && !page_token.empty()) {
			// No longer valid (e.g. after a long interruption): read on from the last message
			YLOG(LOG_INFO, "Chat wird neu aufgesetzt (%s)", r.reason().c_str());
			page_token.clear();
			backlog_skipped = false;
			return 5;
		}
		if (r.status != 200)
			return handle_error(r);
		NSDictionary *j = r.json();
		page_token = text(j, @"nextPageToken");
		std::vector<Message> fresh;
		bool ended = !text(j, @"offlineAt").empty();
		id items = j[@"items"];
		if ([items isKindOfClass:NSArray.class])
			for (NSDictionary *item in items) {
				Message msg = parse_message(item);
				if (msg.type == "ended")
					ended = true;
				if (!msg.type.empty())
					fresh.push_back(std::move(msg));
			}
		// The first page is the backlog from before connecting: don't show it (no flood of old messages)
		if (!backlog_skipped) {
			backlog_skipped = true;
			const bool resumed = last_message_ms > 0;
			if (resumed)
				std::erase_if(fresh, [this](const Message &msg) { return msg.published_ms <= last_message_ms; });
			last_message_ms = std::max<int64_t>(last_message_ms, 1);
			for (const auto &msg : fresh)
				last_message_ms = std::max(last_message_ms, msg.published_ms);
			if (!resumed)
				fresh.clear();
		}
		for (const auto &msg : fresh)
			last_message_ms = std::max(last_message_ms, msg.published_ms);
		if (!fresh.empty()) {
			std::lock_guard<std::mutex> lock(m);
			for (auto &msg : fresh) {
				msg.seq = ++seq;
				messages.push_back(std::move(msg));
			}
			while (messages.size() > kKeep)
				messages.pop_front();
		}
		if (ended) {
			set_state(State::ChatEnded);
			return 30;
		}
		set_state(State::Connected, chat_title);
		const double server = std::max(0.0, double(integer(j, @"pollingIntervalMillis")) / 1000.0);
		return server;
	}

	// Interval from the quota: spread the remainder evenly over the remaining expected stream time
	double budget_interval()
	{
		const int left = units_left() - kReserve;
		if (left < kListCost)
			return -1; // quota used up
		double hours;
		{
			std::lock_guard<std::mutex> lock(m);
			hours = config.expected_hours;
		}
		const double connected_h =
			std::chrono::duration<double>(std::chrono::steady_clock::now() - connected_since).count() / 3600.0;
		const double hours_left = std::max(0.5, hours - connected_h);
		return hours_left * 3600.0 / (double(left) / kListCost);
	}

	// ---------- Poll ----------

	void run_poll()
	{
		Poll want;
		std::string msg_id;
		{
			std::lock_guard<std::mutex> lock(m);
			want = poll_state;
			msg_id = poll_id;
		}
		auto set = [&](Poll::Phase phase, const std::vector<PollOption> *votes = nullptr) {
			std::lock_guard<std::mutex> lock(m);
			if (poll_state.seq != want.seq)
				return;
			poll_state.phase = phase;
			if (votes)
				poll_state.options = *votes;
			poll_state.seq++;
			gen++;
		};
		if (want.phase == Poll::Phase::Opening) {
			if (units_left() - kReserve < kInsertCost || chat_id.empty())
				return set(Poll::Phase::Failed);
			NSMutableArray *options = [NSMutableArray array];
			for (const PollOption &o : want.options)
				[options addObject:@{@"optionText": ns(youtube_text(o.text, 35, false))}];
			NSDictionary *body = @{
				@"snippet": @{
					@"liveChatId": ns(chat_id),
					@"type": @"pollEvent",
					@"pollDetails": @{@"metadata": @{@"questionText": ns(youtube_text(want.question, 100, false)),
									  @"options": options}},
				}
			};
			const Response r = api_send(@"POST", "/liveChat/messages?part=snippet", body);
			spend(kInsertCost);
			const std::string got = text(r.json(), @"id");
			if (r.status != 200 || got.empty()) {
				YLOG(LOG_WARNING, "Umfrage nicht gestartet (%s)", live_error_text(r).c_str());
				return set(Poll::Phase::Failed);
			}
			{
				std::lock_guard<std::mutex> lock(m);
				if (poll_state.seq == want.seq)
					poll_id = got;
			}
			YLOG(LOG_INFO, "Umfrage gestartet (%zu Antworten)", want.options.size());
			return set(Poll::Phase::Open);
		}
		if (want.phase != Poll::Phase::Closing || msg_id.empty() || std::chrono::steady_clock::now() < poll_retry_at)
			return;
		const Response r = api_send(@"POST",
					    "/liveChat/messages/transition?id=" + form_escape(msg_id) + "&status=closed&part=snippet",
					    nil);
		spend(kInsertCost);
		bool retry = false;
		if (r.status != 200)
			live_error(r, retry);
		if (retry && poll_close_tries + 1 < kCloseTries) {
			// Otherwise the poll would stay open in the chat until the stream ends
			std::lock_guard<std::mutex> lock(m);
			poll_close_tries++;
			poll_retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			return;
		}
		{
			std::lock_guard<std::mutex> lock(m);
			poll_id.clear();
			poll_close_tries = 0;
			poll_retry_at = {};
		}
		std::vector<PollOption> votes = want.options;
		id list = dict(dict(dict(r.json(), @"snippet"), @"pollDetails"), @"metadata")[@"options"];
		if (r.status == 200 && [list isKindOfClass:NSArray.class] && [list count] == votes.size()) {
			for (NSUInteger i = 0; i < votes.size(); i++) {
				id t = [list[i] isKindOfClass:NSDictionary.class] ? list[i][@"tally"] : nil;
				if ([t respondsToSelector:@selector(longLongValue)])
					votes[i].votes = [t longLongValue];
			}
			YLOG(LOG_INFO, "Umfrage geschlossen");
		} else {
			YLOG(LOG_WARNING, "Umfrage nicht geschlossen (%s)", live_error_text(r).c_str());
		}
		set(Poll::Phase::Closed, &votes);
	}

	void send_outbox()
	{
		std::vector<std::string> out;
		{
			std::lock_guard<std::mutex> lock(m);
			out.swap(outbox);
		}
		for (auto &t : out) {
			if (units_left() - kReserve < kInsertCost || chat_id.empty())
				break;
			NSDictionary *body = @{
				@"snippet": @{
					@"liveChatId": ns(chat_id),
					@"type": @"textMessageEvent",
					@"textMessageDetails": @{@"messageText": ns(t)},
				}
			};
			NSData *data = [NSJSONSerialization dataWithJSONObject:body options:0 error:nil];
			const Response r =
				request(@"POST", api + "/liveChat/messages?part=snippet",
					@{@"Authorization": [@"Bearer " stringByAppendingString:ns(access_token)],
					  @"Content-Type": @"application/json"},
					data);
			spend(kInsertCost);
			if (r.status != 200)
				YLOG(LOG_WARNING, "Antwort in den Chat nicht gesendet (%s)", r.reason().c_str());
		}
	}

	// chat_jobs: a queued reply or poll step ends the wait (not while the chat can't be served: it would spin)
	void wait(double seconds, bool chat_jobs = true)
	{
		std::unique_lock<std::mutex> lock(m);
		// Going live has its own pace (a step every few seconds), shorter than the chat's
		auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(int64_t(seconds * 1000));
		if (go_live_job && go_live_job->at < until)
			until = std::max(go_live_job->at, std::chrono::steady_clock::now());
		const auto not_after = [&](std::chrono::steady_clock::time_point at) {
			if (at < until)
				until = std::max(at, std::chrono::steady_clock::now());
		};
		for (const Chapters &c : chapter_jobs)
			not_after(c.at);
		for (const Discard &d : discards)
			not_after(d.at);
		for (const Thumb &t : thumbs)
			not_after(t.at);
		const auto closing_waits = [this] {
			return poll_state.phase == Poll::Phase::Closing && std::chrono::steady_clock::now() < poll_retry_at;
		};
		if (chat_jobs && closing_waits())
			not_after(poll_retry_at);
		// A queued reply only wakes us while a chat is connected (otherwise every wait would end immediately)
		const auto fresh = [](const auto &list) {
			return std::any_of(list.begin(), list.end(), [](const auto &job) { return job.tries == 0; });
		};
		cv.wait_until(lock, until, [&] {
			const bool poll_due = poll_state.phase == Poll::Phase::Opening ||
					      (poll_state.phase == Poll::Phase::Closing && !closing_waits());
			return stopping.load() || (chat_jobs && (!outbox.empty() || poll_due) && !chat_id.empty()) ||
			       live_task.has_value() ||
			       fresh(thumbs) || fresh(discards) || (go_live_job && go_live_job->tries == 0);
		});
	}

	bool own_chat_active()
	{
		std::lock_guard<std::mutex> lock(m);
		return !chat_id.empty() && chat_id == own_chat_id;
	}

	void forget_own_chat()
	{
		std::lock_guard<std::mutex> lock(m);
		own_chat_id.clear();
		own_video_id.clear();
		own_title.clear();
	}

	void run()
	{
		@autoreleasepool {
			load_quota();
			{
				std::lock_guard<std::mutex> lock(m);
				status.units_today = units;
				if (!creds_loaded) {
					creds = load_credentials(test_file);
					creds_loaded = true;
				}
				status.can_write = creds && creds->can_write();
				status.signed_in_ms = creds && creds->usable() ? creds->saved_ms : 0;
				if (creds && !creds->channel.empty() && status.message.empty())
					status.message = "Angemeldet als „" + creds->channel + "“.";
			}
		}
		bool was_live = false;
		while (!stopping) {
			@autoreleasepool {
				Config cfg;
				bool usable, signing, can_write, thumbs_waiting, discards_waiting, go_live_due;
				bool chapters_due = false;
				std::optional<LiveTask> task;
				{
					std::lock_guard<std::mutex> lock(m);
					cfg = config;
					usable = creds && creds->usable();
					can_write = creds && creds->can_write();
					signing = status.state == State::SigningIn;
					status.budget = cfg.budget_units;
					if (!signing)
						task.swap(live_task);
					const auto now = std::chrono::steady_clock::now();
					thumbs_waiting = std::any_of(thumbs.begin(), thumbs.end(), [&](const Thumb &t) { return t.at <= now; });
					discards_waiting =
						std::any_of(discards.begin(), discards.end(), [&](const Discard &d) { return d.at <= now; });
					go_live_due = go_live_job && now >= go_live_job->at;
					chapters_due = std::any_of(chapter_jobs.begin(), chapter_jobs.end(),
								   [&](const Chapters &c) { return c.at <= now; });
				}
				if (signing) {
					// Wait only for the sign-in to end; a pending job would wake wait() at once
					std::unique_lock<std::mutex> lock(m);
					cv.wait_for(lock, std::chrono::seconds(1),
						    [this] { return stopping.load() || status.state != State::SigningIn; });
					continue;
				}
				// Broadcast setup and thumbnails go first (rare, few units)
				if (task) {
					run_live_task(*task, usable, can_write);
					continue;
				}
				if (discards_waiting) {
					if (usable && ensure_access()) {
						run_discards();
					} else {
						std::vector<Discard> list;
						{
							std::lock_guard<std::mutex> lock(m);
							list.swap(discards);
						}
						if (usable) // no connection right now; signed out: the next setup clears them away
							for (auto &d : list)
								postpone_discard(std::move(d), "keine Verbindung zu Google");
					}
					continue;
				}
				if (go_live_due && !filmanh_obs::streaming_active()) {
					// Stream ended meanwhile: never switch an orphaned broadcast live later
					std::lock_guard<std::mutex> lock(m);
					go_live_job.reset();
					continue;
				}
				if (go_live_due) {
					if (usable && ensure_access()) {
						run_go_live();
					} else {
						std::lock_guard<std::mutex> lock(m);
						go_live_job.reset();
						YLOG(LOG_WARNING, "Übertragung nicht live geschaltet: nicht angemeldet");
					}
					continue;
				}
				if (chapters_due) {
					// Taken out only here: a job due while something else ran first stays queued
					std::optional<Chapters> job;
					{
						std::lock_guard<std::mutex> lock(m);
						const auto now = std::chrono::steady_clock::now();
						for (auto it = chapter_jobs.begin(); it != chapter_jobs.end(); ++it)
							if (it->at <= now) {
								job = std::move(*it);
								chapter_jobs.erase(it);
								break;
							}
					}
					if (!job)
						continue;
					if (usable && can_write && ensure_access())
						run_chapters(std::move(*job));
					else if (usable && can_write)
						retry_chapters(std::move(*job), "keine Verbindung zu Google");
					else
						YLOG(LOG_WARNING, "Kapitel nicht geschrieben: %s",
						     usable ? "Anmeldung ohne Schreibrecht" : "nicht angemeldet");
					continue;
				}
				if (thumbs_waiting) {
					if (usable && ensure_access()) {
						send_thumbnails();
					} else {
						YLOG(LOG_WARNING, "Vorschaubild nicht gesetzt: %s",
						     usable ? "keine Verbindung zu Google" : "nicht angemeldet");
						std::vector<Thumb> list;
						{
							std::lock_guard<std::mutex> lock(m);
							list.swap(thumbs);
						}
						if (usable)
							for (auto &t : list)
								postpone_thumbnail(std::move(t));
					}
					continue;
				}
				if (!usable) {
					State keep;
					{
						std::lock_guard<std::mutex> lock(m);
						keep = status.state;
					}
					if (keep != State::Revoked)
						set_state(State::NotConfigured);
					reset_chat();
					wait(2);
					continue;
				}
				const bool live = filmanh_obs::streaming_active();
				if (!live) {
					if (was_live) {
						YLOG(LOG_INFO, "Stream beendet – Chat getrennt");
						forget_own_chat(); // the broadcast ends with the stream
					}
					was_live = false;
					reset_chat();
					set_state(State::Idle);
					wait(2);
					continue;
				}
				if (!was_live) {
					was_live = true;
					connected_since = std::chrono::steady_clock::now();
				}
				if (units_left() - kReserve < kListCost) {
					set_state(State::QuotaExhausted);
					wait(60, false);
					continue;
				}
				if (!ensure_access()) {
					wait(access_token.empty() ? 10 : 1, false);
					continue;
				}
				State st;
				{
					std::lock_guard<std::mutex> lock(m);
					st = status.state;
				}
				if (st == State::ChatEnded) {
					// Ended: search again only once a new stream is running (different chat). The
					// prepared chat counts as done only if it ended itself.
					const bool own = own_chat_active();
					reset_chat();
					if (own)
						forget_own_chat();
					wait(30);
					find_chat(cfg.video_id);
					continue;
				}
				if (chat_id.empty()) {
					if (!find_chat(cfg.video_id)) {
						wait(30);
						continue;
					}
				}
				run_poll();
				send_outbox();
				const double server = poll_chat();
				const double budget = budget_interval();
				double interval = std::max({server, budget, kMinInterval});
				if (budget < 0)
					interval = 60;
				interval = std::min(interval, kMaxInterval);
				{
					// Store only; no property refresh on every poll (it disturbs typing)
					std::lock_guard<std::mutex> lock(m);
					status.interval_s = interval;
				}
				wait(interval);
			}
		}
	}
};

Client &Client::shared()
{
	static Client c;
	return c;
}

Client::Client() : impl(std::make_unique<Impl>()) {}
Client::~Client() = default;

void Client::set_test_file(const std::string &path)
{
	impl->test_file = path;
	auto env = [](const char *name, std::string &target) {
		if (const char *v = getenv(name))
			target = v;
	};
	env("FILMANH_YOUTUBE_API", impl->api);
	env("FILMANH_YOUTUBE_AUTH_URL", impl->auth_url);
	env("FILMANH_YOUTUBE_TOKEN_URL", impl->token_url);
	env("FILMANH_YOUTUBE_REVOKE_URL", impl->revoke_url);
}

void Client::start()
{
	std::lock_guard<std::mutex> lock(impl->m);
	if (impl->started)
		return;
	impl->started = true;
	impl->stopping = false;
	NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
	cfg.HTTPCookieStorage = nil;
	cfg.URLCache = nil;
	impl->session = [NSURLSession sessionWithConfiguration:cfg];
	impl->worker = std::thread([this] { impl->run(); });
}

void Client::stop()
{
	{
		std::lock_guard<std::mutex> lock(impl->m);
		if (!impl->started)
			return;
		impl->stopping = true;
		for (NSURLSessionTask *t in impl->tasks)
			[t cancel];
	}
	impl->cv.notify_all();
	if (impl->worker.joinable())
		impl->worker.join();
	if (impl->signer.joinable())
		impl->signer.join();
	[impl->session invalidateAndCancel];
	impl->session = nil;
	std::lock_guard<std::mutex> lock(impl->m);
	impl->started = false;
}

void Client::configure(const Config &config)
{
	std::lock_guard<std::mutex> lock(impl->m);
	impl->config = config;
	impl->config.budget_units = std::clamp(config.budget_units, 500, 10000000);
	impl->config.expected_hours = std::clamp(config.expected_hours, 0.5, 48.0);
	impl->status.budget = impl->config.budget_units;
}

Status Client::status() const
{
	std::lock_guard<std::mutex> lock(impl->m);
	return impl->status;
}

uint64_t Client::generation() const
{
	return impl->gen.load();
}

void Client::sign_in(const std::string &client_id, const std::string &client_secret)
{
	{
		std::lock_guard<std::mutex> lock(impl->m);
		if (!impl->started)
			return;
		impl->status.state = State::SigningIn;
		impl->status.message.clear();
		impl->gen++;
	}
	// One still waiting for the browser is given up; the new thread waits for it (this one is the UI thread)
	if (impl->sign_in_given_up)
		*impl->sign_in_given_up = true;
	impl->sign_in_given_up = std::make_shared<std::atomic<bool>>(false);
	bool write;
	std::string secret = client_secret;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		write = impl->config.write_access;
		// Signing in again (e.g. after expiry): the secret is already in the Keychain
		if (secret.empty() && impl->creds && impl->creds->client_id == client_id)
			secret = impl->creds->client_secret;
	}
	impl->signer = std::thread([this, client_id, secret, write, given_up = impl->sign_in_given_up,
				    before = std::move(impl->signer)]() mutable {
		if (before.joinable())
			before.join();
		@autoreleasepool {
			impl->run_sign_in(client_id, secret, write, given_up);
		}
	});
}

void Client::sign_out()
{
	std::string token;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		if (impl->creds)
			token = impl->creds->refresh_token;
		impl->creds.reset();
		impl->creds_loaded = true;
		impl->drop_access = true;
		impl->status.message = "Abgemeldet.";
		impl->status.can_write = false;
		impl->status.signed_in_ms = 0;
		impl->gen++;
		delete_credentials(impl->test_file);
	}
	// Revoke at Google in the background (result ignored; the local sign-in is already gone)
	if (!token.empty()) {
		std::string url = impl->revoke_url;
		NSMutableURLRequest *req = [NSMutableURLRequest requestWithURL:[NSURL URLWithString:ns(url)]];
		req.HTTPMethod = @"POST";
		[req setValue:@"application/x-www-form-urlencoded" forHTTPHeaderField:@"Content-Type"];
		const std::string body = "token=" + form_escape(token);
		req.HTTPBody = [NSData dataWithBytes:body.data() length:body.size()];
		NSURLSession *s = impl->session;
		if (s)
			[[s dataTaskWithRequest:req] resume];
	}
	impl->cv.notify_all();
}

std::vector<Message> Client::messages_since(uint64_t seq) const
{
	std::lock_guard<std::mutex> lock(impl->m);
	std::vector<Message> out;
	for (const auto &msg : impl->messages)
		if (msg.seq > seq)
			out.push_back(msg);
	return out;
}

uint64_t Client::last_seq() const
{
	std::lock_guard<std::mutex> lock(impl->m);
	return impl->seq;
}

uint64_t Client::prepare_broadcast(const BroadcastRequest &request)
{
	uint64_t ticket;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		ticket = ++impl->next_ticket;
		impl->live_task = Impl::LiveTask{ticket, false, request};
		impl->live = LiveStatus{};
		impl->live.ticket = ticket;
		impl->live.job = LiveJob::Working;
	}
	impl->cv.notify_all();
	return ticket;
}

uint64_t Client::prepare_stream()
{
	uint64_t ticket;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		ticket = ++impl->next_ticket;
		impl->live_task = Impl::LiveTask{ticket, true, {}};
		impl->live = LiveStatus{};
		impl->live.ticket = ticket;
		impl->live.job = LiveJob::Working;
	}
	impl->cv.notify_all();
	return ticket;
}

LiveStatus Client::live_status() const
{
	std::lock_guard<std::mutex> lock(impl->m);
	return impl->live;
}

void Client::discard_broadcast(const std::string &video_id)
{
	if (video_id.empty())
		return;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		impl->discards.push_back(Impl::Discard{video_id});
	}
	impl->cv.notify_all();
}

void Client::go_live(const std::string &video_id)
{
	if (video_id.empty())
		return;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		impl->go_live_job = Impl::GoLive{video_id};
	}
	impl->cv.notify_all();
}

void Client::set_thumbnail(const std::string &video_id, std::vector<uint8_t> image, const std::string &mime)
{
	if (video_id.empty() || image.empty())
		return;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		impl->thumbs.push_back(Impl::Thumb{video_id, mime, std::move(image), 0, {}});
	}
	impl->cv.notify_all();
}

void Client::set_chapters(const std::string &video_id, std::vector<Chapter> chapters, int64_t fallback_start_ms,
			  const std::string &heading, int delay_s)
{
	if (video_id.empty() || chapters.size() < 3)
		return;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		Impl::Chapters job{video_id, heading, std::move(chapters), fallback_start_ms, 0,
				   std::chrono::steady_clock::now() + std::chrono::seconds(delay_s)};
		std::erase_if(impl->chapter_jobs, [&](const Impl::Chapters &c) { return c.video_id == video_id; });
		impl->chapter_jobs.push_back(std::move(job));
	}
	impl->cv.notify_all();
}

std::string Client::take_chapters_done()
{
	std::lock_guard<std::mutex> lock(impl->m);
	if (impl->chapters_done.empty())
		return {};
	std::string id = std::move(impl->chapters_done.front());
	impl->chapters_done.erase(impl->chapters_done.begin());
	return id;
}

uint64_t Client::start_poll(const std::string &question, const std::vector<std::string> &options)
{
	if (options.size() < 2 || options.size() > 4)
		return 0;
	uint64_t number;
	{
		std::lock_guard<std::mutex> lock(impl->m);
		const Poll::Phase ph = impl->poll_state.phase;
		if (impl->status.state != State::Connected || !impl->status.can_write || ph == Poll::Phase::Opening ||
		    ph == Poll::Phase::Open || ph == Poll::Phase::Closing)
			return 0;
		Poll p;
		p.seq = impl->poll_state.seq + 1;
		p.phase = Poll::Phase::Opening;
		p.question = question;
		for (const std::string &o : options)
			p.options.push_back({o, -1});
		number = p.seq;
		impl->poll_state = std::move(p);
		impl->poll_close_tries = 0;
		impl->poll_retry_at = {};
	}
	impl->cv.notify_all();
	return number;
}

void Client::close_poll()
{
	{
		std::lock_guard<std::mutex> lock(impl->m);
		if (impl->poll_state.phase != Poll::Phase::Open)
			return;
		impl->poll_state.phase = Poll::Phase::Closing;
		impl->poll_state.seq++;
	}
	impl->cv.notify_all();
}

Poll Client::current_poll() const
{
	std::lock_guard<std::mutex> lock(impl->m);
	return impl->poll_state;
}

std::string chat_text(const std::string &t)
{
	constexpr NSUInteger kMax = 200; // YouTube's limit in characters
	const std::string whole = youtube_text(t, NSUIntegerMax, false);
	return ns(whole).length <= kMax ? whole : youtube_text(whole, kMax - 1, false) + "…";
}

bool Client::send(const std::string &t)
{
	{
		std::lock_guard<std::mutex> lock(impl->m);
		if (impl->status.state != State::Connected || !impl->status.can_write || impl->outbox.size() >= 5)
			return false;
		impl->outbox.push_back(chat_text(t));
	}
	impl->cv.notify_all();
	return true;
}

} // namespace youtube
