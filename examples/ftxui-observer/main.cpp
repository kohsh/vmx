/* ==== Application Includes =============================================== */
#include "FTXUIVolumeMixerObserver.h"

/* ==== VMX Includes ======================================================= */
#include <vmx/VolumeMixer.h>
#include <vmx/mock/MockVolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <chrono>
#include <memory>
using namespace std::chrono_literals;

/* ==== Open Source Includes =============================================== */
#include <CLI/CLI.hpp>
#include <fmt/core.h>
#include <ftxui/component/screen_interactive.hpp>

/* ==== Functions ========================================================== */
int
throwableMain
(
    int     argc,
    char   *argv[]
)
{
    CLI::App app{"VolumeMixer v1.0"};
    unsigned int peakSamplingPeriodMillis = 125;

    bool bMock = false;

    app.add_option("-p,--peakSamplingPeriod", peakSamplingPeriodMillis, "Peak meter period in milliseconds, rounded to the nearest of 25, 50, 100, 200 and 400; 0 turns the meters off");
    app.add_flag("-m,--mock", bMock, "Show vmx::mock::MockVolumeMixer instead of the system mixer (no audio hardware or permissions needed)");

    CLI11_PARSE(app, argc, argv);

    auto screen = ftxui::ScreenInteractive::Fullscreen();
    auto obs = std::make_shared<FTXUIVolumeMixerObserver>(screen);

    struct ScopedLogHandler
    {
        ~ScopedLogHandler() { vmx::setLogHandler(nullptr); }
    } logGuard;

    std::weak_ptr<FTXUIVolumeMixerObserver> weakObs = obs;
    vmx::setLogHandler([weakObs](vmx::LogLevel level, const std::string &component, const std::string &message)
    {
        if (auto s = weakObs.lock())
        {
            s->appendLog(level, component, message);
        }
    });
    vmx::logMessage(vmx::LogLevel::Info, "ftxui-observer", "Starting VolumeMixer observer");

    std::unique_ptr<vmx::VolumeMixer> mixer = bMock
        ? std::make_unique<vmx::mock::MockVolumeMixer>()
        : vmx::createVolumeMixer();
    mixer->addObserver(obs, true, vmx::nearestPeakRate(std::chrono::milliseconds(peakSamplingPeriodMillis)));
    screen.Loop(obs->getRenderer());

    return EXIT_SUCCESS;
}

/**
 * @brief      Process entry point
 *
 * @param[in]  argc  The count of CLI arguments
 * @param      argv  The CLI arguments array
 *
 * @return     EXIT_SUCCESS on successful process termination
 *             EXIT_FAILURE if process terminates with error
 */
int
main
(
    int     argc,
    char   *argv[]
)
{
    try
    {
        return throwableMain(argc, argv);
    }
    catch(const std::exception &e)
    {
        fmt::print("{}\n", e.what());
    }
    catch(...)
    {
        fmt::print("Unknown exception type caught. {}:{}\n", __FILE__, __LINE__);
    }

    return EXIT_FAILURE;
}
