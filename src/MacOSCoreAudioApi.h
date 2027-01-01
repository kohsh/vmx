/**
 * @file MacOSCoreAudioApi.h
 * @brief The CoreAudio functions the macOS backend calls, as a table a test can replace.
 * @ingroup internal_macos
 */

#pragma once

/* ==== Operating System Includes ========================================== */
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

/**
 * @brief Every CoreAudio function the backend calls, except the two for process taps.
 * @ingroup internal_macos
 *
 * The process tap functions are declared for Objective-C only and need macOS 14.2, so
 * vmx::MacOSCoreAudioApi lists them by hand.
 */
#define VMX_COREAUDIO_FUNCTIONS(X) \
    X(AudioDeviceCreateIOProcID) \
    X(AudioDeviceDestroyIOProcID) \
    X(AudioDeviceStart) \
    X(AudioDeviceStop) \
    X(AudioHardwareCreateAggregateDevice) \
    X(AudioHardwareDestroyAggregateDevice) \
    X(AudioObjectAddPropertyListenerBlock) \
    X(AudioObjectGetPropertyData) \
    X(AudioObjectGetPropertyDataSize) \
    X(AudioObjectHasProperty) \
    X(AudioObjectIsPropertySettable) \
    X(AudioObjectRemovePropertyListenerBlock) \
    X(AudioObjectSetPropertyData)

namespace vmx
{

/**
 * @brief Pointers to the CoreAudio functions, by their own names.
 * @ingroup internal_macos
 *
 * The backend's classes take the table by reference and keep the reference, so a table must
 * outlive every object made with it. system() lives as long as the process. A test passes its
 * own table to run the backend without audio hardware or permissions; it must fill in every
 * function, since the backend checks none for null.
 */
struct MacOSCoreAudioApi
{
#define VMX_COREAUDIO_DECLARE(function) decltype(&::function) function = nullptr;
    VMX_COREAUDIO_FUNCTIONS(VMX_COREAUDIO_DECLARE)
#undef VMX_COREAUDIO_DECLARE

    /**
     * @brief `AudioHardwareCreateProcessTap()`. @p description is a `CATapDescription`, not retained.
     *
     * The system's returns `kAudioHardwareUnsupportedOperationError` before macOS 14.2.
     */
    OSStatus (*AudioHardwareCreateProcessTap)(CFTypeRef description, AudioObjectID *pTapId) = nullptr;

    /** @brief `AudioHardwareDestroyProcessTap()`, with the same answer before macOS 14.2. */
    OSStatus (*AudioHardwareDestroyProcessTap)(AudioObjectID tapId) = nullptr;

    /** @brief Returns the table of the system's own functions. */
    static const MacOSCoreAudioApi &system();
};

} // namespace vmx
