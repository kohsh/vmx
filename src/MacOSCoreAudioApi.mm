/**
 * @file MacOSCoreAudioApi.mm
 * @brief The table of the system's CoreAudio functions.
 * @ingroup internal_macos
 */

/* ==== Application Includes =============================================== */
#include "MacOSCoreAudioApi.h"

/* ==== Operating System Includes ========================================== */
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>

namespace vmx
{

namespace
{

OSStatus createProcessTap(CFTypeRef description, AudioObjectID *pTapId)
{
    if (@available(macOS 14.2, *))
    {
        return AudioHardwareCreateProcessTap((__bridge CATapDescription *)description, pTapId);
    }
    return kAudioHardwareUnsupportedOperationError;
}

OSStatus destroyProcessTap(AudioObjectID tapId)
{
    if (@available(macOS 14.2, *))
    {
        return AudioHardwareDestroyProcessTap(tapId);
    }
    return kAudioHardwareUnsupportedOperationError;
}

} // namespace

const MacOSCoreAudioApi &
MacOSCoreAudioApi::system()
{
    static const MacOSCoreAudioApi api = []()
    {
        MacOSCoreAudioApi table;
#define VMX_COREAUDIO_ASSIGN(function) table.function = &::function;
        VMX_COREAUDIO_FUNCTIONS(VMX_COREAUDIO_ASSIGN)
#undef VMX_COREAUDIO_ASSIGN
        table.AudioHardwareCreateProcessTap = &createProcessTap;
        table.AudioHardwareDestroyProcessTap = &destroyProcessTap;
        return table;
    }();
    return api;
}

} // namespace vmx
