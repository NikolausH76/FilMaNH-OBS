// "FilMaNH Musik" source: plays a looping playlist decoded with AudioToolbox and feeds the audio to OBS.
// Controlled through the OBS media controls and their hotkeys.

#import <AudioToolbox/AudioToolbox.h>
#import <Foundation/Foundation.h>

#include <obs-module.h>
#include <util/platform.h>

#include "music-source.h"
#include "settings-store.h"
#include "source-common.h"
#include "source-props.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace filmanh_obs;

constexpr const char *kSourceId = "filmanh_music";
constexpr uint32_t kChunk = 1024;            // frames per output (~21 ms at 48 kHz)
constexpr uint64_t kLeadNs = 40'000'000;     // deliver this far ahead of the playback time
constexpr int64_t kPreviousRestartMs = 3000; // "previous" after 3 s restarts the track instead

NSArray<NSString *> *audio_extensions()
{
	return @[@"mp3", @"m4a", @"aac", @"wav", @"aif", @"aiff", @"flac", @"caf"];
}

NSString *ns(const std::string &s)
{
	return [NSString stringWithUTF8String:s.c_str()] ?: @"";
}

// Folders expand to the audio files inside, sorted by name
std::vector<std::string> expand(const std::vector<std::string> &entries)
{
	@autoreleasepool {
		std::vector<std::string> out;
		NSFileManager *fm = NSFileManager.defaultManager;
		for (const auto &e : entries) {
			NSString *path = ns(e);
			BOOL dir = NO;
			if (![fm fileExistsAtPath:path isDirectory:&dir] || !dir) {
				out.push_back(e); // missing files are skipped (and logged) during playback
				continue;
			}
			NSArray<NSString *> *names = [[fm contentsOfDirectoryAtPath:path error:nil]
				sortedArrayUsingSelector:@selector(localizedStandardCompare:)];
			for (NSString *name in names)
				if ([audio_extensions() containsObject:name.pathExtension.lowercaseString])
					out.push_back([path stringByAppendingPathComponent:name].UTF8String);
		}
		return out;
	}
}

std::string clock_text(int64_t ms)
{
	const int64_t s = std::max<int64_t>(0, ms / 1000);
	char buf[32];
	snprintf(buf, sizeof(buf), "%lld:%02lld", (long long)(s / 60), (long long)(s % 60));
	return buf;
}

struct Decoder {
	ExtAudioFileRef file = nullptr;
	uint32_t channels = 2;
	double file_rate = 0;
	int64_t duration_ms = 0;
	std::string title;

	bool open(const std::string &path, uint32_t rate, std::string &error)
	{
		close();
		@autoreleasepool {
			NSURL *url = [NSURL fileURLWithPath:ns(path)];
			OSStatus st = ExtAudioFileOpenURL((__bridge CFURLRef)url, &file);
			if (st != noErr || !file) {
				file = nullptr;
				error = "nicht lesbar (" + std::to_string(st) + ")";
				return false;
			}
			AudioStreamBasicDescription in = {};
			UInt32 size = sizeof(in);
			ExtAudioFileGetProperty(file, kExtAudioFileProperty_FileDataFormat, &size, &in);
			file_rate = in.mSampleRate > 0 ? in.mSampleRate : rate;
			channels = in.mChannelsPerFrame == 1 ? 1 : 2;

			// Planar float at the OBS sample rate; AudioToolbox converts
			AudioStreamBasicDescription out = {};
			out.mSampleRate = rate;
			out.mFormatID = kAudioFormatLinearPCM;
			out.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked |
					   kAudioFormatFlagIsNonInterleaved;
			out.mBitsPerChannel = 32;
			out.mChannelsPerFrame = channels;
			out.mFramesPerPacket = 1;
			out.mBytesPerFrame = 4;
			out.mBytesPerPacket = 4;
			st = ExtAudioFileSetProperty(file, kExtAudioFileProperty_ClientDataFormat, sizeof(out), &out);
			if (st != noErr) {
				error = "Format nicht unterstützt (" + std::to_string(st) + ")";
				close();
				return false;
			}
			SInt64 frames = 0;
			size = sizeof(frames);
			ExtAudioFileGetProperty(file, kExtAudioFileProperty_FileLengthFrames, &size, &frames);
			duration_ms = frames > 0 ? static_cast<int64_t>(frames * 1000.0 / file_rate) : 0;

			// Title from the metadata (ID3), else the file name
			NSString *name = path.empty() ? @"" : ns(path).lastPathComponent.stringByDeletingPathExtension;
			AudioFileID af = nullptr;
			size = sizeof(af);
			if (ExtAudioFileGetProperty(file, kExtAudioFileProperty_AudioFile, &size, &af) == noErr && af) {
				CFDictionaryRef info = nullptr;
				size = sizeof(info);
				if (AudioFileGetProperty(af, kAudioFilePropertyInfoDictionary, &size, &info) == noErr && info) {
					NSDictionary *d = CFBridgingRelease(info);
					NSString *t = [d[@kAFInfoDictionary_Title] isKindOfClass:NSString.class]
							      ? d[@kAFInfoDictionary_Title]
							      : nil;
					NSString *a = [d[@kAFInfoDictionary_Artist] isKindOfClass:NSString.class]
							      ? d[@kAFInfoDictionary_Artist]
							      : nil;
					if (t.length)
						name = a.length ? [NSString stringWithFormat:@"%@ – %@", a, t] : t;
				}
			}
			const char *t = name.UTF8String; // NULL on invalid UTF-16 in the metadata
			title = t ? t : "";
			return true;
		}
	}

	void close()
	{
		if (file)
			ExtAudioFileDispose(file);
		file = nullptr;
	}

	~Decoder() { close(); }
};

struct Music {
	obs_source_t *source = nullptr;
	uint32_t rate = 48000;
	std::thread thread;
	std::mutex mutex;
	std::condition_variable cv;

	// Guarded by mutex
	bool stopping = false;
	std::vector<std::string> files;
	std::vector<size_t> order; // play order (shuffled in random mode)
	size_t index = 0;          // position in order
	bool loop = true;
	bool shuffle = false;
	bool pause_inactive = false;
	bool resume_on_activate = false;
	obs_media_state state = OBS_MEDIA_STATE_PLAYING;
	bool reopen = true;
	int64_t seek_ms = -1;
	bool broken = false; // no file in the playlist is playable
	std::string title;
	int64_t duration_ms = 0;
	int64_t position_ms = 0;
	std::mt19937 rng{std::random_device{}()};

	std::string current_file() const { return index < order.size() ? files[order[index]] : std::string(); }

	// The current track stays current if it is still in the list
	void make_order(const std::string &keep)
	{
		order.resize(files.size());
		for (size_t i = 0; i < order.size(); i++)
			order[i] = i;
		if (shuffle)
			std::shuffle(order.begin(), order.end(), rng);
		index = 0;
		for (size_t i = 0; i < order.size(); i++)
			if (!keep.empty() && files[order[i]] == keep) {
				if (shuffle)
					std::swap(order[0], order[i]); // shuffled: current track first
				else
					index = i;
				return;
			}
		reopen = true;
	}

	// false: end of the playlist (no loop)
	bool advance(bool wrap_always)
	{
		reopen = true;
		if (order.empty())
			return false;
		if (++index < order.size())
			return true;
		index = 0;
		if (!loop && !wrap_always)
			return false;
		if (shuffle && order.size() > 1) {
			const size_t last = order.back();
			std::shuffle(order.begin(), order.end(), rng);
			if (order.front() == last) // avoid the same track twice in a row
				std::swap(order.front(), order.back());
		}
		return true;
	}

	void run();
};

void Music::run()
{
	Decoder dec;
	std::vector<float> left(kChunk), right(kChunk);
	struct {
		AudioBufferList list;
		AudioBuffer second;
	} buffers = {};
	uint64_t next_ts = 0;
	int64_t frames_played = 0;
	int64_t frames_of_track = 0; // frames since this track was opened (0 = none yet)
	size_t failures = 0;          // tracks in a row without audio

	std::unique_lock<std::mutex> lock(mutex);
	while (!stopping) {
		@autoreleasepool {
			if (reopen) {
				dec.close();
				reopen = false;
				seek_ms = -1; // a seek only applies to the track it was made in
				frames_played = 0;
				frames_of_track = 0;
				position_ms = 0;
			}
			if (state != OBS_MEDIA_STATE_PLAYING || files.empty() || broken) {
				if (state == OBS_MEDIA_STATE_STOPPED || files.empty()) {
					dec.close();
					position_ms = 0;
				}
				next_ts = 0;
				cv.wait(lock);
				continue;
			}
			if (!dec.file) {
				const std::string path = current_file();
				std::string error;
				lock.unlock();
				const bool ok = dec.open(path, rate, error);
				lock.lock();
				if (stopping)
					break;
				if (reopen)
					continue; // playlist or track changed meanwhile
				if (!ok) {
					blog(LOG_WARNING, "[filmanh] Musik: %s – %s", path.c_str(), error.c_str());
					if (++failures >= files.size()) {
						broken = true;
						title.clear();
						continue;
					}
					advance(true);
					continue;
				}
				frames_played = 0;
				frames_of_track = 0;
				title = dec.title;
				duration_ms = dec.duration_ms;
				position_ms = 0;
				blog(LOG_INFO, "[filmanh] Musik: %s", title.c_str());
				lock.unlock();
				obs_source_media_started(source);
				lock.lock();
				continue;
			}
			if (seek_ms >= 0) {
				// Seek without the lock; this can take a while for long MP3 files
				const int64_t ms = std::clamp<int64_t>(seek_ms, 0, std::max<int64_t>(0, duration_ms));
				seek_ms = -1;
				lock.unlock();
				ExtAudioFileSeek(dec.file, static_cast<SInt64>(ms * dec.file_rate / 1000.0));
				lock.lock();
				frames_played = ms * rate / 1000;
				position_ms = ms;
				next_ts = 0;
				continue;
			}
			lock.unlock();

			buffers.list.mNumberBuffers = dec.channels;
			AudioBuffer *b = buffers.list.mBuffers;
			b[0] = {1, kChunk * 4, left.data()};
			if (dec.channels == 2)
				b[1] = {1, kChunk * 4, right.data()};
			UInt32 frames = kChunk;
			const OSStatus st = ExtAudioFileRead(dec.file, &frames, &buffers.list);

			if (st != noErr || frames == 0) {
				lock.lock();
				if (st != noErr)
					blog(LOG_WARNING, "[filmanh] Musik: Lesefehler %d in %s", (int)st, title.c_str());
				dec.close();
				if (frames_of_track == 0) {
					// Silent tracks count as failures so an all-silent playlist does not spin
					if (++failures >= files.size()) {
						broken = true;
						title.clear();
						continue;
					}
					advance(true);
					cv.wait_for(lock, std::chrono::milliseconds(200),
						    [&] { return stopping || state != OBS_MEDIA_STATE_PLAYING; });
					continue;
				}
				if (!advance(false)) {
					state = OBS_MEDIA_STATE_ENDED;
					lock.unlock();
					obs_source_media_ended(source);
					lock.lock();
				}
				continue;
			}

			// Pace output by the clock; resync after pause, seek or stall
			const uint64_t now = os_gettime_ns();
			if (!next_ts || next_ts + 500'000'000 < now)
				next_ts = now;
			obs_source_audio audio = {};
			audio.data[0] = reinterpret_cast<const uint8_t *>(left.data());
			if (dec.channels == 2)
				audio.data[1] = reinterpret_cast<const uint8_t *>(right.data());
			audio.frames = frames;
			audio.speakers = dec.channels == 1 ? SPEAKERS_MONO : SPEAKERS_STEREO;
			audio.format = AUDIO_FORMAT_FLOAT_PLANAR;
			audio.samples_per_sec = rate;
			audio.timestamp = next_ts;
			obs_source_output_audio(source, &audio);
			next_ts += uint64_t(frames) * 1'000'000'000ull / rate;
			frames_played += frames;
			frames_of_track += frames;

			lock.lock();
			failures = 0;
			position_ms = frames_played * 1000 / rate;
			const int64_t wait_ns = int64_t(next_ts - kLeadNs) - int64_t(os_gettime_ns());
			if (wait_ns > 0)
				cv.wait_for(lock, std::chrono::nanoseconds(wait_ns), [&] {
					return stopping || reopen || seek_ms >= 0 || state != OBS_MEDIA_STATE_PLAYING;
				});
		}
	}
}

void music_apply(void *data, obs_data_t *s)
{
	auto *m = static_cast<Music *>(data);
	std::vector<std::string> entries;
	obs_data_array_t *array = obs_data_get_array(s, "playlist");
	for (size_t i = 0; array && i < obs_data_array_count(array); i++) {
		obs_data_t *item = obs_data_array_item(array, i);
		const char *value = obs_data_get_string(item, "value");
		if (value && *value)
			entries.emplace_back(value);
		obs_data_release(item);
	}
	obs_data_array_release(array);
	std::vector<std::string> files = expand(entries);

	{
		std::lock_guard<std::mutex> lock(m->mutex);
		const bool was_empty = m->files.empty();
		const bool shuffle = obs_data_get_bool(s, "shuffle");
		m->loop = obs_data_get_bool(s, "loop");
		const bool pause_inactive = obs_data_get_bool(s, "pause_inactive");
		if (files != m->files || shuffle != m->shuffle) {
			const std::string keep = m->current_file();
			m->files = std::move(files);
			m->shuffle = shuffle;
			m->make_order(keep);
			m->broken = false;
			if (was_empty && !m->files.empty() && m->state == OBS_MEDIA_STATE_ENDED)
				m->state = OBS_MEDIA_STATE_PLAYING;
		}
		if (pause_inactive != m->pause_inactive) {
			m->pause_inactive = pause_inactive;
			const bool active = m->source && obs_source_active(m->source);
			if (pause_inactive && !active && m->state == OBS_MEDIA_STATE_PLAYING) {
				m->state = OBS_MEDIA_STATE_PAUSED;
				m->resume_on_activate = true;
			} else if (!pause_inactive && m->resume_on_activate) {
				m->state = OBS_MEDIA_STATE_PLAYING;
				m->resume_on_activate = false;
			}
		}
	}
	m->cv.notify_all();
}

void music_update(void *data, obs_data_t *own)
{
	obs_data_t *s = settings::compose(kSourceId, own);
	music_apply(data, s);
	obs_data_release(s);
}

void music_defaults(obs_data_t *s)
{
	// Bundled tracks (plugin Resources/music) start the default playlist
	obs_data_array_t *array = obs_data_array_create();
	if (char *dir = obs_module_file("music")) {
		for (const auto &file : expand({dir})) {
			obs_data_t *item = obs_data_create();
			obs_data_set_string(item, "value", file.c_str());
			obs_data_set_bool(item, "selected", false);
			obs_data_set_bool(item, "hidden", false);
			obs_data_array_push_back(array, item);
			obs_data_release(item);
		}
		bfree(dir);
	}
	obs_data_set_default_array(s, "playlist", array);
	obs_data_array_release(array);
	obs_data_set_default_bool(s, "loop", true);
	obs_data_set_default_bool(s, "shuffle", false);
	obs_data_set_default_bool(s, "pause_inactive", false);
}

void go_next(Music &m);

bool next_clicked(obs_properties_t *, obs_property_t *, void *data)
{
	// Directly, not through the OBS media queue, so the UI already shows the new track afterwards
	auto *m = static_cast<Music *>(data);
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		go_next(*m);
	}
	m->cv.notify_all();
	return true;
}

// Settings in the FilMaNH window
obs_properties_t *music_settings(void *data)
{
	auto *m = static_cast<Music *>(data);
	std::string info;
	obs_text_info_type type = OBS_TEXT_INFO_NORMAL;
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		auto playing = [&](const char *key) {
			return fill(T(key), {{"title", m->title},
					     {"time", clock_text(m->position_ms)},
					     {"duration", clock_text(m->duration_ms)},
					     {"n", std::to_string(m->index + 1)},
					     {"count", std::to_string(m->files.size())}});
		};
		if (m->files.empty()) {
			info = T("Music.Info.Empty");
		} else if (m->broken) {
			info = T("Music.Info.Broken");
			type = OBS_TEXT_INFO_ERROR;
		} else if (m->state == OBS_MEDIA_STATE_PLAYING && !m->title.empty()) {
			info = playing("Music.Info.Playing");
		} else if (m->state == OBS_MEDIA_STATE_PAUSED && !m->title.empty()) {
			info = playing("Music.Info.Paused");
		} else if (m->state == OBS_MEDIA_STATE_ENDED) {
			info = T("Music.Info.Ended");
		} else if (m->state == OBS_MEDIA_STATE_STOPPED) {
			info = T("Music.Info.Stopped");
		}
	}
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;
	if (!info.empty()) {
		p = obs_properties_add_text(props, "music_info", info.c_str(), OBS_TEXT_INFO);
		obs_property_text_set_info_type(p, type);
		obs_property_text_set_info_word_wrap(p, true);
	}
	obs_properties_add_button2(props, "next", T("Music.Next"), next_clicked, m);
	const std::string filter = std::string(T("Music.Filter")) +
				   " (*.mp3 *.m4a *.aac *.wav *.aif *.aiff *.flac *.caf);;" + T("Music.AllFiles") + " (*.*)";
	obs_properties_add_editable_list(props, "playlist", T("Music.Playlist"), OBS_EDITABLE_LIST_TYPE_FILES,
					 filter.c_str(), nullptr);
	p = obs_properties_add_text(props, "music_help", T("Music.Help"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	obs_properties_add_bool(props, "loop", T("Music.Loop"));
	obs_properties_add_bool(props, "shuffle", T("Music.Shuffle"));
	obs_properties_add_bool(props, "pause_inactive", T("Music.PauseInactive"));
	return props;
}

obs_properties_t *music_properties(void *data)
{
	return source_properties(static_cast<Music *>(data)->source, settings::kMusic);
}

void *music_create(obs_data_t *settings, obs_source_t *source)
{
	auto *m = new Music();
	m->source = source;
	obs_audio_info oai = {};
	if (obs_get_audio_info(&oai) && oai.samples_per_sec)
		m->rate = oai.samples_per_sec;
	music_update(m, settings);
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		// A new source is not in a scene yet: with "pause when inactive", start once it is shown
		if (m->pause_inactive && !obs_source_active(source)) {
			m->state = OBS_MEDIA_STATE_PAUSED;
			m->resume_on_activate = true;
		}
	}
	m->thread = std::thread([m] { m->run(); });
	return m;
}

void music_destroy(void *data)
{
	auto *m = static_cast<Music *>(data);
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		m->stopping = true;
	}
	m->cv.notify_all();
	if (m->thread.joinable())
		m->thread.join();
	delete m;
}

template<typename F> void with(void *data, F f)
{
	auto *m = static_cast<Music *>(data);
	{
		std::lock_guard<std::mutex> lock(m->mutex);
		f(*m);
	}
	m->cv.notify_all();
}

void play_from_start_if_done(Music &m)
{
	if (m.state == OBS_MEDIA_STATE_ENDED || m.state == OBS_MEDIA_STATE_STOPPED) {
		m.index = 0;
		m.reopen = true;
	}
	m.broken = false;
	m.state = OBS_MEDIA_STATE_PLAYING;
}

// Show the new track right away (file name until the metadata is read)
void show_upcoming(Music &m)
{
	@autoreleasepool {
		NSString *name = ns(m.current_file()).lastPathComponent.stringByDeletingPathExtension;
		const char *t = name.UTF8String;
		m.title = t ? t : "";
		m.duration_ms = 0;
		m.position_ms = 0;
	}
}

// Next/previous do not start playback while paused; after stop or end, play the selected track
void resume_unless_paused(Music &m)
{
	if (m.state == OBS_MEDIA_STATE_PAUSED)
		return;
	m.broken = false;
	m.state = OBS_MEDIA_STATE_PLAYING;
}

void go_next(Music &m)
{
	if (m.order.empty())
		return;
	m.advance(true);
	show_upcoming(m);
	resume_unless_paused(m);
}

} // namespace

void register_music_source()
{
	settings::register_kind({kSourceId, settings::kMusic, music_defaults, music_settings});
	obs_source_info info = {};
	info.id = kSourceId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_AUDIO | OBS_SOURCE_CONTROLLABLE_MEDIA;
	info.icon_type = OBS_ICON_TYPE_AUDIO_OUTPUT;
	info.get_name = [](void *) { return T("Music.SourceName"); };
	info.create = music_create;
	info.destroy = music_destroy;
	info.update = music_update;
	info.get_defaults = music_defaults;
	info.get_properties = music_properties;
	info.activate = [](void *data) {
		with(data, [](Music &m) {
			if (m.resume_on_activate) {
				m.resume_on_activate = false;
				m.state = OBS_MEDIA_STATE_PLAYING;
			}
		});
	};
	info.deactivate = [](void *data) {
		with(data, [](Music &m) {
			if (m.pause_inactive && m.state == OBS_MEDIA_STATE_PLAYING) {
				m.state = OBS_MEDIA_STATE_PAUSED;
				m.resume_on_activate = true;
			}
		});
	};
	info.media_play_pause = [](void *data, bool pause) {
		with(data, [pause](Music &m) {
			m.resume_on_activate = false;
			if (pause) {
				if (m.state == OBS_MEDIA_STATE_PLAYING)
					m.state = OBS_MEDIA_STATE_PAUSED;
			} else {
				play_from_start_if_done(m);
			}
		});
	};
	info.media_restart = [](void *data) {
		with(data, [](Music &m) {
			m.make_order({});
			m.index = 0;
			m.reopen = true;
			m.broken = false;
			m.state = OBS_MEDIA_STATE_PLAYING;
		});
	};
	info.media_stop = [](void *data) {
		with(data, [](Music &m) {
			m.state = OBS_MEDIA_STATE_STOPPED;
			m.index = 0;
			m.reopen = true;
		});
	};
	info.media_next = [](void *data) { with(data, [](Music &m) { go_next(m); }); };
	info.media_previous = [](void *data) {
		with(data, [](Music &m) {
			if (m.order.empty())
				return;
			if (m.position_ms > kPreviousRestartMs && m.state != OBS_MEDIA_STATE_STOPPED &&
			    m.state != OBS_MEDIA_STATE_ENDED) {
				m.seek_ms = 0;
			} else {
				m.index = (m.index + m.order.size() - 1) % m.order.size();
				m.reopen = true;
				show_upcoming(m);
			}
			resume_unless_paused(m);
		});
	};
	info.media_get_duration = [](void *data) -> int64_t {
		auto *m = static_cast<Music *>(data);
		std::lock_guard<std::mutex> lock(m->mutex);
		return m->duration_ms;
	};
	info.media_get_time = [](void *data) -> int64_t {
		auto *m = static_cast<Music *>(data);
		std::lock_guard<std::mutex> lock(m->mutex);
		return m->position_ms;
	};
	info.media_set_time = [](void *data, int64_t ms) { with(data, [ms](Music &m) { m.seek_ms = ms; }); };
	info.media_get_state = [](void *data) -> obs_media_state {
		auto *m = static_cast<Music *>(data);
		std::lock_guard<std::mutex> lock(m->mutex);
		if (m->broken)
			return OBS_MEDIA_STATE_ERROR;
		if (m->files.empty())
			return OBS_MEDIA_STATE_NONE;
		return m->state;
	};
	obs_register_source(&info);
}
