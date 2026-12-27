# Linux Backend Plan: VMX

**Status:** done, released as v0.6.0 (2026-12-26). [Linux Backend Architecture](../linux-architecture.md)
describes the result. VMX Deck's half was
[its own plan](https://github.com/kohsh/vmx-deck/blob/main/docs/agent_archive/2026-12-25_linux_plan.md), released as 0.7.0.

On Linux, `createVolumeMixer()` throws "not implemented for this platform".
VMX Deck's Linux server therefore only works with `--mock-mixer`. This plan
adds a real backend with the same features as the other two: devices, app
sessions, volume, mute, notifications and peaks.

## Decision: libpulse, loaded at run time

The backend talks to the sound server through PulseAudio's client library.
PipeWire, the default on current distributions, serves the same protocol
(`pipewire-pulse`), so one backend covers both.

- **Not linked and not shipped.** libpulse is LGPL-2.1-or-later. The backend
  opens the system's `libpulse.so.0` with `dlopen()`. A program built with VMX
  starts without it, and `createVolumeMixer()` then says what is missing.
- **Needed to build:** libpulse's headers (`libpulse-dev`). They aren't copied
  into this repository.
- **Listed:** `THIRD_PARTY_NOTICES.md` and the SBOM name libpulse as something
  the library uses and doesn't contain.
- **No code from other mixers.** `pavucontrol` and most others are GPL.

**Systems:** those with libpulse 14 or newer, on PipeWire or PulseAudio itself:
Ubuntu 22.04, Debian 12, current Fedora, and later.

Native PipeWire (MIT) remains possible later behind the same interface. It
needs more code: the graph, routes, metadata and peaks are left to the client.

## How the models meet

| VMX | libpulse | Notes |
| :-- | :-- | :-- |
| `AudioDevice` | Sink | The ID is the sink's name, which survives a restart; its index doesn't |
| Device name, default | `description`, `default_sink_name` | |
| `AudioSession` | All sink inputs of one app on one sink | See "One session per app" |
| Volume, mute | `pa_cvolume`, `mute` | On libpulse's own scale, which is what other mixers show. The channels' balance is kept: scale, don't overwrite |
| State | `corked` | Corked is `Inactive` |
| Process ID | `application.process.id` | 0 if absent. In a sandbox it is the sandbox's own number, so it is never used to look anything up unless it checks out |
| System sounds | `media.role` = `event` | One session, as on the other platforms |
| Session on another device | The sink input's `sink` changes | Removed from the one device, added to the other |
| Remembered volumes | Nothing to do | The sound server restores app volumes itself, so `volumeMemoryFile` does nothing, as on Windows |
| `ControlCapability` | `Full`; `Unsupported` if the stream has no writable volume | |

## One session per app

A browser opens a stream for each playing tab, so streams are grouped by app
and device. They belong together if they share the first of these that exists:
the Flatpak or Snap app ID, the process ID, or the program and app name.

- **Volume shown:** the loudest stream's. **Setting it** scales them all in
  proportion, so two tabs keep their difference. From 0 they all get the new
  value.
- **Muted** if every stream is. Setting it sets them all.
- **Active** if any stream plays. **Peak:** the highest.
- **A new stream** joins with the volume its app set or the server restored. It
  isn't changed.
- The session goes when its last stream does.

## Volumes above 100 %

Linux allows more than 100 %, macOS and Windows don't. So the limit becomes
something a platform reports:

- **`VolumeMixer::maxVolume()`** is new: 1.0 by default, 1.5 on Linux, as in the
  volume controls of GNOME and KDE.
- **`changeVolume()`** clamps to it instead of to 1.0. Callers that never look
  at it and stay within 1.0 see no difference.
- **`getVolume()` and the observers** report the real value on Linux, which
  another program may have set above even 1.5. This is the one change existing
  callers can notice, and only on Linux.
- **VMX never lowers a volume by itself.** Whether going past 100 % is allowed
  is for the product to decide.

The interface grows, so this is VMX 0.6.0.

## Design

**Threads.** One `pa_threaded_mainloop` for each mixer. Its callbacks update
the VMX objects, whose observers are called on the `NotificationDispatcher` as
always. Rule: never wait for the main loop's lock while holding a VMX lock.
`changeVolume()` and `changeMute()` queue an operation and return; the change
comes back as a notification, as on the other platforms.

**Order of events.** libpulse says only "sink input 42 changed", and the
details arrive later. An object can be gone by then. Every answer is checked
against what is known, and a removal beats an answer that was under way.

**The server goes away.** When the sound server restarts, all devices are
removed, and the backend reconnects with a growing delay of up to 5 seconds.
If there is no server at the start, the mixer starts empty and keeps trying.
Without the library, `createVolumeMixer()` throws and names the package to
install: waiting wouldn't help.

**Peaks.** One recording stream for each sink input or sink monitor, with
plain audio, only while an observer asks for peaks (phase 0 ruled out
`PA_STREAM_PEAK_DETECT`). These streams are marked so that mixers don't list them.

**Devices.** Every sink is listed, virtual ones as well, as other mixers do:
someone's default may well be a noise filter.

**Icons.** `getIconPath()` gives the name of a theme icon, such as `firefox`,
from the stream or the program's `.desktop` file. VMX Deck doesn't use it.

**Building.** `VMX_LINUX_PULSE` is on by default. Configuring fails with the
package's name if the headers are missing; turned off, the platform stays
unsupported as today.

**Files.** Platform code stays thin (the "Humble Object" rule):

| File | Holds |
| :-- | :-- |
| `LinuxPulseApi.{h,cpp}` | `dlopen()` and the table of functions |
| `LinuxVolumeMixer`, `LinuxAudioDevice`, `LinuxAudioSession` | The backend |
| `PulseStreamPolicy.h` | Names, icons, grouping, volume conversion. Portable, so unit-tested and fuzzed everywhere |
| `PulseObjectTracker.h` | Which objects exist, from events and late answers. Portable as well |

## Phases

| Phase | Work | Done when |
| :-- | :-- | :-- |
| 0 | The virtual machine (see Testing). In it, a throwaway program checks what this plan assumes on PipeWire and on PulseAudio: peaks of a single sink input, what sandboxed apps report, volume on hardware sinks | Each assumption is confirmed, or this plan is changed |
| 1 | `maxVolume()` on every platform. `LinuxPulseApi`, connecting and reconnecting, devices, default device, device volume and mute | The integration tests pass against both servers |
| 2 | Sessions: names, icons, volume, mute, moves, system sounds, grouping | Same, and a stream moved between devices is never lost or doubled |
| 3 | Peaks | A tone of known level reads right; no streams are left when nobody asks |
| 4 | Fuzz targets VF-15 (`PulseStreamPolicy`) and VF-16 (`PulseObjectTracker`), a stress test under TSan, `docs/linux-architecture.md`, notices, SBOM, release | An hour each without a finding |
| 5 | VMX Deck, in its own plan. Then both releases | A deck changes real volumes on Linux |

### What phase 0 found

| Assumption | Result |
| :-- | :-- |
| The peak of a single sink input can be read | Yes, exactly, on PipeWire and PulseAudio |
| libpulse's peak detection makes good meters | **No.** On PipeWire 0.3.65 (Debian 12) it can end the whole sound server, and on 1.0 it loses values. The backend takes plain audio and finds the peaks itself |
| Short chunks are harmless | **No.** On PipeWire 1.0, asking for 25 ms or less can silence native programs. The backend asks for 50 ms |
| Apps say who they are | Native PipeWire programs have no `application.process.id`. `pipewire.sec.pid` fills in |
| A meter can always be removed | **No.** On an idle device PipeWire never completes it, and libpulse can't remove it. Idle devices get none |

Details are in [the Linux page](../linux-architecture.md).

## Testing

Linux is the one platform where CI can test real audio: a sound server runs
without a sound card, on virtual devices. A job for each server
(PipeWire with WirePlumber, and PulseAudio) creates null sinks, plays tones
with known levels, and checks that VMX sees and changes what `pactl` reports.
It also kills the server and expects a recovery.

**A virtual machine** on the maintainer's Mac covers a real desktop: Ubuntu
24.04 with GNOME, in UTM, with 4 GB of memory and a 25 GB disk. It is for
looking at real programs: a browser with several tabs, a Flatpak app, GNOME's
own volume control beside ours, and a Black Pill deck passed through over USB.
The Mac is an ARM machine, so it runs an ARM build. CI covers x64, the one that
is released.

**Not tested:** Bluetooth, headphone jacks and real sound cards. The first
release says so and asks for reports.

## Decided

| Question | Answer |
| :-- | :-- |
| One session per stream or per app? | Per app and device |
| Above 100 % | Allowed where the platform reports it, up to 150 % on Linux |
| Virtual outputs | All listed |
| Order | Linux and volumes above 100 % come out together |

## Not covered

- **Microphones and other inputs.** VMX handles outputs only.
- **Moving apps between devices.** No platform of VMX offers it.
- **ALSA or JACK without a sound server.** Neither knows about apps' volumes.
- **A desktop app for Linux.** VMX Deck has a server there.
