#import <Foundation/Foundation.h>

#include "pairing-task.h"

#include "filmanh-client.h"
#include "source-common.h"
#include "window-qr.h"

#include <functional>
#include <mutex>
#include <thread>

namespace filmanh_obs {
namespace {

constexpr const char *kDeviceName = "OBS Studio";

std::mutex mutex;
std::thread worker;
PairTaskState state;
std::string confirm_link; // never display: contains the pairing secret

void finish(std::string text, obs_text_info_type type, PairStage stage = PairStage::Idle)
{
	std::lock_guard<std::mutex> lock(mutex);
	state.stage = stage;
	state.message = std::move(text);
	state.type = type;
	state.message_ms = now_ms();
	state.seq++;
}

std::string outcome_text(const filmanh::PairOutcome &out, obs_text_info_type &type)
{
	type = OBS_TEXT_INFO_ERROR;
	switch (out.result) {
	case filmanh::PairResult::Ok:
		type = OBS_TEXT_INFO_NORMAL;
		return fill(T("Pair.Ok"), {{"computer", out.computer}});
	case filmanh::PairResult::InvalidLink:
		return T("Pair.InvalidLink");
	case filmanh::PairResult::NotLocal:
		return fill(T("Pair.NotLocal"), {{"detail", out.message}});
	case filmanh::PairResult::Unreachable:
		return fill(T("Pair.Unreachable"), {{"detail", out.message}});
	case filmanh::PairResult::Foreign:
		return T("Pair.Foreign");
	case filmanh::PairResult::Closed:
		return T("Pair.Closed");
	case filmanh::PairResult::Storage:
		return T("Pair.Storage");
	case filmanh::PairResult::Cancelled:
		return T("Pair.Cancelled");
	case filmanh::PairResult::Failed:
		break;
	}
	return fill(T("Pair.Failed"), {{"detail", out.message}});
}

void pair_now(const std::string &link)
{
	const filmanh::PairOutcome out = filmanh::Client::shared().pair(link, kDeviceName);
	obs_text_info_type type;
	std::string text = outcome_text(out, type);
	if (type != OBS_TEXT_INFO_NORMAL)
		blog(LOG_WARNING, "[filmanh] Koppeln: %s", text.c_str());
	finish(std::move(text), type);
}

void run(std::string clipboard_link, std::string direct_link)
{
	@autoreleasepool {
		if (!direct_link.empty()) {
			pair_now(direct_link);
			return;
		}
		const WindowScanResult scan = pair_link_from_filmanh_window();
		blog(LOG_INFO, "[filmanh] QR-Code im FilMaNH-Fenster: %s",
		     scan.result == WindowScan::Found          ? "gefunden"
		     : scan.result == WindowScan::NoWindow     ? "kein Fenster von FilMaNH"
		     : scan.result == WindowScan::NoQr         ? "kein QR-Code im Fenster"
		     : scan.result == WindowScan::NoPermission ? "keine Berechtigung für Bildschirmaufnahme"
							       : "Fehler");
		if (scan.result == WindowScan::Found) {
			pair_now(scan.link);
			return;
		}
		// Clipboard fallback: show the target first and wait for confirmation
		if (!clipboard_link.empty()) {
			if (auto info = filmanh::describe_link(clipboard_link)) {
				std::string hosts;
				for (const auto &h : info->hosts)
					hosts += (hosts.empty() ? "" : ", ") + h;
				std::lock_guard<std::mutex> lock(mutex);
				confirm_link = clipboard_link;
				state.stage = PairStage::NeedsConfirm;
				state.confirm_text = info->computer + " (" + hosts + ")";
				state.message.clear();
				state.seq++;
				return;
			}
			finish(T("Pair.InvalidLink"), OBS_TEXT_INFO_ERROR);
			return;
		}
		switch (scan.result) {
		case WindowScan::NoPermission:
			finish(T("Pair.NoPermission"), OBS_TEXT_INFO_ERROR);
			break;
		case WindowScan::NoQr:
			finish(T("Pair.NoQr"), OBS_TEXT_INFO_ERROR);
			break;
		case WindowScan::NoWindow:
			finish(T("Pair.NoWindow"), OBS_TEXT_INFO_ERROR);
			break;
		default:
			finish(fill(T("Pair.ScanFailed"), {{"detail", scan.detail}}), OBS_TEXT_INFO_ERROR);
			break;
		}
	}
}

bool launch(std::function<void()> job)
{
	// Join the previous (finished) thread outside the lock
	std::thread old;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state.stage == PairStage::Running)
			return false;
		old.swap(worker);
	}
	if (old.joinable())
		old.join();
	std::lock_guard<std::mutex> lock(mutex);
	if (state.stage == PairStage::Running || worker.joinable())
		return false;
	state.stage = PairStage::Running;
	state.message.clear();
	state.seq++;
	worker = std::thread(std::move(job));
	return true;
}

} // namespace

bool start_pairing(const std::string &clipboard_link, const std::string &direct_link)
{
	return launch([clipboard_link, direct_link] { run(clipboard_link, direct_link); });
}

bool confirm_pairing()
{
	std::string link;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state.stage != PairStage::NeedsConfirm)
			return false;
		link.swap(confirm_link);
		state.stage = PairStage::Idle;
	}
	return launch([link] {
		@autoreleasepool {
			pair_now(link);
		}
	});
}

void cancel_confirmation()
{
	std::lock_guard<std::mutex> lock(mutex);
	if (state.stage != PairStage::NeedsConfirm)
		return;
	confirm_link.clear();
	state.stage = PairStage::Idle;
	state.confirm_text.clear();
	state.seq++;
}

void set_pairing_message(const std::string &text, obs_text_info_type type)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state.stage == PairStage::Running)
			return; // the running pairing reports its own result
	}
	finish(text, type);
}

PairTaskState pairing_state()
{
	std::lock_guard<std::mutex> lock(mutex);
	return state;
}

uint64_t pairing_seq()
{
	std::lock_guard<std::mutex> lock(mutex);
	return state.seq;
}

void stop_pairing()
{
	std::thread t;
	{
		std::lock_guard<std::mutex> lock(mutex);
		t.swap(worker);
		confirm_link.clear();
	}
	if (t.joinable())
		t.join();
}

} // namespace filmanh_obs
