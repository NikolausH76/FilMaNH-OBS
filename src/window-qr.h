#pragma once

#include <string>

// Reads the pairing QR code from FilMaNH's window on this Mac via ScreenCaptureKit (FilMaNH windows only, nothing
// stored). Needs the Screen Recording permission. Blocks up to 5 s plus 5 s per window: background thread only.

enum class WindowScan {
	Found,
	NoWindow, // no visible FilMaNH window (not running, minimized or on another computer)
	NoQr,
	NoPermission,
	Failed,
};

struct WindowScanResult {
	WindowScan result = WindowScan::Failed;
	std::string link;
	std::string detail;
};

WindowScanResult pair_link_from_filmanh_window();
