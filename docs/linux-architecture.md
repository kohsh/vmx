# Linux Backend Architecture (PulseAudio & PipeWire) {#linux_architecture}

PulseAudio's model is close to `vmx`'s: it has output devices ("sinks"), playing streams ("sink
inputs"), and a volume and mute for each. PipeWire, the default on current distributions, serves
the same protocol through `pipewire-pulse`. One backend on PulseAudio's client library, **libpulse**,
therefore covers both.

| `vmx` | libpulse | Handled by |
| :-- | :-- | :-- |
| `AudioDevice` | Sink; its name is the ID | `LinuxAudioDevice` |
| `AudioSession` | All sink inputs of one app on one sink | `LinuxAudioSession`, `pulse::identifyApp()` |
| Notifications | Subscription events, then a query for the details | `pulse::LinuxPulseClient`, `pulse::PulseObjectTracker` |
| Peaks | A record stream for each sink and sink input that plays | `pulse::LinuxPulseClient`, `pulse::PulseMeterBuffer` |

---

## 1. Opened at Run Time

libpulse is LGPL and may be missing on a system. `pulse::LinuxPulseApi` opens `libpulse.so.0` with
`dlopen()` and looks up each function. So `vmx` neither links to it nor ships it, and a program built
with `vmx` starts without it. `vmx::createVolumeMixer()` then throws, naming the package to install.

Only libpulse's headers are needed to build. `-DVMX_LINUX_PULSE=OFF` builds without the backend.

---

## 2. From Events to Objects

libpulse says only that "sink input 42 changed". The client asks for the details, which arrive later,
when the object may be gone. `pulse::PulseObjectTracker` keeps what is known, drops answers about
removed objects, and builds a complete `pulse::MixerView`: every device with its sessions.
`LinuxVolumeMixer` then makes its devices match that view. Comparing whole views is simple and cheap
for a few dozen objects, and leaves no order of events that needs its own code.

PipeWire (1.0.5) sends no event when an app moves to another device while a meter listens to it. So
while something plays there, the client also asks for all streams once a second.

The tracker and `pulse::identifyApp()` don't include libpulse. They are tested and fuzzed on every
platform (VF-15 and VF-16).

### One session per app

A browser opens a stream for each playing tab. Streams on one device share a session if they share the
first of these that exists: being an event sound, the sandbox's app ID, the process ID with the
program's name, or the program and app name.

- The session shows the loudest stream's volume. Setting it scales all of them in proportion, and each
  stream's channels too, so balance is kept.
- It is muted if all streams are, and active if any plays.

---

## 3. Threads and Locks

`pa_threaded_mainloop` runs libpulse's callbacks on a thread of its own, with the loop's lock held.
That lock guards everything in `pulse::LinuxPulseClient`.

- **The loop's lock comes before every `vmx` lock.** Callbacks hold it while they update devices. So
  `changeVolume()` takes it without holding a lock, and peaks are published after it is released.
- **Requests don't wait.** `changeVolume()` returns once libpulse has queued the request. The new volume
  comes back as an event.
- **Devices may outlive the mixer,** so they share ownership of the client. After
  `LinuxPulseClient::close()`, requests return `false`.

---

## 4. Without a Sound Server

The mixer starts empty and retries, after 0.25 seconds at first and every 5 seconds at most. If the
server goes away, all devices are removed, and they return with it. The backend never starts a server
itself (`PA_CONTEXT_NOAUTOSPAWN`).

---

## 5. Peak Meters

Each meter is a record stream bound to one sink input with `pa_stream_set_monitor_stream()`. The
choices below come from measurements on PipeWire 0.3.48, 0.3.65 and 1.0.5:

| Choice | Reason |
| :-- | :-- |
| Stereo, of which the louder side counts | Mixed to mono, a sound on one side reads half as loud, and 0.3.65 also changes the level |
| 50 ms in each delivery (`kMeterValuesPerChunk`) | With 25 ms or less, a program that uses PipeWire natively fell silent about every second time the meters were detached and attached again at once. With 50 ms it never did |
| Plain audio, and peaks found here | libpulse's own peak detection (`PA_STREAM_PEAK_DETECT`) ended the whole sound server on 0.3.65 at 200 values a second, and lost values on 1.0.5 at 40 |
| A quarter of a second of buffer (`pulse::PulseMeterBuffer`) | Values arrive in bursts, up to 0.2 seconds apart, and would make the meter flicker. The last value is held for up to 1.5 seconds. That hides nothing: a playing app sends values even when silent, and a paused one has no meter |
| The application ID `org.PulseAudio.pavucontrol`, on meters only | GNOME shows its microphone icon while anything records, meters of outputs included. It makes an exception for volume controls, which it knows by two fixed IDs. `vmx` never records an input, and its connection is named `vmx` |
| Meters stay for a second after the last use | An observer that comes right back finds them |
| No meters where nothing plays | PipeWire completes a meter only once its device runs, and libpulse can't remove an incomplete one |

**PipeWire 0.3.48** (Ubuntu 22.04) delivers one app's meter evenly and the others with pauses,
some over a second; no setting avoids it. Those meters can freeze for a moment. Levels, volumes and
everything else are right, and Ubuntu 22.04 isn't affected unless PipeWire was set up there by hand:
its default is PulseAudio. 0.3.65 (Debian 12) is even.

---

## 6. Volumes Above 100 %

Linux can amplify, so `VolumeMixer::maxVolume()` is 1.5 here, the limit of GNOME's and KDE's volume
controls. Volumes are reported as they are, also above that, if another program set them. `vmx` never
lowers one by itself.

Volumes use libpulse's own (cubic) scale, so they agree with the desktop's. `volumeMemoryFile` does
nothing: the sound server remembers each app's volume.

---

## 7. Testing

`tests/linux/LinuxBackendTest.cpp` runs against real servers with virtual devices, without a sound card:
see @ref testing_and_ci. Real sound cards, Bluetooth and headphone jacks aren't covered.

---

## Related Pages

- @ref internal_architecture — the shared object model, dispatch and locks
- @ref windows_architecture and @ref macos_architecture — the other backends
- @ref testing_and_ci — test boundaries and workflows
