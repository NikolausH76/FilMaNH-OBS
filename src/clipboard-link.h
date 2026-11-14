#pragma once

#include <CoreGraphics/CoreGraphics.h>

#include <string>

// Pairing link from the clipboard, as text or as an image containing the QR code; empty if none
std::string pair_link_from_clipboard();

std::string pair_link_in_image(CGImageRef image);
