/**
 * @file LinuxPulseApi.cpp
 * @brief Opens libpulse with dlopen().
 * @ingroup internal_linux
 */

/* ==== Application Includes =============================================== */
#include "LinuxPulseApi.h"

/* ==== Standard Library Includes ========================================== */
#include <stdexcept>
#include <string>

/* ==== System Includes ==================================================== */
#include <dlfcn.h>

namespace vmx::pulse
{

namespace
{

constexpr const char *kLibrary = "libpulse.so.0";

LinuxPulseApi
openLibrary()
{
    // Never closed: libpulse may still have thread-local data and callbacks around.
    void *pLibrary = dlopen(kLibrary, RTLD_NOW | RTLD_LOCAL);
    if (pLibrary == nullptr)
    {
        const char *pReason = dlerror();
        throw std::runtime_error(
            "Can't open libpulse, which is needed to control sound. Install the package libpulse0 (Debian, Ubuntu), "
            "pulseaudio-libs (Fedora) or libpulse (Arch). Reason: " + std::string(pReason != nullptr ? pReason : "unknown"));
    }

    LinuxPulseApi api;
#define VMX_PULSE_LOAD(function) \
    api.function = reinterpret_cast<decltype(api.function)>(dlsym(pLibrary, #function)); \
    if (api.function == nullptr) \
    { \
        throw std::runtime_error("The installed libpulse is too old: it has no " #function "()"); \
    }
    VMX_PULSE_FUNCTIONS(VMX_PULSE_LOAD)
#undef VMX_PULSE_LOAD
    return api;
}

} // namespace

const LinuxPulseApi &
LinuxPulseApi::load()
{
    static const LinuxPulseApi api = openLibrary();
    return api;
}

} // namespace vmx::pulse
