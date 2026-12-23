// Ends blocking work of a background task early (downloads from FilMaNH), so that OBS never waits for a network
// timeout when it quits or a source goes away: the owner sets the flag, the task runs inside a CancelScope.
#pragma once

#include <atomic>
#include <memory>

namespace filmanh {

using CancelFlag = std::shared_ptr<std::atomic<bool>>;

inline CancelFlag make_cancel()
{
	return std::make_shared<std::atomic<bool>>(false);
}

namespace detail {
inline thread_local const std::atomic<bool> *cancel_current = nullptr;
}

// Blocking calls on this thread end soon once the flag is set
class CancelScope {
public:
	explicit CancelScope(CancelFlag flag) : flag_(std::move(flag)), before_(detail::cancel_current)
	{
		detail::cancel_current = flag_.get();
	}
	~CancelScope() { detail::cancel_current = before_; }
	CancelScope(const CancelScope &) = delete;
	CancelScope &operator=(const CancelScope &) = delete;

private:
	CancelFlag flag_;
	const std::atomic<bool> *before_;
};

inline bool cancelled()
{
	return detail::cancel_current && detail::cancel_current->load();
}

} // namespace filmanh
