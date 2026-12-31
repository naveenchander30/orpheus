"""An adb server with one tablet that plays into a file instead of a speaker.

Speaks just enough of adb's protocol for the orpheus daemon, and the player's
side of proto.h. The tablet's clock can be made to run fast or slow.
"""
import socket
import struct
import threading
import time

FRAME = 8
HELLO, START, DATA, STOP, READY, STATUS, VOLUME = 1, 2, 3, 4, 16, 17, 18
MAGIC, VERSION = 0x4850524F, 2


class FakeTablet:
    def __init__(self, ppm=0.0, connection="USB", state="DEVICE", old_adb=False, stderr_noise=b"", warmup=0.0,
                 volume=None):
        self.rate = 48000 * (1 + ppm * 1e-6)
        self.warmup = warmup  # seconds a sleeping speaker needs to wake up
        self.volume = volume  # (event, volume, max), said whenever the speaker starts
        self.connection, self.state, self.noise = connection, state, stderr_noise
        self.old_adb = old_adb  # before version 35
        self.plugged = True
        self.audio = bytearray()      # everything received
        self.events = []              # (time, name)
        self.fills = []               # (time, frames buffered when playing)
        self.underruns = 0
        self.gap_times = []
        self.gaps = []                # (time, ms since the previous audio)
        self.freezes = []             # (time, ms this process did not run)
        self.commands = []
        self.stall_until = 0.0
        self.player = None
        self.greeted = None           # frames to buffer, as asked by the daemon
        self.trackers = []
        self.lock = threading.Lock()
        self.listener = socket.create_server(("127.0.0.1", 0))
        self.port = self.listener.getsockname()[1]
        threading.Thread(target=self._accept, daemon=True).start()
        threading.Thread(target=self._watch_self, daemon=True).start()

    def _watch_self(self):
        """A busy machine can stop the simulation itself. Notice that."""
        last = time.monotonic()
        while True:
            time.sleep(0.005)
            now = time.monotonic()
            if now - last > 0.02:
                self.freezes.append((now, (now - last) * 1000))
            last = now

    # -- control from the test
    def _list(self):
        if not self.plugged:
            return b""
        if self.old_adb:
            cable = "usb:3-1 " if self.connection == "USB" else ""
            return f"FAKE123                {self.state.lower()} {cable}product:x model:Fake_Tab device:x transport_id:1\n".encode()
        return (
            f'device {{\n  serial: "FAKE123"\n  state: {self.state}\n  bus_address: "3-1"\n'
            f'  model: "Fake_Tab"\n  connection_type: {self.connection}\n'
            f"  negotiated_speed: 480\n  transport_id: 1\n}}\n"
        ).encode()

    def _announce(self):
        payload = self._list()
        for t in list(self.trackers):
            try:
                t.sendall(b"%04x" % len(payload) + payload)
            except OSError:
                self.trackers.remove(t)

    def unplug(self):
        self.plugged = False
        if self.player:
            self.player.shutdown(socket.SHUT_RDWR)
        self._announce()

    def plug(self):
        self.plugged = True
        self._announce()

    def set_state(self, state):
        self.state = state
        self._announce()

    # -- adb server
    def _accept(self):
        while True:
            conn, _ = self.listener.accept()
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            threading.Thread(target=self._serve, args=(conn,), daemon=True).start()

    @staticmethod
    def _read(conn, n):
        data = bytearray()
        while len(data) < n:
            chunk = conn.recv(n - len(data))
            if not chunk:
                raise EOFError
            data += chunk
        return bytes(data)

    def _serve(self, conn):
        try:
            while True:
                request = self._read(conn, int(self._read(conn, 4), 16)).decode()
                self.commands.append(request)
                if request == ("host:track-devices-l" if self.old_adb else "host:track-devices-proto-text"):
                    payload = self._list()
                    conn.sendall(b"OKAY" + b"%04x" % len(payload) + payload)
                    self.trackers.append(conn)
                    return
                if request.startswith("host:transport:") and self.plugged:
                    conn.sendall(b"OKAY")
                elif request.startswith("exec:"):
                    conn.sendall(b"OKAY")
                    self.player = conn
                    self._play(conn)
                    return
                else:
                    conn.sendall(b"FAIL0004nope")
                    return
        except (EOFError, OSError):
            self.events.append((time.monotonic(), "closed"))
            conn.close()

    # -- player
    def _play(self, conn):
        kind, length = struct.unpack("<II", self._read(conn, 8))
        magic, version, rate, channels, target = struct.unpack("<5I", self._read(conn, length))
        assert (kind, magic, version, rate, channels) == (HELLO, MAGIC, VERSION, 48000, 2)
        conn.sendall(struct.pack("<II5I", READY, 20, MAGIC, VERSION, rate, channels, target))
        self.target = self.greeted = target
        self.written = self.played = 0.0
        self.running = self.started = self.awake = self.heard = False
        self.epoch = 0
        self.last_data = 0.0
        threading.Thread(target=self._report, args=(conn,), daemon=True).start()
        while True:
            kind, length = struct.unpack("<II", self._read(conn, 8))
            payload = self._read(conn, length)
            while time.monotonic() < self.stall_until:
                time.sleep(0.005)
            with self.lock:
                now = time.monotonic()
                self._advance(now)
                if kind == START:
                    self.epoch, = struct.unpack("<I", payload)
                    # A full buffer of silence, so that the speaker starts.
                    self.written = self.primed = self.target
                    self.played = 0.0
                    self.wakes_at = now + self.warmup
                    self.started = True
                    self.running = self.awake = self.heard = False
                    self.events.append((now, "start"))
                elif kind == DATA:
                    if self.heard and now - self.last_data > 0.03:
                        self.gaps.append((now, (now - self.last_data) * 1000))
                    self.last_data = now
                    self.audio += payload
                    self.written += length // FRAME
                    self.heard = True
                    if self.awake and not self.running:
                        self.running, self.clock = True, now
                elif kind == STOP:
                    self.started = self.running = False
                    self.events.append((now, "stop"))

    def _advance(self, now):
        if self.started and not self.awake and now >= self.wakes_at:
            self.awake = self.running = True
            self.clock = self.wakes_at
        if not self.running:
            return
        self.played += (now - self.clock) * self.rate
        self.clock = now
        if self.played >= self.written:
            self.played = self.written
            self.running = False
            if self.heard:  # as Output.java does
                self.underruns += 1
                self.gap_times.append(now)
                self.target = min(self.target + 480, 12000)

    def _report(self, conn):
        told = 0
        while True:
            time.sleep(0.004 if self.started and not self.awake else 0.025)
            with self.lock:
                now = time.monotonic()
                self._advance(now)
                if not self.started or not self.awake:
                    continue
                if self.running:
                    self.fills.append((now, self.written - self.played))
                # Real mixers take audio in bursts, so report it that way.
                message = struct.pack("<IIIIqII", STATUS, 24, self.epoch, self.target,
                                      int(self.played) // 480 * 480 - self.primed, 960, self.underruns)
            if self.volume and self.epoch != told:  # before the laptop learns that it may start
                message = struct.pack("<5I", VOLUME, 12, *self.volume) + message
            told = self.epoch
            try:
                conn.sendall(message)
            except OSError:
                return
