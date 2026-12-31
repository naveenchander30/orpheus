#!/usr/bin/env python3
"""Runs the real daemon against a private PipeWire and a simulated tablet.

Silent by design: the private PipeWire has no sound card, and does not share a
socket, a config or a session bus with the desktop. Scenarios run side by side.
"""
import array
import atexit
import concurrent.futures
import json
import os
import random
import re
import shutil
import statistics
import struct
import subprocess
import sys
import tempfile
import time

from fake_tablet import FRAME, FakeTablet

HERE = os.path.dirname(os.path.abspath(__file__))
DAEMON = os.environ.get("ORPHEUS", os.path.join(HERE, "..", "build", "orpheus"))
SINK = "orpheus.FAKE123"

WIREPLUMBER = """wireplumber.profiles = { main = {
  monitor.alsa = disabled, monitor.alsa-midi = disabled, monitor.bluez = disabled
  monitor.bluez-midi = disabled, monitor.v4l2 = disabled, monitor.libcamera = disabled
  hardware.audio = disabled, hardware.bluetooth = disabled
  hardware.video-capture = disabled } }"""


class Rig:
    """A private PipeWire, a simulated tablet and the daemon."""

    def __init__(self, name, props=None, options=(), preload=None, **tablet):
        self.name = name
        self.dir = tempfile.mkdtemp(prefix="orpheus-", dir=os.environ["XDG_RUNTIME_DIR"])
        self.procs = []
        self.drives = not props  # the sink is the clock, unless a test says otherwise
        self.tablet = FakeTablet(**tablet)
        wp = os.path.join(self.dir, "conf/wireplumber/wireplumber.conf.d")
        os.makedirs(wp)
        with open(os.path.join(wp, "test.conf"), "w") as f:
            f.write(WIREPLUMBER)
        bin_dir = os.path.join(self.dir, "bin")
        os.mkdir(bin_dir)
        with open(os.path.join(bin_dir, "adb"), "w") as f:  # `adb push`
            f.write("#!/bin/sh\n")
        os.chmod(os.path.join(bin_dir, "adb"), 0o755)
        self.env = {
            k: v for k, v in os.environ.items()
            if not k.startswith(("PIPEWIRE", "PULSE", "DBUS_SESSION"))
        } | {
            "XDG_RUNTIME_DIR": self.dir,
            "XDG_CONFIG_HOME": os.path.join(self.dir, "conf"),
            "XDG_STATE_HOME": os.path.join(self.dir, "state"),
            "ANDROID_ADB_SERVER_PORT": str(self.tablet.port),
            "PATH": bin_dir + ":" + os.environ["PATH"],
        }
        atexit.register(self.close)  # leave nothing running if a test breaks
        self.spawn("pipewire")
        self.wait(lambda: os.path.exists(os.path.join(self.dir, "pipewire-0")), "PipeWire")
        self.spawn("wireplumber")
        time.sleep(1)
        self.daemon_env = {"PIPEWIRE_PROPS": json.dumps(props)} if props else {}
        if preload:
            self.daemon_env["LD_PRELOAD"] = os.path.join(os.path.dirname(os.path.abspath(DAEMON)), preload)
        self.start_daemon(*options)

    def start_daemon(self, *options):
        self.daemon = self.spawn(DAEMON, "--verbose", "--player", __file__, *options, env=self.daemon_env)

    def restart_daemon(self, *options):
        self.daemon.terminate()
        assert self.daemon.wait(10) == 0
        self.tablet.greeted = None
        self.start_daemon(*options)
        return self.wait(lambda: self.tablet.greeted, "the tablet to be greeted") / 48

    def spawn(self, *cmd, env=None):
        name = "orpheus" if cmd[0] == DAEMON else os.path.basename(cmd[0])
        log = open(os.path.join(self.dir, name + ".log"), "ab")
        p = subprocess.Popen(cmd, env=self.env | (env or {}), stdout=log, stderr=log)
        self.procs.append(p)
        return p

    def run(self, *cmd):
        return subprocess.run(cmd, env=self.env, capture_output=True, text=True, timeout=20).stdout

    def log(self):
        with open(os.path.join(self.dir, "orpheus.log")) as f:
            return f.read()

    def sink(self):
        for o in json.loads(self.run("pw-dump") or "[]"):
            if o.get("info", {}).get("props", {}).get("node.name") == SINK:
                return o
        return None

    @staticmethod
    def wait(condition, what, timeout=8):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            value = condition()
            if value:
                return value
            time.sleep(0.05)
        raise AssertionError(f"timed out waiting for {what}")

    def play(self, path):
        return self.spawn("pw-play", "--target", SINK, path)

    def close(self):
        atexit.unregister(self.close)
        for p in reversed(self.procs):  # the daemon before its PipeWire
            p.terminate()
            p.wait(10)
        self.last_log = self.log()
        shutil.rmtree(self.dir)


def write_wav(path, seconds, seed=1, level=0.5):
    """Noise: any lost, repeated or resampled frame shows up in a comparison."""
    rng = random.Random(seed)
    block = array.array("f", (rng.uniform(-level, level) for _ in range(48000 * 2)))
    data = b"".join(
        array.array("f", block[k:] + block[:k]).tobytes()
        for k in (rng.randrange(0, 96000, 2) for _ in range(seconds)))
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVEfmt " +
                struct.pack("<IHHIIHH", 16, 3, 2, 48000, 48000 * FRAME, FRAME, 32) +
                b"data" + struct.pack("<I", len(data)) + data)
    return data


def fills_ms(tablet, after):
    first = tablet.fills[0][0]
    return [f * 1000 / 48000 for t, f in tablet.fills if t - first > after]


def check_exact(tablet, data):
    """A player that is late leaves silence, which is not ours to fix. Noise has no
    silent frames, so whatever remains without them must be the file."""
    silence, audio = bytes(FRAME), tablet.audio
    frames = (audio[i:i + FRAME] for i in range(0, len(audio), FRAME))
    heard = b"".join(f for f in frames if f != silence)
    if heard != data:
        n = next((i for i in range(0, min(len(heard), len(data)), FRAME)
                  if heard[i:i + FRAME] != data[i:i + FRAME]), min(len(heard), len(data)))
        raise AssertionError(f"frames were lost or altered: {(len(data) - len(heard)) / FRAME / 48:.1f} ms "
                             f"are missing, the first difference is at {n / FRAME / 48:.1f} ms")


def exact_audio_volume_and_cable(rig):
    node = rig.wait(rig.sink, "the output")
    props = node["info"]["props"]
    assert props["node.description"] == "Fake Tab (USB)", props["node.description"]
    assert props["media.class"] == "Audio/Sink"

    wav = os.path.join(rig.dir, "a.wav")
    data = write_wav(wav, 4)
    rig.play(wav).wait(15)
    rig.wait(lambda: any(n == "stop" for _, n in rig.tablet.events), "STOP after playback")
    check_exact(rig.tablet, data)
    yield f"4 s of audio arrived bit for bit ({len(data)} bytes)"

    latency = [p["maxNs"] or p["minNs"] for p in rig.sink()["info"]["params"].get("ProcessLatency", [])
               if "maxNs" in p] or [p.get("ns") for p in rig.sink()["info"]["params"]["ProcessLatency"]]
    assert 50e6 < latency[0] < 160e6, latency
    yield f"delay reported to players: {latency[0] / 1e6:.0f} ms"

    rig.run("wpctl", "set-volume", str(node["id"]), "0.5")
    rig.tablet.audio.clear()
    rig.play(wav).wait(15)
    rig.wait(lambda: len(rig.tablet.audio) >= len(data), "quieter audio")
    heard = array.array("f", bytes(rig.tablet.audio[len(data) // 2:len(data) // 2 + 96000 * 4]))
    peak = max(map(abs, heard))
    assert abs(peak - 0.5 * 0.5 ** 3) < 0.002, peak  # desktop volume is cubic
    yield f"the desktop volume slider works (50 % gives a peak of {peak:.4f})"

    player = rig.play(wav)
    time.sleep(1)
    rig.tablet.unplug()
    time.sleep(1)
    assert rig.sink(), "the output vanished without a grace period"
    rig.wait(lambda: rig.sink() is None, "the output to go away", 6)
    player.terminate()
    rig.tablet.plug()
    rig.wait(rig.sink, "the output after plugging back in")
    yield "unplugging removes the output after 3 s and replugging restores it"


def long_run(rig):
    rig.wait(rig.sink, "the output")
    wav = os.path.join(rig.dir, "long.wav")
    write_wav(wav, 36)
    rig.play(wav)
    rig.wait(lambda: rig.tablet.fills, "playback")
    time.sleep(1)
    classes = rig.run("ps", "-L", "-o", "cls=", "-p", str(rig.daemon.pid)).split()
    time.sleep(32)
    t = rig.tablet
    busy = os.getloadavg()[0] > os.cpu_count()
    late = [g for g in t.gap_times if time.monotonic() - g < 15]
    assert len(t.gap_times) <= 5, f"{len(t.gap_times)} gaps"
    # On an overloaded machine the simulated tablet itself runs late, which a
    # real one does not. The daemon's own timing has to hold regardless.
    assert busy or not late, "gaps in the last 15 s"
    timing = [tuple(map(float, m)) for m in re.findall(r"cycle ([\d.]+) ms, slowest send ([\d.]+)", rig.log())]
    cycle, send = (sorted(column)[len(timing) * 9 // 10] for column in zip(*timing))
    realtime = sum(c in ("RR", "FF") for c in classes)
    if realtime == 2:
        assert cycle < 16 and send < 8, f"daemon late: cycle {cycle} ms, send {send} ms"
    fills = fills_ms(t, 24)
    mean, target = statistics.mean(fills), t.target / 48
    assert abs(mean - target) < (30 if busy else 10), f"buffer settled at {mean:.1f} ms, wanted {target:.0f}"
    yield (f"33 s with {len(t.gap_times)} gaps, buffer {mean:.1f} ms on average "
           f"(target {target:.0f}, load {os.getloadavg()[0]:.0f})")
    yield f"in 9 of 10 half seconds, cycles were under {cycle} ms (nominal 10.7) and sends took under {send} ms"
    yield f"{realtime} of 2 audio threads had real time priority"


def stall(rig):
    rig.wait(rig.sink, "the output")
    wav = os.path.join(rig.dir, "s.wav")
    write_wav(wav, 14)
    rig.play(wav)
    time.sleep(3)
    rig.tablet.stall_until = time.monotonic() + 0.7
    time.sleep(6)
    recent = statistics.mean(f for _, f in rig.tablet.fills[-40:]) * 1000 / 48000
    assert "catching up" in rig.log(), "did not notice the stall"
    assert recent < 100, f"still {recent:.0f} ms behind"
    yield f"after a 0.7 s USB stall the delay came back to {recent:.0f} ms"
    # Dropping more than there was too much of would empty the buffer.
    late = [g for g in rig.tablet.gap_times if g > rig.tablet.stall_until + 0.1]
    lowest = min(f for t, f in rig.tablet.fills if t > rig.tablet.stall_until + 0.1) / 48
    assert not late and lowest > 15, f"{len(late)} gaps afterwards, down to {lowest:.0f} ms"
    yield f"without emptying the buffer again (never under {lowest:.0f} ms)"


def slow_speaker(rig):
    rig.wait(rig.sink, "the output")
    wav = os.path.join(rig.dir, "w.wav")
    data = write_wav(wav, 3)
    rig.play(wav).wait(15)
    t = rig.tablet
    rig.wait(lambda: any(n == "stop" for _, n in t.events), "STOP after playback")
    assert t.fills[0][0] - t.events[0][0] > 0.29, "the speaker was awake at once, so this tests nothing"
    assert "catching up" not in rig.log(), "audio piled up and was dropped"
    busy = os.getloadavg()[0] > os.cpu_count()
    assert len(t.gap_times) <= busy, f"{len(t.gap_times)} gaps"
    early = statistics.mean(f for at, f in t.fills if 0.1 < at - t.fills[0][0] < 1) / 48
    assert abs(early - t.target / 48) < 25, f"started with {early:.0f} ms buffered"
    if rig.drives:
        check_exact(t, data)
    yield (f"a speaker that needs 0.3 s to wake up: {early:.0f} ms buffered from the start, "
           + ("nothing lost" if rig.drives else "nothing piled up"))


def remembers_the_buffer(rig):
    rig.wait(rig.sink, "the output")
    t = rig.tablet
    assert t.greeted == 50 * 48
    wav = os.path.join(rig.dir, "r.wav")
    write_wav(wav, 6)
    rig.play(wav)
    rig.wait(lambda: t.fills, "playback")
    for _ in range(3):
        time.sleep(1)
        t.stall_until = time.monotonic() + 0.15
    time.sleep(1)
    grown = t.target / 48
    assert grown >= 60, "no gap, so this tests nothing"
    path = os.path.join(rig.dir, "state/orpheus/FAKE123")
    with open(path) as f:
        saved = f.read()
    assert saved.startswith(f"buffer {grown:.0f} ms"), saved
    started = rig.restart_daemon()
    assert started == grown, f"started with {started:.0f} ms, needed {grown:.0f}"
    yield f"starts with the {grown:.0f} ms that the tablet needed last time"

    started = rig.restart_daemon("--latency", "30")
    with open(path) as f:
        assert started == 30 and f.read() == saved, started
    yield "--latency comes first, and does not change what was remembered"


def tells_about_the_volume(rig):
    rig.wait(rig.sink, "the output")
    t = rig.tablet
    player = next(c for c in t.commands if c.startswith("exec:"))
    assert "keep-volume" not in player, player
    wav = os.path.join(rig.dir, "v.wav")
    write_wav(wav, 1)

    def play(*volume):
        t.volume = volume
        before = len(rig.log())
        rig.play(wav).wait(15)
        return [l for l in rig.log()[before:].splitlines() if "volume" in l]

    said = play(1, 3, 16)
    assert said == ["Fake Tab: turned its media volume up from 3 to 16"], said
    said = play(4, 5, 16)
    assert len(said) == 1 and "leaving its media volume at 5 of 16" in said[0], said
    assert play(4, 5, 16) == [], "said the same thing twice"
    yield "says once what happened to the tablet's volume"

    rig.restart_daemon("--keep-volume")
    rig.wait(rig.sink, "the output")
    player = [c for c in t.commands if c.startswith("exec:")][-1]
    assert "Player keep-volume" in player, player
    said = play(6, 3, 16)
    assert said == ["Fake Tab: its media volume is only at 3 of 16"], said
    assert play(6, 12, 16) == []
    yield "--keep-volume reaches the tablet, and then only a low volume is worth a line"


def not_a_cable(rig):
    time.sleep(3)
    assert rig.sink() is None, "used a tablet that is not on a cable"
    assert not any(c.startswith("exec:") for c in rig.tablet.commands)
    yield "a tablet on wireless debugging is ignored"


def not_authorized_yet(rig):
    rig.wait(lambda: "allow USB debugging" in rig.log(), "the hint")
    assert rig.sink() is None
    rig.tablet.set_state("DEVICE")
    rig.wait(rig.sink, "the output once allowed")
    yield "waits for the USB debugging prompt, then connects"


def busy_while_connecting(rig):
    rig.wait(rig.sink, "the output")
    time.sleep(1)
    yield "a tablet that answers before its thread is set up does no harm"


# Each PipeWire asks the system for real time threads, which are rationed. The
# scenarios that need them go first, without the others competing.
GROUPS = [
    [
        (long_run, {"ppm": 300}),
        (long_run, {"ppm": -300, "props": {"priority.driver": 1}}),
        (exact_audio_volume_and_cable, {}),
    ],
    [
        (stall, {}),
        (slow_speaker, {"warmup": 0.3}),
        (slow_speaker, {"warmup": 0.3, "props": {"priority.driver": 1}}),
        (remembers_the_buffer, {}),
        (tells_about_the_volume, {}),
        (not_a_cable, {"connection": "SOCKET"}),
        (not_authorized_yet, {"state": "UNAUTHORIZED"}),
        (not_a_cable, {"connection": "SOCKET", "old_adb": True}),
        (not_authorized_yet, {"state": "UNAUTHORIZED", "old_adb": True}),
        (busy_while_connecting, {"preload": "slow_threads.so"}),
    ],
]


def run(scenario, args):
    title = scenario.__name__.replace("_", " ") + (f" {args}" if args else "")
    rig = Rig(title, **args)
    lines, failed = [f"== {title}"], False
    try:
        for line in scenario(rig):
            lines.append("ok   " + line)
        assert rig.daemon.poll() is None, "the daemon died"
    except Exception as e:  # noqa: BLE001 - report every kind of failure alike
        failed = True
        lines.append(f"FAIL {type(e).__name__}: {e}")
        if rig.daemon.poll() is not None:
            lines.append(f"     | the daemon had died with {rig.daemon.returncode}")
        t = rig.tablet
        zero = t.events[0][0] if t.events else 0
        lines.append("     | gaps in arriving audio: " + ", ".join(f"{ms:.0f} ms at {at - zero:.1f} s" for at, ms in t.gaps))
        lines.append("     | simulation frozen: " + ", ".join(f"{ms:.0f} ms at {at - zero:.1f} s" for at, ms in t.freezes))
        lines += ["     | " + l for l in rig.log().splitlines()[-4:]]
    rig.close()
    if rig.daemon.returncode != 0 and not failed:
        failed = True
        lines.append(f"FAIL the daemon exited with {rig.daemon.returncode}")
        lines += ["     | " + l for l in rig.last_log.splitlines()[-40:]]
    print("\n".join(lines), flush=True)
    return failed


if __name__ == "__main__":
    only = sys.argv[1:]
    unknown = set(only) - {s[0].__name__ for group in GROUPS for s in group}
    if unknown:
        sys.exit(f"no such scenario: {', '.join(sorted(unknown))}")
    failed = False
    for group in GROUPS:
        chosen = [s for s in group if not only or s[0].__name__ in only]
        if not chosen:
            continue
        # Processes, not threads: a tablet that waits for another one's Python
        # code would stutter.
        with concurrent.futures.ProcessPoolExecutor(len(chosen)) as pool:
            failed |= any(list(pool.map(run, *zip(*chosen))))
    sys.exit(failed)
