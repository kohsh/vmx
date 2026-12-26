/**
 * @file LinuxPulseApi.h
 * @brief The system's libpulse, opened at run time.
 * @ingroup internal_linux
 */

#pragma once

/* ==== Library Includes =================================================== */
#include <pulse/pulseaudio.h>

/**
 * @brief Every libpulse function the backend calls.
 * @ingroup internal_linux
 *
 * All exist since PulseAudio 14 or earlier.
 */
#define VMX_PULSE_FUNCTIONS(X) \
    X(pa_context_connect) \
    X(pa_context_disconnect) \
    X(pa_context_errno) \
    X(pa_context_get_server_info) \
    X(pa_context_get_sink_info_by_index) \
    X(pa_context_get_sink_info_list) \
    X(pa_context_get_sink_input_info) \
    X(pa_context_get_sink_input_info_list) \
    X(pa_context_get_state) \
    X(pa_context_new_with_proplist) \
    X(pa_context_set_sink_input_mute) \
    X(pa_context_set_sink_input_volume) \
    X(pa_context_set_sink_mute_by_index) \
    X(pa_context_set_sink_volume_by_index) \
    X(pa_context_set_state_callback) \
    X(pa_context_set_subscribe_callback) \
    X(pa_context_subscribe) \
    X(pa_context_unref) \
    X(pa_gettimeofday) \
    X(pa_operation_unref) \
    X(pa_proplist_free) \
    X(pa_proplist_gets) \
    X(pa_proplist_new) \
    X(pa_proplist_sets) \
    X(pa_stream_connect_record) \
    X(pa_stream_disconnect) \
    X(pa_stream_drop) \
    X(pa_stream_get_state) \
    X(pa_stream_new_with_proplist) \
    X(pa_stream_peek) \
    X(pa_stream_readable_size) \
    X(pa_stream_set_monitor_stream) \
    X(pa_stream_set_read_callback) \
    X(pa_stream_set_state_callback) \
    X(pa_stream_unref) \
    X(pa_strerror) \
    X(pa_threaded_mainloop_free) \
    X(pa_threaded_mainloop_get_api) \
    X(pa_threaded_mainloop_in_thread) \
    X(pa_threaded_mainloop_lock) \
    X(pa_threaded_mainloop_new) \
    X(pa_threaded_mainloop_set_name) \
    X(pa_threaded_mainloop_start) \
    X(pa_threaded_mainloop_stop) \
    X(pa_threaded_mainloop_unlock) \
    X(pa_timeval_add)

namespace vmx::pulse
{

/**
 * @brief Pointers to the libpulse functions, by their own names.
 * @ingroup internal_linux
 *
 * libpulse is LGPL and may be missing, so vmx neither links to it nor ships it:
 * load() opens the copy the system has. It stays loaded for the life of the process.
 */
struct LinuxPulseApi
{
#define VMX_PULSE_DECLARE(function) decltype(&::function) function = nullptr;
    VMX_PULSE_FUNCTIONS(VMX_PULSE_DECLARE)
#undef VMX_PULSE_DECLARE

    /**
     * @brief Opens libpulse on the first call and returns its functions.
     * @throws std::runtime_error if it is missing or too old, naming the package to install.
     */
    static const LinuxPulseApi &load();

    /** @brief Opens @p pFileName, which load() does with `libpulse.so.0`. Throws as load() does. */
    static LinuxPulseApi open(const char *pFileName);
};

} // namespace vmx::pulse
