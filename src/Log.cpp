/* ==== Application Includes =============================================== */
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <mutex>
#include <utility>

namespace vmx
{

namespace
{

struct LogState
{
    std::mutex mutex;
    std::atomic<bool> hasHandler{false};
    LogHandler handler;
};

LogState& logState()
{
    static LogState state;
    return state;
}

} // namespace

void
setLogHandler(LogHandler handler)
{
    auto &state = logState();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.handler = std::move(handler);
    state.hasHandler.store(static_cast<bool>(state.handler), std::memory_order_release);
}

void
logMessage(LogLevel level, const std::string &component, const std::string &message)
{
    auto &state = logState();
    if (!state.hasHandler.load(std::memory_order_acquire))
    {
        return;
    }

    LogHandler handlerCopy;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        handlerCopy = state.handler;
    }

    if (handlerCopy)
    {
        try
        {
            handlerCopy(level, component, message);
        }
        catch (...)
        {
        }
    }
}

} // namespace vmx
