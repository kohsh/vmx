#pragma once

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <string>

namespace vmx
{

/**
 * @brief Severity levels emitted by vmx diagnostic logging.
 */
enum class LogLevel
{
    Debug,
    Info,
    Warning,
    Error,
};

/**
 * @brief Callback signature for receiving library diagnostic logs.
 *
 * @param level     Severity of the log event.
 * @param component Internal component name (e.g. "MacOSProcessTap", "WindowsAudioDevice").
 * @param message   Human-readable diagnostic message.
 */
using LogHandler = std::function<void(LogLevel level, const std::string &component, const std::string &message)>;

/**
 * @brief Installs or clears the process-wide diagnostic log handler.
 *
 * Thread-safe. Pass an empty/null handler (`nullptr`) to disable logging.
 * Exceptions thrown by @p handler are caught and ignored by the library.
 *
 * @param handler Callback invoked for diagnostic messages, or nullptr to disable.
 */
void setLogHandler(LogHandler handler);

/**
 * @brief Emits a diagnostic log message to the currently registered handler.
 *
 * Thread-safe and lock-free when no handler is installed.
 *
 * @param level     Severity level.
 * @param component Originating component name.
 * @param message   Diagnostic message text.
 */
void logMessage(LogLevel level, const std::string &component, const std::string &message);

} // namespace vmx
