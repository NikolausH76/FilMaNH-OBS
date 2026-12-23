// YouTube thumbnail, 1280 x 720: the current print's model (rendered through a private model source) with an
// optional logo and the print's facts. Falls back to the print file's preview image if no 3D model is available
// after 10 minutes.
#pragma once

#include "cancel.h"

#include <obs.h>

#include <cstdint>
#include <future>
#include <string>

namespace filmanh_obs {

class LiveThumbnail {
public:
	// Graphics thread only, queued via obs_queue_task rather than run from the tick callback: OBS holds a lock
	// there under which no graphics context may be entered.
	void begin(const std::string &serial, const std::string &video_id, int64_t job_id, const std::string &logo);
	void tick(float seconds);
	void cancel();
	~LiveThumbnail();

private:
	// OBS may destroy the source itself on shutdown (before the plugin); then only forget the pointer.
	static void destroyed(void *data, calldata_t *);
	void release();
	void end_upload(); // ends a running download, waits for the rest of the upload task
	obs_source_t *model_ = nullptr;
	std::string serial_, video_id_, logo_;
	int64_t job_id_ = 0;
	double waited_ = 0;
	double settle_ = 0;
	std::future<void> upload_;
	filmanh::CancelFlag cancel_ = filmanh::make_cancel();
};

} // namespace filmanh_obs
