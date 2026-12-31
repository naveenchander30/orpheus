<picture>
  <source media="(prefers-color-scheme: dark)" srcset="assets/logo-dark.svg">
  <img src="assets/logo-light.svg" height="80" alt="Orpheus">
</picture>

# Use your Android phone as a USB speaker for Linux

[![Latest release](https://img.shields.io/github/v/release/naveenchander30/orpheus)](https://github.com/naveenchander30/orpheus/releases/latest)

Plug an Android phone or tablet into your Linux laptop, and Orpheus adds it as an output
in your normal sound settings.

- **USB cable only.** No Wi-Fi, no Bluetooth, no network port.
- **No app on the phone**, and no root.
- **Clean stereo sound.** Uncompressed, 48 kHz, 32 bit.
- **In sync with video.** The delay is about 100 to 150 ms, and players make up for it.

[Install](#install) · [Set up the phone](#set-up-the-phone) ·
[Troubleshooting](#troubleshooting) · [Options](#options) ·
[How it works](#how-it-works) · [Build it yourself](#build-it-yourself)

## What you need

- A 64 bit Intel or AMD computer with **PipeWire 1.4 or newer**. Check with
  `pipewire --version`. Ubuntu 24.04 and Debian 12 are too old.
- A phone or tablet with **Android 6 or newer**.
- A USB cable that carries data. Some only charge.

## Install

### Fedora 43 and newer

```sh
sudo dnf install https://github.com/naveenchander30/orpheus/releases/download/v0.1.0/orpheus-0.1.0-1.x86_64.rpm
```

### Debian 13, Ubuntu 25.10 and newer

```sh
curl -fLO https://github.com/naveenchander30/orpheus/releases/download/v0.1.0/orpheus_0.1.0_amd64.deb
sudo apt install ./orpheus_0.1.0_amd64.deb
```

### Switch it on

After installing the rpm or deb, run this once, as your normal user. Orpheus then
starts by itself every time you log in:

```sh
systemctl --user daemon-reload
systemctl --user enable --now orpheus
```

### Other distributions: AppImage

Install `adb` first. The package is called `android-tools` on Arch and Fedora, and
`adb` on Debian and Ubuntu. Then:

```sh
curl -fLO https://github.com/naveenchander30/orpheus/releases/download/v0.1.0/Orpheus-0.1.0-x86_64.AppImage
chmod +x Orpheus-0.1.0-x86_64.AppImage
./Orpheus-0.1.0-x86_64.AppImage
```

It works for as long as it runs. Press Ctrl+C to stop it.

All files, with the source code and checksums, are on the
[release page](https://github.com/naveenchander30/orpheus/releases/latest).

## Set up the phone

Once per phone or tablet:

1. Open Settings, About phone, and tap **Build number** seven times.
2. Open Settings, System, Developer options, and turn on **USB debugging**. Some
   phones keep these menus in another place.
3. Plug the phone into the laptop and unlock it. When it asks whether to allow USB
   debugging, tick **Always allow from this computer** and accept.

Now pick your phone, for example **"A142 (USB)"**, in the sound settings. From then on,
plugging it in is enough.

Set the loudness with the laptop's volume slider. Orpheus turns the phone's own media
volume all the way up while it plays and puts it back afterwards, so
**start with the slider low**.

## Troubleshooting

Start with `orpheus status`. With the AppImage, add `status` after its file name.

| Problem | What to do |
|---|---|
| The phone is not listed | Check that USB debugging is on, and try another cable or port. |
| It says "unlock the screen and allow USB debugging" | Unlock the phone and accept the question. If none appears, unplug the phone and plug it in again. |
| It says "ready", but there is no output | See if Orpheus runs: `systemctl --user status orpheus` |
| Very quiet | Turn up the laptop's slider, then the phone's media volume. If you changed the volume on the phone, Orpheus leaves it alone until you plug it in again. |
| Short gaps in the sound | Wait a moment. Orpheus adds a little delay after each gap and remembers it for that phone. |
| Too much delay in games | Try a [smaller buffer](#options). |

The log says more: `journalctl --user -u orpheus -f`. If you are stuck,
[open an issue](https://github.com/naveenchander30/orpheus/issues) with the log and the
name of your phone.

## Options

| Option | What it does |
|---|---|
| `--latency MS` | Buffer to start with, from 10 to 250 ms. Normally 50, or what the phone needed last time. Try 25 for less delay. |
| `--keep-volume` | Never touch the phone's volume. |
| `--verbose` | Write measurements to the log. |
| `--allow-network` | Also use emulators and wireless debugging. Off unless you ask for it. |

To use one all the time, run `systemctl --user edit orpheus` and add:

```ini
[Service]
ExecStart=
ExecStart=/usr/bin/orpheus --latency 25
```

Then run `systemctl --user restart orpheus`. If you built Orpheus yourself, the path is
`%h/.local/bin/orpheus`.

## Good to know

**Volume on the phone**

- It is put back 5 seconds after the sound stops, and at once when you unplug the phone
  or stop Orpheus. If that fails, the next connection puts it back.
- Only the media volume of the phone's own speaker is changed, never ringtones, alarms,
  headphones or Bluetooth.
- While the laptop plays, media from the phone itself is loud too.

**Delay**

- After each gap the buffer grows by 10 ms. After two hours without one, the next start
  tries 10 ms less.
- What each phone needs is kept in `~/.local/state/orpheus`.

**Unplugging**

- The output stays for 3 seconds in case the cable only wiggled. Then the sound moves to
  your next output, usually the laptop's speakers.

**Tested on**

- A real Nothing A142 with Android 16, and emulated Android 6, 7.1, 9, 14 and 16. Other
  devices should work. Reports are welcome.

## Uninstall

```sh
systemctl --user disable --now orpheus
sudo dnf remove orpheus    # Fedora
sudo apt remove orpheus    # Debian, Ubuntu
```

For the AppImage, delete the file. You can turn USB debugging off again on the phone.

## How it works

```
apps -> PipeWire output "<phone> (USB)" -> orpheus -> adb over USB -> player -> speaker
                      ^                                                 |
                      +------------ speed follows the phone ------------+
```

**On the laptop** (`linux/`), a small C program watches adb, Android's tool for USB
debugging, for devices on a cable. It copies a small player to `/data/local/tmp` and
starts it with `app_process`, the way scrcpy does. Audio goes in through the player's
standard input and playback positions come back through its standard output, so no port
is opened on either device.

**On the phone** (`android/`), the player is plain Java around `AudioTrack` in low latency
mode. The format of the data is in [`linux/src/proto.h`](linux/src/proto.h).

**Keeping time.** The two devices have separate clocks that drift apart. Instead of
resampling, Orpheus runs PipeWire at the speed at which the phone really plays. The
samples arrive unchanged, as 32 bit float stereo.

**Starting cleanly.** A sleeping speaker needs up to 0.3 seconds to wake up. The player
wakes it with silence, and the music starts only when the speaker runs, so the beginning
is not cut off.

## Build it yourself

On Fedora:

```sh
sudo dnf install android-tools pipewire-devel gcc make unzip java-latest-openjdk-devel
git clone https://github.com/naveenchander30/orpheus
cd orpheus
make install
systemctl --user daemon-reload
systemctl --user enable --now orpheus
```

This installs into `~/.local`, and `make uninstall` removes it. The first build downloads
Google's Android build tools, about 125 MB.

`make check` runs the tests in about a minute, without a sound. They use a private
PipeWire and a simulated phone, and cover bit exact audio, volume, clock drift, slow
speakers, USB stalls, unplugging and authorisation. They depend on real timing, so on a
very busy computer the bit exact test can fail. Try again when it is less busy.

`make source`, `make deb`, `make rpm` and `make appimage` build the release files. Pushing
a tag such as `v0.1.0` makes GitHub build, test and publish them.

## License

[Apache License 2.0](LICENSE). The way the player starts without being an app follows
[scrcpy](https://github.com/Genymobile/scrcpy).
