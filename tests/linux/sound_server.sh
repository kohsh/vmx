#!/bin/sh
# sound_server.sh start|stop|run: a private sound server without sound cards, for the Linux backend's tests.
#
#   VMX_TEST_SERVER=pipewire|pulseaudio sound_server.sh run COMMAND...
#
# `run` makes a new XDG_RUNTIME_DIR, starts the server there, runs COMMAND and cleans up. The user's own
# server isn't touched. COMMAND can restart the server with `stop` and `start`. Exits with 77 (skipped, for
# CTest) if the server or its tools aren't installed.
set -u

pids="${XDG_RUNTIME_DIR:-}/vmx-test-server.pids"
log="${XDG_RUNTIME_DIR:-}/vmx-test-server.log"

launch() {
    "$@" >>"$log" 2>&1 &
    echo $! >>"$pids"
}

# PipeWire answers before WirePlumber is up, and refuses a default device until then. WirePlumber
# makes a dummy device when there is no other, so any default device means that it is.
ready() {
    case "$VMX_TEST_SERVER" in
        pipewire) LC_ALL=C pactl info 2>/dev/null | grep -q '^Default Sink: [^@]' ;;
        *) pactl info >/dev/null 2>&1 ;;
    esac
}

wait_ready() {
    tries=0
    until ready; do
        tries=$((tries + 1))
        if [ $tries -gt 100 ]; then
            echo "the test sound server didn't start:" >&2
            cat "$log" >&2
            exit 1
        fi
        sleep 0.1
    done
}

start() {
    : >"$pids"
    case "$VMX_TEST_SERVER" in
        pipewire)
            launch pipewire
            sleep 0.3
            launch wireplumber
            launch pipewire-pulse
            ;;
        pulseaudio)
            launch pulseaudio -n --daemonize=no --exit-idle-time=-1 --use-pid-file=no \
                -L "module-native-protocol-unix auth-anonymous=1"
            ;;
        *)
            echo "VMX_TEST_SERVER must be pipewire or pulseaudio" >&2
            exit 2
            ;;
    esac
    wait_ready
}

stop() {
    while read -r pid; do
        kill "$pid" 2>/dev/null
    done <"$pids"
    while read -r pid; do
        while kill -0 "$pid" 2>/dev/null; do sleep 0.05; done
    done <"$pids"
    rm -f "$XDG_RUNTIME_DIR/pulse/native"
}

case "${1:-}" in
    start) start ;;
    stop) stop ;;
    run)
        for tool in "$VMX_TEST_SERVER" pactl pacat dbus-run-session; do
            command -v "$tool" >/dev/null || { echo "skipped: $tool isn't installed"; exit 77; }
        done
        # WirePlumber needs a session bus; a private one keeps the user's out of it
        if [ -z "${VMX_TEST_PRIVATE_BUS:-}" ]; then
            VMX_TEST_PRIVATE_BUS=1 exec dbus-run-session -- "$0" "$@"
        fi
        shift
        XDG_RUNTIME_DIR=$(mktemp -d)
        XDG_STATE_HOME="$XDG_RUNTIME_DIR/state"
        XDG_CONFIG_HOME="$XDG_RUNTIME_DIR/config"
        export XDG_RUNTIME_DIR XDG_STATE_HOME XDG_CONFIG_HOME
        mkdir -p "$XDG_STATE_HOME" "$XDG_CONFIG_HOME"
        # Every client makes this folder. PipeWire 0.3 fails to start if one does so just before it.
        mkdir -m 700 "$XDG_RUNTIME_DIR/pulse"
        unset PULSE_SERVER PULSE_RUNTIME_PATH PIPEWIRE_REMOTE PIPEWIRE_RUNTIME_DIR
        "$0" start || exit 1
        "$@"
        result=$?
        "$0" stop
        if [ $result -ne 0 ]; then
            echo "--- the sound server's log:" >&2
            tail -30 "$XDG_RUNTIME_DIR/vmx-test-server.log" >&2
        fi
        rm -rf "$XDG_RUNTIME_DIR"
        exit $result
        ;;
    *)
        echo "usage: sound_server.sh start|stop|run COMMAND..." >&2
        exit 2
        ;;
esac
