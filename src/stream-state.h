// Single place that answers "is a stream running?", with test overrides for running without the OBS UI:
// FILMANH_TEST_STREAMING pretends a stream is always running; FILMANH_TEST_GOLIVE only simulates start and stop.
#pragma once

namespace filmanh_obs {

bool test_streaming_env();
bool test_golive();
// FILMANH_TEST_GOLIVE only: simulated stream on/off
void set_simulated_streaming(bool on);
bool streaming_active();

} // namespace filmanh_obs
