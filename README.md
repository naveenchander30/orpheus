<img src="assets/icon.svg" width="64" height="64" alt="">

# Orpheus

Plug an Android tablet or phone into a Linux laptop and it becomes a sound output,
like a USB speaker. Pick it in the normal sound settings. The audio travels over the
USB cable only; tablets on Wi-Fi or Bluetooth are ignored.

Nothing gets installed on the tablet, and it does not need root. Phones work as
well. Android 6 or newer; in use on a real phone with Android 16, and tried on
emulated Android 6, 7.1, 9, 14 and 16.

## Install

Get the file for your system from the
[latest release](https://github.com/naveenchander30/orpheus/releases/latest). They are
for 64 bit Intel and AMD, and need PipeWire 1.4 or newer.

| System | Install |
|---|---|
| Fedora 43 and newer | `sudo dnf install ./orpheus-*.rpm` |
| Debian 13, Ubuntu 25.10 and newer | `sudo apt install ./orpheus_*.deb` |
| Others | the AppImage, see below |

Then switch it on for your user. It starts by itself from then on:

```sh
systemctl --user daemon-reload
systemctl --user enable --now orpheus
```

**AppImage:** install `adb` from your distribution (often called android-tools), make
the file executable and run it in a terminal. It works for as long as it runs.

Ubuntu 24.04 and Debian 12 have an older PipeWire, so Orpheus does not run there.

## Set up the tablet

Orpheus reaches the tablet through adb, Android's own tool for USB debugging. The
packages install it. On the tablet, once:

1. Settings, About tablet: tap **Build number** seven times.
2. Settings, System, Developer options: turn on **USB debugging**.
3. Plug it into the laptop, unlock it, and allow debugging for this computer
   (tick "Always allow").

Then choose "<tablet> (USB)" in the sound settings. If it is not there,
`orpheus status` says whether the tablet is seen.

The laptop's volume slider sets the loudness, and 100 % is as loud as the tablet
can get. For that, Orpheus turns the tablet's media volume all the way up while
it plays.

## Good to know

- **The tablet's volume** is put back 5 seconds after the music stops, and at once
  when you unplug it or stop Orpheus. If something goes wrong on the way, the
  next connection puts it back. Only the media volume of the tablet's own speaker
  is touched, never ringtones or alarms, and never the volume of headphones or
  Bluetooth. If those are in use when the music starts, nothing is changed.
  While the laptop plays, media from the tablet itself is loud too.
- If you change the volume on the tablet while the laptop plays, it stays as you
  set it, until you plug the tablet in again. To always leave it alone, add
  `--keep-volume` (see below for how). Then turn the tablet up by hand.
- **Delay** is about 100 to 150 ms: the 50 ms buffer plus the tablet's own output.
  Orpheus reports it to PipeWire, so video players stay in sync. Games will feel
  it. For less, add `--latency 25`.
- The buffer grows by 10 ms after each gap, so a busy laptop costs delay rather
  than dropouts. Orpheus remembers what each tablet needed (in
  `~/.local/state/orpheus`) and starts there next time. After two hours without a
  gap, the next start tries 10 ms less. With `--latency` it always starts with
  the buffer you ask for.
- To add an option, run `systemctl --user edit orpheus` and put these lines there:
  ```ini
  [Service]
  ExecStart=
  ExecStart=/usr/bin/orpheus --latency 25
  ```
  If you built it yourself, the path is `%h/.local/bin/orpheus`.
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

A sleeping speaker needs up to 0.3 seconds to wake up. The player wakes it with
silence, and the sink lets the music start only when the speaker runs. So nothing
is cut off at the start, and no delay piles up.

The two devices have separate clocks that drift apart. Instead of resampling,
the sink drives PipeWire's graph at the speed at which the tablet really plays,
so samples arrive unchanged: 32 bit float, 48 kHz, stereo.

The tablet side (`android/`) is plain Java around `AudioTrack` in low latency
mode. The wire format is in `linux/src/proto.h`.

## Build it yourself

On Fedora:

```sh
sudo dnf install android-tools pipewire-devel gcc make unzip java-latest-openjdk-devel
make install
systemctl --user daemon-reload
systemctl --user enable --now orpheus
```

This installs into `~/.local`, and `make uninstall` removes it. The first build
downloads Google's Android build tools, about 125 MB. `make deb`, `make rpm` and
`make appimage` build the packages. A tag such as `v0.1.0` makes GitHub build, test and
publish them.

## Tests

`make check` is silent. It runs the real program against a private PipeWire with
no sound card and a simulated tablet, and covers bit exact audio, volume, clock
drift, slow speakers, USB stalls, unplugging and authorisation. The rules for the
tablet's volume are tested apart from Android. It takes about a minute.
The timing is real, so on an overloaded laptop PipeWire itself can lose a cycle
and fail the bit exact check. Try again when it is less busy.

## License

[Apache License 2.0](LICENSE), copyright 2026 naveenchander30. The way the player
starts without being an app follows [scrcpy](https://github.com/Genymobile/scrcpy).
