#include "settings-window.h"

#include "auto-live.h"
#include "automation.h"
#include "clipboard-link.h"
#include "filmanh-client.h"
#include "job-files.h"
#include "pairing-task.h"
#include "scene-setup.h"
#include "settings-store.h"
#include "source-common.h"
#include "window-pages.h"
#include "youtube-client.h"

#include <obs-frontend-api.h>
#include <obs-module.h>

#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>

#include <functional>
#include <string>

using namespace filmanh_obs;

namespace {

constexpr int64_t kTestingValidMs = 7LL * 24 * 3600 * 1000;
constexpr int64_t kStaleMs = 60 * 1000;

std::string trim(const std::string &s)
{
	const char *ws = " \t\r\n";
	const auto a = s.find_first_not_of(ws);
	return a == std::string::npos ? std::string() : s.substr(a, s.find_last_not_of(ws) - a + 1);
}

// ---------- Properties -> JSON ----------

// "section.key" -> {section, key}; without a dot the page's section
std::pair<std::string, std::string> split_name(const std::string &name, const std::string &section)
{
	const auto dot = name.find('.');
	if (dot == std::string::npos)
		return {section, name};
	return {name.substr(0, dot), name.substr(dot + 1)};
}

struct Values {
	std::string section;
	std::map<std::string, obs_data_t *> cache;
	~Values()
	{
		for (auto &[k, d] : cache)
			obs_data_release(d);
	}
	obs_data_t *of(const std::string &sec)
	{
		auto it = cache.find(sec);
		if (it == cache.end())
			it = cache.emplace(sec, settings::effective(sec.c_str())).first;
		return it->second;
	}
};

void add_props(obs_data_array_t *out, obs_properties_t *props, Values &values);

obs_data_t *prop_json(obs_property_t *p, Values &values)
{
	obs_data_t *o = obs_data_create();
	const char *name = obs_property_name(p);
	const auto [sec, key] = split_name(name ? name : "", values.section);
	obs_data_t *v = values.of(sec);
	obs_data_set_string(o, "name", name ? name : "");
	obs_data_set_string(o, "section", sec.c_str());
	obs_data_set_string(o, "key", key.c_str());
	obs_data_set_string(o, "label", obs_property_description(p) ? obs_property_description(p) : "");
	if (const char *ld = obs_property_long_description(p))
		obs_data_set_string(o, "help", ld);
	obs_data_set_bool(o, "visible", obs_property_visible(p));
	obs_data_set_bool(o, "enabled", obs_property_enabled(p));
	switch (obs_property_get_type(p)) {
	case OBS_PROPERTY_BOOL:
		obs_data_set_string(o, "kind", "bool");
		obs_data_set_bool(o, "value", obs_data_get_bool(v, key.c_str()));
		break;
	case OBS_PROPERTY_INT:
		obs_data_set_string(o, "kind", "int");
		obs_data_set_int(o, "min", obs_property_int_min(p));
		obs_data_set_int(o, "max", obs_property_int_max(p));
		obs_data_set_int(o, "step", obs_property_int_step(p));
		obs_data_set_bool(o, "slider", obs_property_int_type(p) == OBS_NUMBER_SLIDER);
		if (const char *s = obs_property_int_suffix(p))
			obs_data_set_string(o, "suffix", s);
		obs_data_set_int(o, "value", obs_data_get_int(v, key.c_str()));
		break;
	case OBS_PROPERTY_FLOAT:
		obs_data_set_string(o, "kind", "float");
		obs_data_set_double(o, "min", obs_property_float_min(p));
		obs_data_set_double(o, "max", obs_property_float_max(p));
		obs_data_set_double(o, "step", obs_property_float_step(p));
		obs_data_set_bool(o, "slider", obs_property_float_type(p) == OBS_NUMBER_SLIDER);
		if (const char *s = obs_property_float_suffix(p))
			obs_data_set_string(o, "suffix", s);
		obs_data_set_double(o, "value", obs_data_get_double(v, key.c_str()));
		break;
	case OBS_PROPERTY_TEXT: {
		const obs_text_type t = obs_property_text_type(p);
		if (t == OBS_TEXT_INFO) {
			obs_data_set_string(o, "kind", "info");
			const obs_text_info_type it = obs_property_text_info_type(p);
			obs_data_set_int(o, "level", it == OBS_TEXT_INFO_ERROR ? 2 : it == OBS_TEXT_INFO_WARNING ? 1 : 0);
		} else {
			obs_data_set_string(o, "kind", "text");
			obs_data_set_string(o, "sub", t == OBS_TEXT_PASSWORD ? "password" : t == OBS_TEXT_MULTILINE ? "multiline" : "");
			obs_data_set_string(o, "value", obs_data_get_string(v, key.c_str()));
		}
		break;
	}
	case OBS_PROPERTY_PATH:
		obs_data_set_string(o, "kind", "path");
		obs_data_set_bool(o, "folder", obs_property_path_type(p) == OBS_PATH_DIRECTORY);
		if (const char *f = obs_property_path_filter(p))
			obs_data_set_string(o, "filter", f);
		obs_data_set_string(o, "value", obs_data_get_string(v, key.c_str()));
		break;
	case OBS_PROPERTY_LIST: {
		obs_data_set_string(o, "kind", "list");
		const obs_combo_format f = obs_property_list_format(p);
		obs_data_set_string(o, "format", f == OBS_COMBO_FORMAT_INT ? "int" : f == OBS_COMBO_FORMAT_FLOAT ? "float" : f == OBS_COMBO_FORMAT_BOOL ? "bool" : "string");
		obs_data_array_t *items = obs_data_array_create();
		const size_t n = obs_property_list_item_count(p);
		for (size_t i = 0; i < n; i++) {
			obs_data_t *it = obs_data_create();
			obs_data_set_string(it, "label", obs_property_list_item_name(p, i));
			if (f == OBS_COMBO_FORMAT_INT)
				obs_data_set_int(it, "value", obs_property_list_item_int(p, i));
			else if (f == OBS_COMBO_FORMAT_FLOAT)
				obs_data_set_double(it, "value", obs_property_list_item_float(p, i));
			else if (f == OBS_COMBO_FORMAT_BOOL)
				obs_data_set_bool(it, "value", obs_property_list_item_bool(p, i));
			else
				obs_data_set_string(it, "value", obs_property_list_item_string(p, i));
			obs_data_set_bool(it, "disabled", obs_property_list_item_disabled(p, i));
			obs_data_array_push_back(items, it);
			obs_data_release(it);
		}
		obs_data_set_array(o, "items", items);
		obs_data_array_release(items);
		if (f == OBS_COMBO_FORMAT_INT)
			obs_data_set_int(o, "value", obs_data_get_int(v, key.c_str()));
		else if (f == OBS_COMBO_FORMAT_FLOAT)
			obs_data_set_double(o, "value", obs_data_get_double(v, key.c_str()));
		else if (f == OBS_COMBO_FORMAT_BOOL)
			obs_data_set_bool(o, "value", obs_data_get_bool(v, key.c_str()));
		else
			obs_data_set_string(o, "value", obs_data_get_string(v, key.c_str()));
		break;
	}
	case OBS_PROPERTY_COLOR:
	case OBS_PROPERTY_COLOR_ALPHA:
		obs_data_set_string(o, "kind", "color");
		obs_data_set_int(o, "value", obs_data_get_int(v, key.c_str()));
		break;
	case OBS_PROPERTY_BUTTON:
		obs_data_set_string(o, "kind", "button");
		break;
	case OBS_PROPERTY_EDITABLE_LIST: {
		obs_data_set_string(o, "kind", "elist");
		if (const char *f = obs_property_editable_list_filter(p))
			obs_data_set_string(o, "filter", f);
		obs_data_array_t *arr = obs_data_get_array(v, key.c_str());
		if (!arr)
			arr = obs_data_array_create();
		obs_data_set_array(o, "value", arr);
		obs_data_array_release(arr);
		break;
	}
	case OBS_PROPERTY_GROUP: {
		obs_data_set_string(o, "kind", "group");
		const bool checkable = obs_property_group_type(p) == OBS_GROUP_CHECKABLE;
		obs_data_set_bool(o, "checkable", checkable);
		if (checkable)
			obs_data_set_bool(o, "value", obs_data_get_bool(v, key.c_str()));
		obs_data_array_t *children = obs_data_array_create();
		add_props(children, obs_property_group_content(p), values);
		obs_data_set_array(o, "children", children);
		obs_data_array_release(children);
		break;
	}
	default:
		obs_data_set_string(o, "kind", "other");
		break;
	}
	return o;
}

void add_props(obs_data_array_t *out, obs_properties_t *props, Values &values)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		obs_data_t *o = prop_json(p, values);
		obs_data_array_push_back(out, o);
		obs_data_release(o);
	}
}

obs_property_t *find_prop(obs_properties_t *props, const std::string &name)
{
	for (obs_property_t *p = obs_properties_first(props); p; obs_property_next(&p)) {
		const char *n = obs_property_name(p);
		if (n && name == n)
			return p;
		if (obs_property_get_type(p) == OBS_PROPERTY_GROUP)
			if (obs_property_t *found = find_prop(obs_property_group_content(p), name))
				return found;
	}
	return nullptr;
}

// First source of a kind (strong reference) or null
obs_source_t *first_source(const char *source_id)
{
	struct Find {
		const char *id;
		obs_source_t *found = nullptr;
	} find{source_id};
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			auto *f = static_cast<Find *>(param);
			const char *id = obs_source_get_unversioned_id(src);
			if (id && strcmp(id, f->id) == 0) {
				f->found = obs_source_get_ref(src);
				return false;
			}
			return true;
		},
		&find);
	return find.found;
}

// The settings of a page; source pages need a source of that kind (else null: "not in your scenes")
struct Page {
	obs_properties_t *props = nullptr;
	obs_source_t *source = nullptr;
	std::string section;
	~Page()
	{
		if (props)
			obs_properties_destroy(props);
		obs_source_release(source);
	}
};

void build_page(const std::string &id, Page &page)
{
	if (id == "common") {
		page.props = pages::common();
		page.section = settings::kGeneral;
	} else if (id == "stream") {
		page.props = pages::stream();
		page.section = settings::kLive;
	} else if (id == "youtube") {
		page.props = pages::youtube();
		page.section = settings::kYouTube;
	} else if (const settings::Kind *k = settings::kind_of_section(id)) {
		page.section = k->section;
		page.source = first_source(k->source_id);
		if (page.source && k->props)
			if (void *data = obs_obj_get_data(page.source))
				page.props = k->props(data);
	}
}

std::string page_json(const std::string &id)
{
	Page page;
	build_page(id, page);
	obs_data_t *out = obs_data_create();
	obs_data_set_string(out, "id", id.c_str());
	obs_data_set_bool(out, "missing", !page.props);
	if (page.props) {
		Values values;
		values.section = page.section;
		obs_data_array_t *arr = obs_data_array_create();
		add_props(arr, page.props, values);
		obs_data_set_array(out, "props", arr);
		obs_data_array_release(arr);
	}
	std::string json = obs_data_get_json(out);
	obs_data_release(out);
	return json;
}

// ---------- Overview ----------

const char *link_name(filmanh::Link l)
{
	switch (l) {
	case filmanh::Link::Unpaired: return "unpaired";
	case filmanh::Link::Connecting: return "connecting";
	case filmanh::Link::Online: return "online";
	case filmanh::Link::Unreachable: return "unreachable";
	case filmanh::Link::Revoked: return "revoked";
	case filmanh::Link::Foreign: return "foreign";
	}
	return "unpaired";
}

std::string printer_label(const filmanh::Printer &p)
{
	return p.name.empty() ? (p.model.empty() ? p.serial : p.model) : p.name;
}

std::string youtube_text(const youtube::Status &st, int &level)
{
	using youtube::State;
	level = 0;
	std::string out;
	switch (st.state) {
	case State::NotConfigured: out = T("Chat.State.NotConfigured"); break;
	case State::SigningIn: out = T("Chat.State.SigningIn"); break;
	case State::Idle: out = T("Chat.State.Idle"); break;
	case State::Searching: out = T("Chat.State.Searching"); break;
	case State::Connected: out = fill(T("Chat.State.Connected"), {{"title", st.detail}}); break;
	case State::ChatEnded: out = T("Chat.State.Ended"); break;
	case State::QuotaExhausted:
		out = T("Chat.State.Quota");
		level = 1;
		break;
	case State::Revoked:
		out = T("Chat.State.Revoked");
		level = 2;
		break;
	case State::Error:
		out = fill(T("Chat.State.Error"), {{"detail", st.detail}});
		level = 1;
		break;
	}
	if (!st.message.empty())
		out = st.message + " " + out;
	out += " " + fill(T("Chat.State.Quota.Line"),
			  {{"used", std::to_string(st.units_today)}, {"budget", std::to_string(st.budget)}});
	if (st.state == State::Connected && st.interval_s > 0)
		out += " " + fill(T("Chat.State.Interval"), {{"s", std::to_string(int(st.interval_s + 0.5))}});
	return out;
}

std::string overview_json()
{
	filmanh::Client &client = filmanh::Client::shared();
	client.poke();
	const filmanh::Status status = client.status();
	const auto snap = client.snapshot();
	const bool fresh = snap && (status.link == filmanh::Link::Online || now_ms() - snap->received_ms < kStaleMs);
	obs_data_t *o = obs_data_create();

	// Connection
	std::string text;
	int level = 0;
	switch (status.link) {
	case filmanh::Link::Unpaired: text = T("Status.Unpaired"); break;
	case filmanh::Link::Connecting: text = fill(T("Status.Connecting"), {{"computer", status.computer}}); break;
	case filmanh::Link::Online:
		text = fill(T("Status.Online"), {{"computer", status.computer},
						 {"version", snap ? snap->version : ""},
						 {"count", std::to_string(snap ? snap->printers.size() : 0)}});
		break;
	case filmanh::Link::Unreachable:
		if (const auto station = filmanh::filmanh_display_of(); station && *station != status.computer)
			text = fill(T("Status.Display"), {{"computer", status.computer}, {"station", *station}});
		else
			text = fill(T("Status.Unreachable"), {{"computer", status.computer}, {"detail", status.detail}});
		level = 1;
		break;
	case filmanh::Link::Revoked:
		text = T("Status.Revoked");
		level = 2;
		break;
	case filmanh::Link::Foreign:
		text = T("Status.Foreign");
		level = 2;
		break;
	}
	obs_data_set_string(o, "link", link_name(status.link));
	obs_data_set_string(o, "computer", status.computer.c_str());
	obs_data_set_string(o, "link_text", text.c_str());
	obs_data_set_int(o, "link_level", level);
	obs_data_set_bool(o, "paired", client.paired());
	const PairTaskState pairing = pairing_state();
	obs_data_set_string(o, "pair_stage", pairing.stage == PairStage::Running ? "running" : pairing.stage == PairStage::NeedsConfirm ? "confirm" : "idle");
	if (pairing.stage == PairStage::NeedsConfirm)
		obs_data_set_string(o, "pair_text", fill(T("Pair.Confirm"), {{"target", pairing.confirm_text}}).c_str());
	else if (!pairing.message.empty() && now_ms() - pairing.message_ms < 3 * 60 * 1000)
		obs_data_set_string(o, "pair_text", pairing.message.c_str());
	obs_data_set_int(o, "pair_level", pairing.type == OBS_TEXT_INFO_ERROR ? 2 : pairing.type == OBS_TEXT_INFO_WARNING ? 1 : 0);

	// Printers and the one shown
	const std::string common = settings::printer();
	obs_data_set_string(o, "printer", common.c_str());
	obs_data_array_t *printers = obs_data_array_create();
	if (fresh)
		for (const auto &p : snap->printers) {
			obs_data_t *it = obs_data_create();
			obs_data_set_string(it, "serial", p.serial.c_str());
			obs_data_set_string(it, "label", printer_label(p).c_str());
			obs_data_set_bool(it, "connected", p.connected);
			obs_data_set_bool(it, "printing", p.connected && p.printing());
			obs_data_set_string(it, "job", auto_live_job_name(p.job).c_str());
			if (p.remaining_min)
				obs_data_set_int(it, "remaining_min", *p.remaining_min);
			if (p.percent)
				obs_data_set_int(it, "progress", *p.percent);
			obs_data_array_push_back(printers, it);
			obs_data_release(it);
		}
	obs_data_set_array(o, "printers", printers);
	obs_data_array_release(printers);
	if (fresh)
		if (const filmanh::Printer *shown = snap->pick(common))
			obs_data_set_string(o, "shown", printer_label(*shown).c_str());

	// YouTube and the stream
	const youtube::Status yst = youtube::Client::shared().status();
	int yl = 0;
	obs_data_set_string(o, "yt_text", youtube_text(yst, yl).c_str());
	obs_data_set_int(o, "yt_level", yl);
	const bool signed_in = yst.state != youtube::State::NotConfigured && yst.state != youtube::State::Revoked &&
			       yst.state != youtube::State::SigningIn;
	obs_data_set_bool(o, "yt_signed_in", signed_in);
	obs_data_set_bool(o, "yt_signing_in", yst.state == youtube::State::SigningIn);
	obs_data_set_bool(o, "yt_can_write", yst.can_write);
	obs_data_set_int(o, "yt_units", yst.units_today);
	obs_data_set_int(o, "yt_budget", yst.budget);
	obs_data_t *y = settings::effective(settings::kYouTube);
	obs_data_set_string(o, "yt_client_id", obs_data_get_string(y, "yt_client_id"));
	obs_data_set_bool(o, "yt_write", obs_data_get_bool(y, "yt_write"));
	if (signed_in && yst.signed_in_ms > 0 && obs_data_get_bool(y, "yt_testing"))
		obs_data_set_int(o, "yt_expires_ms", yst.signed_in_ms + kTestingValidMs);
	obs_data_release(y);
	obs_data_set_bool(o, "streaming", obs_frontend_streaming_active());
	obs_data_set_bool(o, "recording", obs_frontend_recording_active());
	if (auto left = automation::countdown_ms())
		obs_data_set_int(o, "countdown_ms", *left);
	obs_data_t *l = settings::effective(settings::kLive);
	obs_data_set_bool(o, "auto_live", obs_data_get_bool(l, "auto_live"));
	obs_data_release(l);

	// Elements: in a scene? own printer?
	obs_data_array_t *elements = obs_data_array_create();
	for (const auto &e : scene_setup::elements()) {
		obs_data_t *it = obs_data_create();
		obs_data_set_string(it, "section", e.section.c_str());
		obs_data_set_string(it, "name", e.name.c_str());
		obs_data_set_int(it, "sources", e.sources);
		obs_data_set_bool(it, "in_scene", e.in_scene);
		obs_data_set_int(it, "own_printer", e.own_printer);
		obs_data_array_push_back(elements, it);
		obs_data_release(it);
	}
	obs_data_set_array(o, "elements", elements);
	obs_data_array_release(elements);

	obs_data_set_string(o, "version", FILMANH_OBS_VERSION);
	std::string json = obs_data_get_json(o);
	obs_data_release(o);
	return json;
}

// ---------- Changes from the page ----------

void set_value(obs_data_t *msg)
{
	const std::string section = obs_data_get_string(msg, "section");
	const std::string key = obs_data_get_string(msg, "key");
	const std::string kind = obs_data_get_string(msg, "kind");
	if (section.empty() || key.empty() || key == "yt_client_secret")
		return;
	if (!settings::is_section(section.c_str()))
		return;
	// Store the value with the type it arrived with (switches and checkable groups as true/false, number
	// lists as numbers, …) – the control's kind alone does not say it ("group", "list").
	obs_data_item_t *item = obs_data_item_byname(msg, "value");
	if (!item)
		return;
	obs_data_t *one = obs_data_create();
	switch (obs_data_item_gettype(item)) {
	case OBS_DATA_BOOLEAN:
		obs_data_set_bool(one, key.c_str(), obs_data_item_get_bool(item));
		break;
	case OBS_DATA_NUMBER:
		if (kind == "float" || obs_data_item_numtype(item) == OBS_DATA_NUM_DOUBLE)
			obs_data_set_double(one, key.c_str(), obs_data_item_get_double(item));
		else
			obs_data_set_int(one, key.c_str(), obs_data_item_get_int(item));
		break;
	case OBS_DATA_ARRAY: {
		obs_data_array_t *arr = obs_data_item_get_array(item);
		obs_data_set_array(one, key.c_str(), arr);
		obs_data_array_release(arr);
		break;
	}
	case OBS_DATA_STRING:
		obs_data_set_string(one, key.c_str(), obs_data_item_get_string(item));
		break;
	default:
		break;
	}
	obs_data_item_release(&item);
	if (obs_data_has_user_value(one, key.c_str()))
		settings::change(section.c_str(), one);
	obs_data_release(one);
}

void click(obs_data_t *msg)
{
	Page page;
	build_page(obs_data_get_string(msg, "page"), page);
	if (!page.props)
		return;
	if (obs_property_t *p = find_prop(page.props, obs_data_get_string(msg, "name")))
		obs_property_button_clicked(p, page.source);
}

std::string ok(const std::string &text = {}, int level = 0)
{
	obs_data_t *o = obs_data_create();
	obs_data_set_string(o, "text", text.c_str());
	obs_data_set_int(o, "level", level);
	std::string json = obs_data_get_json(o);
	obs_data_release(o);
	return json;
}

// Native file dialog; paths as a JSON array
std::string pick_files(bool many, bool folders, const std::string &filter)
{
	NSOpenPanel *panel = [NSOpenPanel openPanel];
	panel.allowsMultipleSelection = many;
	panel.canChooseDirectories = folders;
	panel.canChooseFiles = YES;
	(void)filter;
	obs_data_t *o = obs_data_create();
	obs_data_array_t *arr = obs_data_array_create();
	if ([panel runModal] == NSModalResponseOK)
		for (NSURL *url in panel.URLs) {
			obs_data_t *it = obs_data_create();
			obs_data_set_string(it, "path", url.path.UTF8String);
			obs_data_array_push_back(arr, it);
			obs_data_release(it);
		}
	obs_data_set_array(o, "paths", arr);
	obs_data_array_release(arr);
	std::string json = obs_data_get_json(o);
	obs_data_release(o);
	return json;
}

// One message from the page; returns the reply (JSON)
std::string handle(obs_data_t *msg)
{
	const std::string t = obs_data_get_string(msg, "t");
	if (t == "strings") {
		obs_data_t *out = obs_data_create();
		obs_data_array_t *keys = obs_data_get_array(msg, "keys");
		for (size_t i = 0; keys && i < obs_data_array_count(keys); i++) {
			obs_data_t *k = obs_data_array_item(keys, i);
			const char *key = obs_data_get_string(k, "k");
			obs_data_set_string(out, key, T(key));
			obs_data_release(k);
		}
		obs_data_array_release(keys);
		std::string json = obs_data_get_json(out);
		obs_data_release(out);
		return json;
	}
	if (t == "overview")
		return overview_json();
	if (t == "page")
		return page_json(obs_data_get_string(msg, "page"));
	if (t == "set") {
		set_value(msg);
		return ok();
	}
	if (t == "button") {
		click(msg);
		return ok();
	}
	if (t == "pair") {
		// A link in the message is only taken in test mode, so nothing else can inject one
		const std::string direct = test_mode() ? trim(obs_data_get_string(msg, "link")) : std::string();
		start_pairing(direct.empty() ? pair_link_from_clipboard() : std::string(), direct);
		return ok();
	}
	if (t == "pair_confirm") {
		confirm_pairing();
		return ok();
	}
	if (t == "pair_cancel") {
		cancel_confirmation();
		return ok();
	}
	if (t == "unpair") {
		filmanh::Client::shared().unpair();
		set_pairing_message(T("Unpair.Done"), OBS_TEXT_INFO_NORMAL);
		return ok();
	}
	if (t == "yt_login") {
		const std::string id = trim(obs_data_get_string(msg, "client_id"));
		const std::string secret = trim(obs_data_get_string(msg, "secret"));
		obs_data_t *one = obs_data_create();
		obs_data_set_string(one, "yt_client_id", id.c_str());
		obs_data_set_bool(one, "yt_write", obs_data_get_bool(msg, "write"));
		settings::change(settings::kYouTube, one);
		obs_data_release(one);
		// The write permission must be known to the client before it opens the browser
		obs_data_t *y = settings::effective(settings::kYouTube);
		youtube::Config yt;
		yt.budget_units = int(obs_data_get_int(y, "yt_budget"));
		yt.expected_hours = double(obs_data_get_int(y, "yt_hours"));
		yt.video_id = trim(obs_data_get_string(y, "yt_video_id"));
		yt.write_access = obs_data_get_bool(y, "yt_write");
		obs_data_release(y);
		youtube::Client::shared().configure(yt);
		youtube::Client::shared().sign_in(id, secret);
		return ok();
	}
	if (t == "yt_logout") {
		youtube::Client::shared().sign_out();
		return ok();
	}
	if (t == "add") {
		const std::string section = obs_data_get_string(msg, "section");
		return ok(scene_setup::add_to_current_scene(section));
	}
	if (t == "setup_scenes")
		return ok(scene_setup::setup_scenes());
	if (t == "own_printers_reset") {
		scene_setup::clear_own_printers();
		return ok();
	}
	if (t == "migrate" && test_mode()) { // host test: no OBS frontend, so no "finished loading"
		settings::migrate();
		return ok();
	}
	if (t == "take_over" && test_mode()) { // host test: as after switching the scene collection
		settings::take_over_new_types();
		return ok();
	}
	if (t == "pick")
		return pick_files(obs_data_get_bool(msg, "many"), obs_data_get_bool(msg, "folders"),
				  obs_data_get_string(msg, "filter"));
	if (t == "open_url") {
		NSURL *url = [NSURL URLWithString:@(obs_data_get_string(msg, "url"))];
		if (url && ([url.scheme isEqualToString:@"https"] || [url.scheme isEqualToString:@"http"]))
			[[NSWorkspace sharedWorkspace] openURL:url];
		return ok();
	}
	return ok();
}

} // namespace

@interface FMSettingsWindow : NSObject <WKScriptMessageHandler, WKNavigationDelegate, NSWindowDelegate>
@property(strong) NSWindow *window;
@property(strong) WKWebView *web;
@property(copy) NSString *pageDir; // the only place the window shows pages from
@property(copy) NSString *pendingPage;
@property BOOL loaded;
@end

@implementation FMSettingsWindow

- (void)build
{
	WKWebViewConfiguration *config = [[WKWebViewConfiguration alloc] init];
	[config.userContentController addScriptMessageHandler:self name:@"filmanh"];
	self.window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 900, 660)
						  styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
							    NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
						    backing:NSBackingStoreBuffered
						      defer:NO];
	self.window.title = @"FilMaNH";
	self.window.minSize = NSMakeSize(720, 480);
	self.window.releasedWhenClosed = NO;
	self.window.delegate = self;
	self.window.frameAutosaveName = @"FilMaNHSettings";
	self.web = [[WKWebView alloc] initWithFrame:self.window.contentView.bounds configuration:config];
	self.web.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
	[self.web setValue:@NO forKey:@"drawsBackground"];
	[self.window.contentView addSubview:self.web];
	char *index = obs_module_file("einstellungen/index.html");
	if (index) {
		NSURL *url = [NSURL fileURLWithPath:@(index)];
		self.pageDir = url.URLByDeletingLastPathComponent.URLByResolvingSymlinksInPath.path;
		self.web.navigationDelegate = self;
		[self.web loadFileURL:url allowingReadAccessToURL:url.URLByDeletingLastPathComponent];
		bfree(index);
	} else {
		blog(LOG_WARNING, "[filmanh] Einstellungsfenster: Seite fehlt im Plugin");
	}
	if (![self.window setFrameUsingName:@"FilMaNHSettings"])
		[self.window center];
}

// Only the plugin's own page: a dropped file or link never replaces it (it could send messages to the plugin)
- (BOOL)ownURL:(NSURL *)url
{
	if (!url.isFileURL || !self.pageDir.length)
		return NO;
	NSString *path = url.URLByResolvingSymlinksInPath.path;
	return [path hasPrefix:[self.pageDir stringByAppendingString:@"/"]];
}

- (void)webView:(WKWebView *)webView
	decidePolicyForNavigationAction:(WKNavigationAction *)action
			decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler
{
	decisionHandler([self ownURL:action.request.URL] ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)showPage:(NSString *)page
{
	if (!self.window)
		[self build];
	if (page.length) {
		if (self.loaded)
			[self.web evaluateJavaScript:[NSString stringWithFormat:@"app.show(%@)", [self quote:page]]
				   completionHandler:nil];
		else
			self.pendingPage = page;
	}
	[self.window makeKeyAndOrderFront:nil];
	[NSApp activateIgnoringOtherApps:YES];
}

- (NSString *)quote:(NSString *)s
{
	NSData *d = [NSJSONSerialization dataWithJSONObject:@[s] options:0 error:nil];
	NSString *arr = [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding];
	return [arr substringWithRange:NSMakeRange(1, arr.length - 2)];
}

- (void)userContentController:(WKUserContentController *)controller didReceiveScriptMessage:(WKScriptMessage *)message
{
	if (![message.body isKindOfClass:[NSDictionary class]] || !message.frameInfo.isMainFrame ||
	    ![self ownURL:self.web.URL])
		return;
	NSDictionary *body = message.body;
	if (![NSJSONSerialization isValidJSONObject:body])
		return;
	NSData *data = [NSJSONSerialization dataWithJSONObject:body options:0 error:nil];
	if (!data)
		return;
	std::string json((const char *)data.bytes, data.length);
	obs_data_t *msg = obs_data_create_from_json(json.c_str());
	if (!msg)
		return;
	const long long rid = obs_data_get_int(msg, "id");
	if (std::string(obs_data_get_string(msg, "t")) == "ready") {
		self.loaded = YES;
		if (self.pendingPage.length)
			[self.web evaluateJavaScript:[NSString stringWithFormat:@"app.show(%@)", [self quote:self.pendingPage]]
				   completionHandler:nil];
		self.pendingPage = nil;
		obs_data_release(msg);
		return;
	}
	const std::string reply = handle(msg);
	obs_data_release(msg);
	NSString *js = [NSString stringWithFormat:@"app.reply(%lld, %@)", rid, @(reply.c_str())];
	[self.web evaluateJavaScript:js completionHandler:nil];
}

- (void)shutdown
{
	[self.web.configuration.userContentController removeScriptMessageHandlerForName:@"filmanh"];
	[self.window close];
	self.web = nil;
	self.window = nil;
}

@end

// Host test only: one message as the page would send it, the reply as JSON (free with bfree)
extern "C" __attribute__((visibility("default"))) char *filmanh_obs_window_message(const char *json)
{
	obs_data_t *msg = obs_data_create_from_json(json);
	if (!msg)
		return nullptr;
	const std::string reply = handle(msg);
	obs_data_release(msg);
	return bstrdup(reply.c_str());
}

namespace filmanh_obs::settings_window {

namespace {
FMSettingsWindow *instance = nil;

void menu_clicked(void *)
{
	open("overview");
}
} // namespace

void install()
{
	obs_frontend_add_tools_menu_item(T("Window.Menu"), menu_clicked, nullptr);
}

void open(const char *page)
{
	if (!instance)
		instance = [[FMSettingsWindow alloc] init];
	[instance showPage:page ? @(page) : nil];
}

void close()
{
	[instance shutdown];
	instance = nil;
}

} // namespace filmanh_obs::settings_window
