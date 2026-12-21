#include "source-props.h"

#include "filmanh-client.h"
#include "settings-store.h"
#include "settings-window.h"
#include "source-common.h"

#include <string>

namespace filmanh_obs {

namespace {

bool open_clicked(obs_properties_t *, obs_property_t *p, void *)
{
	// The page travels in the button's own name ("open:<page>")
	const char *name = obs_property_name(p);
	settings_window::open(name && strncmp(name, "open:", 5) == 0 ? name + 5 : nullptr);
	return false;
}

std::string printer_label(const filmanh::Snapshot *snap, const std::string &serial)
{
	if (serial.empty())
		return T("Printer.Auto");
	if (snap)
		for (const auto &pr : snap->printers)
			if (pr.serial == serial)
				return pr.name.empty() ? pr.model : pr.name;
	return serial;
}

} // namespace

obs_properties_t *source_properties(obs_source_t *source, const char *page)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p = obs_properties_add_text(props, "filmanh_hint", T("Source.Hint"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	const std::string button = std::string("open:") + (page ? page : "");
	obs_properties_add_button2(props, button.c_str(), T("Source.Open"), open_clicked, nullptr);

	const auto snap = filmanh::Client::shared().snapshot();
	obs_data_t *own = source ? obs_source_get_settings(source) : nullptr;
	const std::string current = settings::has_own_printer(own) ? obs_data_get_string(own, "printer") : "@";
	obs_data_release(own);

	p = obs_properties_add_list(props, "printer", T("Printer"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(
		p, fill(T("Printer.Common"), {{"printer", printer_label(snap.get(), settings::printer())}}).c_str(), "@");
	obs_property_list_add_string(p, T("Printer.Auto"), "");
	bool found = current == "@" || current.empty();
	if (snap)
		for (const auto &pr : snap->printers) {
			std::string label = pr.name.empty() ? pr.serial : pr.name;
			if (!pr.model.empty() && pr.model != label)
				label += " (" + pr.model + ")";
			obs_property_list_add_string(p, label.c_str(), pr.serial.c_str());
			found = found || pr.serial == current;
		}
	if (!found)
		obs_property_list_add_string(p, fill(T("Printer.Missing"), {{"serial", current}}).c_str(), current.c_str());
	p = obs_properties_add_text(props, "printer_hint", T("Source.PrinterHint"), OBS_TEXT_INFO);
	obs_property_text_set_info_word_wrap(p, true);
	return props;
}

} // namespace filmanh_obs
