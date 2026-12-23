// Local relay for the printer camera: OBS's media source reads plain HTTP from 127.0.0.1, the relay fetches the
// picture from FilMaNH over the paired, pinned HTTPS connection (token and certificate check stay in the plugin).
#pragma once

#include <cstdint>
#include <string>

namespace filmanh_obs::camera_relay {

// Address for the picture of this printer (starts the relay on first use; random port and path per OBS run)
std::string url(const std::string &serial);
// What FilMaNH actually delivered for this printer ("h264" / "jpeg", "" = nothing yet). FilMaNH's state names the
// usual kind, but some printers deliver the other one (the U1 sends video or pictures depending on its firmware).
std::string delivered_type(const std::string &serial);
// Milliseconds since picture data last arrived for this printer (-1 = none yet in this OBS run)
int64_t since_data_ms(const std::string &serial);
// Module unload: ends all pictures and the relay
void stop();

} // namespace filmanh_obs::camera_relay
