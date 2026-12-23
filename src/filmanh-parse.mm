#import <Foundation/Foundation.h>

#include "filmanh-parse.h"
#include "utf8.h"

#include <cctype>
#include <climits>
#include <cmath>

namespace filmanh {
namespace {

NSDictionary *as_dict(id v)
{
	return [v isKindOfClass:NSDictionary.class] ? v : nil;
}

NSArray *as_array(id v)
{
	return [v isKindOfClass:NSArray.class] ? v : nil;
}

std::string str(NSDictionary *d, NSString *key)
{
	id v = d[key];
	const char *c = [v isKindOfClass:NSString.class] ? [(NSString *)v UTF8String] : nullptr;
	return c ? std::string(c) : std::string();
}

std::optional<double> num(NSDictionary *d, NSString *key)
{
	id v = d[key];
	if ([v isKindOfClass:NSNumber.class])
		return [(NSNumber *)v doubleValue];
	return std::nullopt;
}

// Rejects values outside the int range (casting them would be undefined behavior)
std::optional<int> integer(NSDictionary *d, NSString *key)
{
	if (auto v = num(d, key))
		if (std::isfinite(*v) && *v >= INT_MIN && *v <= INT_MAX)
			return static_cast<int>(*v);
	return std::nullopt;
}

std::optional<int64_t> int64(NSDictionary *d, NSString *key)
{
	id v = d[key];
	if ([v isKindOfClass:NSNumber.class])
		return [(NSNumber *)v longLongValue];
	return std::nullopt;
}

bool flag(NSDictionary *d, NSString *key)
{
	id v = d[key];
	return [v isKindOfClass:NSNumber.class] && [(NSNumber *)v boolValue];
}

std::vector<std::string> strings(NSDictionary *d, NSString *key)
{
	std::vector<std::string> out;
	for (id v in as_array(d[key]))
		if ([v isKindOfClass:NSString.class])
			if (const char *c = [(NSString *)v UTF8String])
				out.emplace_back(c);
	return out;
}

Slot parse_slot(NSDictionary *d)
{
	Slot s;
	s.slot_id = integer(d, @"slot_id").value_or(0);
	s.spool_id = int64(d, @"spool_id");
	s.material = str(d, @"material");
	s.color = str(d, @"color");
	s.remain_pct = integer(d, @"remain_pct");
	s.active = flag(d, @"active");
	s.printing = flag(d, @"printing");
	return s;
}

Unit parse_unit(NSDictionary *d)
{
	Unit u;
	u.ams_id = integer(d, @"ams_id").value_or(0);
	u.kind = str(d, @"kind");
	u.humidity_pct = num(d, @"humidity_pct");
	u.temp_c = num(d, @"temp_c");
	for (id v in as_array(d[@"slots"]))
		if (NSDictionary *sd = as_dict(v))
			u.slots.push_back(parse_slot(sd));
	return u;
}

double grams(NSDictionary *d, NSString *key)
{
	const auto g = num(d, key);
	return g && std::isfinite(*g) && *g >= 0 && *g < 1e6 ? *g : 0;
}

std::optional<Amounts> parse_amounts(NSDictionary *d)
{
	if (!d)
		return std::nullopt;
	auto minor = [&](NSString *key) -> std::optional<int64_t> {
		const auto v = num(d, key);
		if (!v || !std::isfinite(*v) || *v < 0 || *v > 1e12)
			return std::nullopt;
		return static_cast<int64_t>(std::llround(*v));
	};
	const auto sn = minor(@"so_far_net_minor"), sg = minor(@"so_far_gross_minor"), tn = minor(@"total_net_minor"),
		   tg = minor(@"total_gross_minor");
	if (!sn || !sg || !tn || !tg)
		return std::nullopt;
	Amounts a;
	a.currency = cut_utf8(str(d, @"currency"), 8);
	a.so_far_net = *sn;
	a.so_far_gross = *sg;
	a.total_net = *tn;
	a.total_gross = *tg;
	return a;
}

PrintFilament parse_print_filament(NSDictionary *d)
{
	PrintFilament f;
	f.idx = integer(d, @"idx").value_or(0);
	f.material = cut_utf8(str(d, @"material"), 32);
	f.color = str(d, @"color").substr(0, 9);
	f.ams_id = integer(d, @"ams_id");
	f.slot_id = integer(d, @"slot_id");
	f.spool_id = int64(d, @"spool_id");
	f.planned_g = grams(d, @"planned_g");
	f.printed_g = grams(d, @"printed_g");
	f.layers_left = integer(d, @"layers_left");
	f.last_layer = integer(d, @"last_layer");
	if (NSDictionary *fc = as_dict(d[@"forecast"])) {
		f.has_forecast = true;
		f.enough = flag(fc, @"enough");
		f.need_g = grams(fc, @"need_g");
		f.have_g = grams(fc, @"have_g");
		f.backup_g = grams(fc, @"backup_g");
		for (id v in as_array(fc[@"backup_ids"]))
			if ([v isKindOfClass:NSNumber.class] && f.backup_ids.size() < 16)
				f.backup_ids.push_back([(NSNumber *)v longLongValue]);
		f.empty_at_layer = integer(fc, @"empty_at_layer");
		f.empty_in_min = integer(fc, @"empty_in_min");
	}
	return f;
}

std::optional<PrintInfo> parse_print(NSDictionary *d)
{
	const auto job = d ? int64(d, @"job_id") : std::nullopt;
	if (!job || *job <= 0)
		return std::nullopt;
	PrintInfo p;
	p.job_id = *job;
	p.name = str(d, @"name");
	p.state = str(d, @"state").substr(0, 16);
	// MakerWorld ID: alphanumeric only, it ends up in a URL shown on stream
	p.design_id = str(d, @"design_id").substr(0, 24);
	for (char ch : p.design_id)
		if (!std::isalnum(static_cast<unsigned char>(ch))) {
			p.design_id.clear();
			break;
		}
	p.analyzed = flag(d, @"analyzed");
	p.booked = flag(d, @"booked");
	auto positive = [&](NSString *key) {
		const auto v = int64(d, key);
		return v && *v > 0 ? *v : int64_t(0);
	};
	p.started_ms = positive(@"started_at_ms");
	p.ended_ms = positive(@"ended_at_ms");
	p.prediction_s = positive(@"prediction_s");
	for (id v in as_array(d[@"filaments"]))
		if (NSDictionary *fd = as_dict(v); fd && p.filaments.size() < 64)
			p.filaments.push_back(parse_print_filament(fd));
	if (NSDictionary *c = as_dict(d[@"next_change"])) {
		p.next_layer = integer(c, @"layer");
		p.next_idx = integer(c, @"idx");
		p.next_in_min = integer(c, @"in_min");
	}
	if (NSDictionary *c = as_dict(d[@"cost"])) {
		p.material = parse_amounts(as_dict(c[@"material"]));
		p.energy = parse_amounts(as_dict(c[@"energy"]));
		p.machine = parse_amounts(as_dict(c[@"machine"]));
		p.material_incomplete = flag(c, @"material_incomplete");
	}
	p.files = strings(d, @"files");
	return p;
}

Printer parse_printer(NSDictionary *d)
{
	Printer p;
	p.serial = str(d, @"serial");
	p.name = str(d, @"name");
	p.model = str(d, @"model");
	p.connected = flag(d, @"connected");
	p.two_nozzles = flag(d, @"two_nozzles");
	p.state = str(d, @"state");
	p.percent = integer(d, @"percent");
	p.remaining_min = integer(d, @"remaining_min");
	p.layer = integer(d, @"layer");
	p.total_layers = integer(d, @"total_layers");
	// Printers sometimes report garbage temperatures while starting up
	auto temperature = [&](NSString *key) -> std::optional<double> {
		const auto t = num(d, key);
		return t && std::isfinite(*t) && *t > -40 && *t < 500 ? t : std::nullopt;
	};
	p.nozzle_temp_c = temperature(@"nozzle_temp_c");
	p.bed_temp_c = temperature(@"bed_temp_c");
	p.chamber_temp_c = temperature(@"chamber_temp_c");
	if (const auto lvl = integer(d, @"speed_level"); lvl && *lvl >= 1 && *lvl <= 4)
		p.speed_level = lvl;
	if (const std::string cam = str(d, @"camera"); cam == "jpeg" || cam == "h264")
		p.camera = cam;
	// Remaining time as shown in FilMaNH (with its learned correction) replaces the printer's value
	if (const auto r = integer(d, @"remaining_min_corrected"); r && *r >= 0) {
		p.remaining_min_corrected = r;
		if (p.remaining_min)
			p.remaining_min = r;
	}
	for (id v in as_array(d[@"alerts"]))
		if (NSDictionary *ad = as_dict(v); ad && p.alerts.size() < 16) {
			Alert a{str(ad, @"code").substr(0, 16), cut_utf8(str(ad, @"text"), 400)};
			if (!a.code.empty())
				p.alerts.push_back(std::move(a));
		}
	p.print = parse_print(as_dict(d[@"print"]));
	p.job = str(d, @"job");
	for (id v in as_array(d[@"units"]))
		if (NSDictionary *ud = as_dict(v))
			p.units.push_back(parse_unit(ud));
	// FilMaNH slot checks: a different spool is loaded or the slot is empty
	for (id v in as_array(d[@"checks"])) {
		NSDictionary *c = as_dict(v);
		const std::string kind = c ? str(c, @"kind") : std::string();
		if (kind != "swapped" && kind != "removed")
			continue;
		const auto ams = int64(c, @"ams_id"), slot = int64(c, @"slot_id");
		for (auto &u : p.units)
			for (auto &s : u.slots)
				if (ams && slot && u.ams_id == *ams && s.slot_id == *slot)
					s.mismatch = true;
	}
	return p;
}

Spool parse_spool(NSDictionary *d)
{
	Spool s;
	s.id = int64(d, @"id").value_or(0);
	s.number = int64(d, @"number").value_or(0);
	s.vendor = str(d, @"vendor");
	s.name = str(d, @"name");
	s.material = str(d, @"material");
	s.color_name = str(d, @"color_name");
	s.colors = strings(d, @"colors");
	s.remaining_g = num(d, @"remaining_g").value_or(0);
	s.initial_g = num(d, @"initial_g").value_or(0);
	s.nominal_g = num(d, @"net_weight_g").value_or(0);
	if (NSDictionary *price = as_dict(d[@"price"])) {
		s.price_net_minor = int64(price, @"net_minor");
		s.price_gross_minor = int64(price, @"gross_minor");
		s.currency = str(price, @"currency");
	}
	return s;
}

} // namespace

bool parse_state(const void *json, size_t length, Snapshot &out, std::string *error)
{
	@autoreleasepool {
		NSData *data = [NSData dataWithBytesNoCopy:const_cast<void *>(json) length:length freeWhenDone:NO];
		NSError *err = nil;
		NSDictionary *root = as_dict([NSJSONSerialization JSONObjectWithData:data options:0 error:&err]);
		if (!root) {
			if (error)
				*error = err ? std::string(err.localizedDescription.UTF8String) : "keine JSON-Struktur";
			return false;
		}
		Snapshot s;
		s.computer = str(root, @"computer");
		s.version = str(root, @"version");
		s.addresses = strings(root, @"addresses");
		s.port = integer(root, @"port").value_or(0);
		if (root[@"show_gross"])
			s.show_gross = flag(root, @"show_gross");
		if (const auto low = num(root, @"low_threshold_g"); low && std::isfinite(*low) && *low > 0 && *low < 1e5)
			s.low_threshold_g = *low;
		for (id v in as_array(root[@"printers"]))
			if (NSDictionary *pd = as_dict(v))
				s.printers.push_back(parse_printer(pd));
		for (id v in as_array(root[@"spools"]))
			if (NSDictionary *sd = as_dict(v)) {
				Spool sp = parse_spool(sd);
				s.spools.emplace(sp.id, std::move(sp));
			}
		out = std::move(s);
		return true;
	}
}

} // namespace filmanh
