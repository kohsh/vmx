#pragma once

/* ==== Standard Library Includes ========================================== */
#include <algorithm>
#include <functional>
#include <mutex>
#include <string>
#include <utility>

/* ==== Open Source Includes =============================================== */
#include <fmt/format.h>
#include <ftxui/component/component.hpp>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

inline unsigned int ftxuiPercent(float value)
{
    return std::max(0U, std::min(100U, static_cast<unsigned int>((value + 0.005f) * 100.0f)));
}

inline std::string ftxuiPercentStr(float value)
{
    return fmt::format("{:3}%", ftxuiPercent(value));
}

class OnChangeSlider : public ftxui::ComponentBase
{
public:
    OnChangeSlider(float *value, std::function<void(float)> onChange)
      : m_value(value),
        m_onChange(std::move(onChange)),
        m_slider(ftxui::Slider("", value, 0.0f, 1.0f, 0.01f))
    {
        Add(m_slider);
    }

    bool OnEvent(ftxui::Event event) override
    {
        const unsigned int before = ftxuiPercent(*m_value);
        const bool handled = ftxui::ComponentBase::OnEvent(event);
        if (handled && ftxuiPercent(*m_value) != before && m_onChange)
        {
            m_onChange(*m_value);
        }
        return handled;
    }

private:
    float *m_value;
    std::function<void(float)> m_onChange;
    ftxui::Component m_slider;
};
