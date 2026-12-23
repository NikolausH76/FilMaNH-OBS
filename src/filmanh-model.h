// FilMaNH state as delivered by the phone API (GET /v1/state); only the fields the plugin uses.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace filmanh {

struct Slot {
	int slot_id = 0;
	std::optional<int64_t> spool_id;
	std::string material; // reported by the printer; empty = no filament or unknown
	std::string color;    // "#RRGGBB" reported by the printer; empty = unknown
	std::optional<int> remain_pct;
	bool active = false;
	bool printing = false;
	// FilMaNH check `swapped` or `removed`: the printer's report applies, not the assigned spool
	bool mismatch = false;
};

struct Unit {
	int ams_id = 0;
	std::string kind; // as in FilMaNH: ams, ams_lite, ams_2_pro, ams_ht, ams_3h, u1, heads, cfs, ace, mmu, external …; empty = unknown
	std::optional<double> humidity_pct;
	std::optional<double> temp_c;
	std::vector<Slot> slots;
};

struct Spool {
	int64_t id = 0;
	int64_t number = 0;
	std::string vendor, name, material, color_name;
	std::vector<std::string> colors; // "#RRGGBB", several for multicolor filament
	double remaining_g = 0;
	double initial_g = 0; // weight when the spool was added (less than nominal for opened spools)
	double nominal_g = 0; // net_weight_g; basis for the price per gram
	// Purchase price in minor units (net/gross); empty = no price
	std::optional<int64_t> price_net_minor, price_gross_minor;
	std::string currency;
};

// Minor units (cents): so far and expected in total
struct Amounts {
	std::string currency;
	int64_t so_far_net = 0, so_far_gross = 0, total_net = 0, total_gross = 0;
};

struct PrintFilament {
	int idx = 0; // 1-based as in Bambu Studio
	std::string material, color;
	std::optional<int> ams_id, slot_id;
	std::optional<int64_t> spool_id;
	double planned_g = 0, printed_g = 0;
	std::optional<int> layers_left, last_layer;
	// "Is the spool enough?" forecast, only while printing
	bool has_forecast = false, enough = true;
	double need_g = 0, have_g = 0, backup_g = 0;
	std::vector<int64_t> backup_ids;
	std::optional<int> empty_at_layer, empty_in_min;
};

// Current or last seen print (`print`, FilMaNH 1.2.7 or later)
struct PrintInfo {
	int64_t job_id = 0; // folder drucke/<job_id>
	std::string name, state, design_id;
	// FilMaNH: start and end (ms since 1970; 0 = unknown), duration according to the print file (s; 0 = unknown)
	int64_t started_ms = 0, ended_ms = 0, prediction_s = 0;
	bool analyzed = false, booked = false;
	std::vector<PrintFilament> filaments;
	std::optional<int> next_layer, next_idx, next_in_min; // next filament change
	std::optional<Amounts> material, energy, machine;
	bool material_incomplete = false;
	std::vector<std::string> files;
	bool running() const { return state == "running"; }
};

struct Alert {
	std::string code, text;
};

struct Printer {
	std::string serial, name, model;
	bool connected = false;
	bool two_nozzles = false; // H2D/H2C: two external holders (left 254, right 255); H3C/P3C: inputs 247–255
	std::string state; // printer gcode_state: RUNNING, PAUSE, PREPARE, FINISH, FAILED, IDLE …
	std::optional<int> percent, remaining_min, layer, total_layers;
	// Current temperatures (°C) of the active nozzle and the bed
	std::optional<double> nozzle_temp_c, bed_temp_c;
	// FilMaNH 1.2.7 or later: chamber (H2 only), speed level 1–4, remaining time as shown in FilMaNH (also copied
	// into remaining_min), alerts, print
	std::optional<double> chamber_temp_c;
	std::optional<int> speed_level, remaining_min_corrected;
	std::vector<Alert> alerts;
	std::optional<PrintInfo> print;
	std::string job; // set only while printing
	std::vector<Unit> units;
	// FilMaNH 1.4.15 or later: what /v1/station/camera delivers, "jpeg" or "h264"; empty = no camera (or older FilMaNH)
	std::string camera;

	bool printing() const { return state == "RUNNING" || state == "PAUSE" || state == "PREPARE"; }

	// Only if it matches the printer state: right after a new print starts, `print` still describes the previous
	// one for a few seconds.
	const PrintInfo *current_print() const { return print && print->running() == printing() ? &*print : nullptr; }

	const Slot *printing_slot() const
	{
		for (const auto &u : units)
			for (const auto &s : u.slots)
				if (s.printing)
					return &s;
		return nullptr;
	}
};

struct Snapshot {
	std::string computer, version;
	std::vector<std::string> addresses;
	int port = 0;
	bool show_gross = true; // FilMaNH setting
	double low_threshold_g = 0; // "almost empty" threshold (FilMaNH setting); 0 = unknown
	std::vector<Printer> printers;
	std::map<int64_t, Spool> spools;
	int64_t received_ms = 0; // system clock

	const Spool *spool(std::optional<int64_t> id) const
	{
		if (!id)
			return nullptr;
		auto it = spools.find(*id);
		return it == spools.end() ? nullptr : &it->second;
	}

	// The spool actually in the slot; none if FilMaNH reports a mismatch
	const Spool *slot_spool(const Slot &slot) const { return slot.mismatch ? nullptr : spool(slot.spool_id); }

	const Printer *find(const std::string &serial) const
	{
		for (const auto &p : printers)
			if (p.serial == serial)
				return &p;
		return nullptr;
	}

	// Empty serial ("Automatic"): the printing printer (preferring recent); if none prints, recent (the last one
	// printing, so its result stays visible after the print ends); otherwise the first connected one.
	const Printer *pick(const std::string &serial, const std::string &recent = {}) const
	{
		if (!serial.empty())
			return find(serial);
		const Printer *r = recent.empty() ? nullptr : find(recent);
		if (r && r->connected && r->printing())
			return r;
		for (const auto &p : printers)
			if (p.connected && p.printing())
				return &p;
		if (r)
			return r;
		for (const auto &p : printers)
			if (p.connected)
				return &p;
		return printers.empty() ? nullptr : &printers.front();
	}
};

} // namespace filmanh
