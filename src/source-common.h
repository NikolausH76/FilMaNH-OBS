// Helpers shared by the OBS sources
#pragma once

#include <obs-module.h>

#include "filmanh-model.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <utility>

namespace filmanh_obs {

inline const char *T(const char *key)
{
	return obs_module_text(key);
}

// Test mode (pairing stored in a file instead of the keychain); only then is the hidden "pair_link" field used.
inline bool test_mode()
{
	static const bool on = getenv("FILMANH_OBS_PAIRING_FILE") != nullptr;
	return on;
}

inline int64_t now_ms()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
		.count();
}

// Replaces "{key}" placeholders
inline std::string fill(std::string text, std::initializer_list<std::pair<const char *, std::string>> values)
{
	for (const auto &[key, value] : values) {
		const std::string token = std::string("{") + key + "}";
		for (size_t pos = 0; (pos = text.find(token, pos)) != std::string::npos; pos += value.size())
			text.replace(pos, token.size(), value);
	}
	return text;
}

// A saved printer that FilMaNH does not currently report stays selectable
inline obs_property_t *add_printer_list(obs_properties_t *props, const filmanh::Snapshot *snap,
					const std::string &serial)
{
	obs_property_t *p =
		obs_properties_add_list(props, "printer", T("Printer"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T("Printer.Auto"), "");
	bool found = serial.empty();
	if (snap)
		for (const auto &pr : snap->printers) {
			std::string label = pr.name.empty() ? pr.serial : pr.name;
			if (!pr.model.empty() && pr.model != label)
				label += " (" + pr.model + ")";
			obs_property_list_add_string(p, label.c_str(), pr.serial.c_str());
			found = found || pr.serial == serial;
		}
	if (!found)
		obs_property_list_add_string(p, fill(T("Printer.Missing"), {{"serial", serial}}).c_str(), serial.c_str());
	return p;
}

} // namespace filmanh_obs
