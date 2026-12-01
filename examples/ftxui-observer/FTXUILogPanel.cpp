/* ==== Application Includes =============================================== */
#include "FTXUILogPanel.h"
#include "FTXUIHelpers.h"

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <ctime>
#include <utility>

/* ==== Open Source Includes =============================================== */
#include <fmt/format.h>

namespace
{

std::string currentTimestamp()
{
    const auto now = std::chrono::system_clock::now();
    const std::time_t nowTime = std::chrono::system_clock::to_time_t(now);
    std::tm tmBuf{};
#if defined(_WIN32)
    localtime_s(&tmBuf, &nowTime);
#else
    localtime_r(&nowTime, &tmBuf);
#endif
    return fmt::format("{:02}:{:02}:{:02}", tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
}

const char* levelLabel(vmx::LogLevel level)
{
    switch (level)
    {
        case vmx::LogLevel::Debug:   return "DBG";
        case vmx::LogLevel::Info:    return "INF";
        case vmx::LogLevel::Warning: return "WRN";
        case vmx::LogLevel::Error:   return "ERR";
    }
    return "???";
}

ftxui::Color levelColor(vmx::LogLevel level)
{
    switch (level)
    {
        case vmx::LogLevel::Debug:   return ftxui::Color::GrayDark;
        case vmx::LogLevel::Info:    return ftxui::Color::Cyan;
        case vmx::LogLevel::Warning: return ftxui::Color::Yellow;
        case vmx::LogLevel::Error:   return ftxui::Color::Red;
    }
    return ftxui::Color::Default;
}

} // namespace

FTXUILogPanel::FTXUILogPanel(std::function<void(void)> updateScreenFunc, size_t maxEntries)
  : m_updateScreenFunc(std::move(updateScreenFunc)),
    m_maxEntries(maxEntries)
{
}

void
FTXUILogPanel::append(vmx::LogLevel level, const std::string &component, const std::string &message)
{
    {
        LOCK_GUARD(m_mutex);
        m_entries.push_back(Entry{
            currentTimestamp(),
            level,
            component,
            message
        });
        while (m_entries.size() > m_maxEntries)
        {
            m_entries.pop_front();
        }
    }

    if (m_updateScreenFunc)
    {
        m_updateScreenFunc();
    }
}

ftxui::Element
FTXUILogPanel::render() const
{
    ftxui::Elements lines;
    {
        LOCK_GUARD(m_mutex);
        if (m_entries.empty())
        {
            lines.push_back(ftxui::text("No log messages yet.") | ftxui::dim);
        }
        else
        {
            lines.reserve(m_entries.size());
            for (const auto &entry : m_entries)
            {
                lines.push_back(ftxui::hbox({
                    ftxui::text(entry.timestamp + " ") | ftxui::dim,
                    ftxui::text(std::string("[") + levelLabel(entry.level) + "] ") | ftxui::bold | ftxui::color(levelColor(entry.level)),
                    ftxui::text("[" + entry.component + "] ") | ftxui::color(ftxui::Color::GrayLight),
                    ftxui::text(entry.message),
                }));
            }
        }
    }

    auto content = ftxui::vbox(std::move(lines)) | ftxui::focusPositionRelative(0.0f, 1.0f) | ftxui::yframe;
    return ftxui::window(
        ftxui::text(" Logs ") | ftxui::bold | ftxui::color(ftxui::Color::White),
        std::move(content)
    ) | ftxui::size(ftxui::HEIGHT, ftxui::EQUAL, 8);
}
