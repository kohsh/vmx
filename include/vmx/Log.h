#pragma once

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <string>

namespace vmx
{

enum class LogLevel
{
    Debug,
    Info,
    Warning,
    Error,
};

using LogHandler = std::function<void(LogLevel level, const std::string &component, const std::string &message)>;

void setLogHandler(LogHandler handler);
void logMessage(LogLevel level, const std::string &component, const std::string &message);

} // namespace vmx
