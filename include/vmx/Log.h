/**
 * @file Log.h
 * @brief Process-wide diagnostic logging interface for vmx.
 * @ingroup public_api
 */

#pragma once

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <string>

namespace vmx
{

/**
 * @brief Severity levels emitted by vmx diagnostic logging.
 * @ingroup public_api
 */
enum class LogLevel
{
    Debug,   ///< Verbose diagnostic details useful during development or debugging.
    Info,    ///< Informational lifecycle events and non-fatal fallback conditions.
    Warning, ///< Recoverable anomalies or degraded functionality (e.g. missing permissions).
    Error,   ///< Failures such as OS API errors or uncaught exceptions in callbacks.
};

/**
 * @brief Callback signature for receiving library diagnostic logs.
 * @ingroup public_api
 *
 * @param level     Severity of the log event.
 * @param component Internal component name (e.g. "MacOSProcessTap", "WindowsAudioDevice").
 * @param message   Human-readable diagnostic message.
 */
using LogHandler = std::function<void(LogLevel level, const std::string &component, const std::string &message)>;

/**
 * @brief Installs or clears the process-wide diagnostic log handler.
 * @ingroup public_api
 *
 * Thread-safe. Pass an empty/null handler (`nullptr`) to disable logging.
 * Exceptions thrown by @p handler are caught and ignored by the library.
 *
 * @param handler Callback invoked for diagnostic messages, or nullptr to disable.
 */
void setLogHandler(LogHandler handler);

/**
 * @brief Emits a diagnostic log message to the currently registered handler.
 * @ingroup public_api
 *
 * Thread-safe and lock-free when no handler is installed.
 *
 * @param level     Severity level.
 * @param component Originating component name.
 * @param message   Diagnostic message text.
 */
void logMessage(LogLevel level, const std::string &component, const std::string &message);

} // namespace vmx
