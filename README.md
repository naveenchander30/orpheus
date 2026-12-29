<img src="assets/icon.svg" width="64" height="64" alt="">

# Orpheus

Plug an Android tablet into a Linux laptop and it becomes a sound output, like a
USB speaker. Pick it in the normal sound settings. The audio travels over the
USB cable only; tablets on Wi-Fi or Bluetooth are ignored.

Nothing gets installed on the tablet, and it does not need root. Android 6 or
newer; tried on emulated Android 7.1, 9, 14 and 16.

## Set up

On the tablet, once:

1. Settings, About tablet: tap **Build number** seven times.
2. Settings, System, Developer options: turn on **USB debugging**.
3. Plug it into the laptop, unlock it, and allow debugging for this computer
   (tick "Always allow").

On the laptop (Fedora):

```sh
sudo dnf install android-tools pipewire-devel gcc make java-latest-openjdk-devel
make install
systemctl --user daemon-reload
systemctl --user enable --now orpheus
```

The first build downloads Google's Android build tools, about 125 MB.

Then choose "<tablet> (USB)" in the sound settings. If it is not there,
`~/.local/bin/orpheus status` says whether the tablet is seen.

The tablet's media volume applies as well and is often low by default. Turn it
up on the tablet, then use the laptop's slider.

## Good to know

- **Delay** is about 100 to 150 ms: the 50 ms buffer plus the tablet's own output.
  Orpheus reports it to PipeWire, so video players stay in sync. Games will feel
  it. For less, run `systemctl --user edit orpheus` and set
  `ExecStart=` (empty) followed by `ExecStart=%h/.local/bin/orpheus --latency 25`.
- The buffer grows by 10 ms after each gap, so a busy laptop costs delay rather
  than dropouts.
- After unplugging, the output stays for 3 seconds in case the cable only
  wiggled. Then the music moves to your next output, usually the laptop speakers.
- Logs: `journalctl --user -u orpheus -f`. Add `--verbose` for measurements.

## How it works

```
apps -> PipeWire sink "<tablet> (USB)" -> orpheus -> adb over USB -> player -> speaker
                     ^                                                  |
                     +------------ speed follows the tablet ------------+
```

The laptop side (`linux/`) is a small C program. It watches adb for tablets on a
cable, copies a small player to `/data/local/tmp` and starts it with
`app_process`, the way scrcpy does. Audio goes in through the player's standard
input and playback positions come back through its standard output, so no port is
opened on either device.

The two devices have separate clocks that drift apart. Instead of resampling,
the sink drives PipeWire's graph at the speed at which the tablet really plays,
so samples arrive unchanged: 32 bit float, 48 kHz, stereo.

The tablet side (`android/`) is plain Java around `AudioTrack` in low latency
mode. The wire format is in `linux/src/proto.h`.

## Tests

`make check` is silent. It runs the real program against a private PipeWire with
no sound card and a simulated tablet, and covers bit exact audio, volume, clock
drift, USB stalls, unplugging and authorisation. It takes about a minute.
The timing is real, so on an overloaded laptop PipeWire itself can lose a cycle
and fail the bit exact check. Try again when it is less busy.
