#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/Log.h>

/* ==== Standard Library Includes ========================================== */
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>

/* ==== Open Source Includes =============================================== */
#include <ftxui/dom/elements.hpp>

/* ==== Classes ============================================================ */
class FTXUILogPanel
{
public: /* Methods */
    explicit FTXUILogPanel(std::function<void(void)> updateScreenFunc, size_t maxEntries = 200);

    void append(vmx::LogLevel level, const std::string &component, const std::string &message);
    ftxui::Element render() const;

private: /* Types */
    struct Entry
    {
        std::string timestamp;
        vmx::LogLevel level;
        std::string component;
        std::string message;
    };

private: /* Members */
    mutable std::mutex m_mutex;
    std::function<void(void)> m_updateScreenFunc;
    size_t m_maxEntries = 200;
    std::deque<Entry> m_entries;
};
