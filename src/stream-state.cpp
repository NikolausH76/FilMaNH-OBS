#include "stream-state.h"

#include <obs-frontend-api.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>

namespace filmanh_obs {
namespace {
std::atomic<bool> simulated{false};

// FILMANH_TEST_GOLIVE=manual=<s>: simulated manual start after s seconds; stop=<s>: simulated manual stop
// (once each, combinable, e.g. "manual=3,stop=20")
void manual_start_check()
{
	static const char *v = getenv("FILMANH_TEST_GOLIVE");
	static const char *m = v ? strstr(v, "manual=") : nullptr;
	static const char *e = v ? strstr(v, "stop=") : nullptr;
	static const double start_after = m ? atof(m + 7) : -1;
	static const double stop_after = e ? atof(e + 5) : -1;
	static const auto t0 = std::chrono::steady_clock::now();
	static std::atomic<bool> started{false}, stopped{false};
	const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	if (start_after >= 0 && s >= start_after && !started.exchange(true))
		simulated = true;
	if (stop_after >= 0 && s >= stop_after && !stopped.exchange(true))
		simulated = false;
}
} // namespace

bool test_streaming_env()
{
	static const bool on = getenv("FILMANH_TEST_STREAMING") != nullptr;
	return on;
}

bool test_golive()
{
	static const bool on = getenv("FILMANH_TEST_GOLIVE") != nullptr;
	return on;
}

void set_simulated_streaming(bool on)
{
	if (test_golive())
		simulated = on;
}

bool streaming_active()
{
	if (test_streaming_env())
		return true;
	if (test_golive()) {
		manual_start_check();
		return simulated.load();
	}
	return obs_frontend_streaming_active();
}

} // namespace filmanh_obs
