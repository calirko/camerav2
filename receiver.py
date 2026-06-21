"""
Minimal UDP -> MJPEG bridge for the ESP32 camerav2 streamer.

The ESP32 sends JPEG frames split into UDP chunks. We reassemble them and
re-serve the newest frame as an MJPEG HTTP stream for ETVR. JPEG bytes pass
through untouched (no decode), so this is pure standard library: no OpenCV,
numpy, or OBS.

Multiple boards run identical firmware and all blast to the same UDP port, so
the only thing that tells them apart is their source IP. We key off that: each
distinct board gets its own reassembly state and its own MJPEG server, assigned
the next free HTTP port (first board -> 8080, second -> 8081, ...). Point one
ETVR instance at each printed URL.

    python receiver.py
    -> point ETVR (or a browser) at the printed http://<pc-ip>:808x/ URLs

Stop with Ctrl+C.
"""

import socket
import struct
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

UDP_PORT = 5005          # must match STREAM_PORT in camerav2.ino
HTTP_PORT = 8080         # ETVR connects here
STREAM_FPS = 50          # cap frames/s sent to each client. ETVR reads every frame
                         # in order, so feeding faster than its tracker runs just
                         # builds a backlog. Match this to ETVR's processing rate:
                         # lower it if backpressure still climbs, raise if it keeps up.
HEADER = struct.Struct("<IHH")  # frame_id u32, chunk_idx u16, chunk_total u16
MAX_PKT = 2048
KEEP_FRAMES = 8          # in-flight incomplete frames to retain before dropping oldest
INACTIVITY_RESET = 2.0   # s without packets => sender restarted
ROLLBACK_RESET = 1000    # frame_id dropping this much => sender restarted (counter rolled to 0)


def local_ip() -> str:
    """Best-effort LAN IP of this machine (the address the camera streams to)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("8.8.8.8", 80))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


class Latest:
    """Single-slot mailbox holding the newest complete JPEG frame."""

    def __init__(self) -> None:
        self._cv = threading.Condition()
        self._jpeg = None
        self._seq = 0

    def put(self, jpeg: bytes) -> None:
        with self._cv:
            self._jpeg = jpeg
            self._seq += 1
            self._cv.notify_all()

    def get(self, last_seq: int, timeout: float = 1.0):
        """Block until a frame newer than last_seq (or timeout). Returns (seq, jpeg)."""
        with self._cv:
            if self._seq == last_seq:
                self._cv.wait(timeout)
            return self._seq, self._jpeg


class Board:
    """Per-board reassembly state plus the MJPEG server serving just this board.

    Each board is identified by its source IP and owns an independent frame
    buffer, mailbox, and HTTP port, so two boards on the same firmware never
    mix frames or contend for one stream.
    """

    def __init__(self, ip: str, http_port: int) -> None:
        self.ip = ip
        self.http_port = http_port
        self.latest = Latest()
        self.frames: "dict[int, dict[int, bytes]]" = {}
        self.last_done = -1
        self.last_pkt = 0.0
        self.count, self.last_log = 0, time.time()

        self.server = ThreadingHTTPServer(("0.0.0.0", http_port), make_handler(self.latest))
        self.server.daemon_threads = True
        threading.Thread(target=self.server.serve_forever, daemon=True).start()

    def feed(self, pkt: bytes) -> None:
        """Add one chunk, reassemble, and publish the newest complete frame."""
        fid, idx, total = HEADER.unpack_from(pkt)

        now = time.time()
        if (self.last_pkt and now - self.last_pkt > INACTIVITY_RESET) or \
           (self.last_done >= 0 and fid + ROLLBACK_RESET < self.last_done):
            self.frames.clear()
            self.last_done = -1
        self.last_pkt = now

        if fid <= self.last_done:
            return  # already delivered a newer or equal frame

        chunks = self.frames.setdefault(fid, {})
        chunks[idx] = pkt[HEADER.size:]
        if len(chunks) < total:
            while len(self.frames) > KEEP_FRAMES:
                self.frames.pop(min(self.frames))
            return

        try:
            data = b"".join(chunks[i] for i in range(total))
        except KeyError:
            self.frames.pop(fid, None)  # missing chunk; abandon this frame
            return

        for k in [k for k in self.frames if k <= fid]:
            self.frames.pop(k, None)  # reap this and any older still-pending frames
        self.last_done = fid
        self.latest.put(data)

        self.count += 1
        if now - self.last_log >= 2.0:
            print(f"[{self.ip}:{self.http_port}] {self.count / (now - self.last_log):.0f} fps")
            self.count, self.last_log = 0, now


def reader(sock: socket.socket, boards: "dict[str, Board]") -> None:
    """Drain the socket and dispatch each packet to its source board.

    A packet from an unseen IP spins up a fresh Board on the next free HTTP
    port. Only this thread touches `boards`, so no locking is needed.
    """
    while True:
        try:
            pkt, addr = sock.recvfrom(MAX_PKT)
        except socket.timeout:
            continue
        except OSError:
            break
        if len(pkt) < HEADER.size:
            continue

        ip = addr[0]
        board = boards.get(ip)
        if board is None:
            http_port = HTTP_PORT + len(boards)
            board = boards[ip] = Board(ip, http_port)
            print(f"board {ip} -> MJPEG  http://{local_ip()}:{http_port}/   (point an ETVR here)")
        board.feed(pkt)


def make_handler(latest: Latest):
    class Handler(BaseHTTPRequestHandler):
        def do_GET(self) -> None:
            if self.path.rstrip("/") not in ("", "/stream", "/stream.mjpg", "/mjpg"):
                self.send_error(404)
                return
            # Stay real-time. TCP_NODELAY ships each frame at once, and a tiny
            # send buffer stops the OS queueing frames ahead -- so when a slow
            # client (ETVR reads in order and never skips) stalls, our write
            # blocks, the loop waits, then grabs the newest frame and drops the
            # stale ones instead of building a growing backlog.
            try:
                self.connection.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 15)
            except OSError:
                pass
            self.send_response(200)
            self.send_header("Cache-Control", "no-cache, private")
            self.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
            self.end_headers()
            last = 0
            interval = 1.0 / STREAM_FPS
            next_send = time.monotonic()
            try:
                while True:
                    last, jpeg = latest.get(last)
                    if jpeg is None:
                        continue
                    self.wfile.write(b"--frame\r\nContent-Type: image/jpeg\r\n")
                    self.wfile.write(f"Content-Length: {len(jpeg)}\r\n\r\n".encode())
                    self.wfile.write(jpeg)
                    self.wfile.write(b"\r\n")
                    # Pace to STREAM_FPS. Intermediate frames are dropped in the
                    # mailbox, so the next one we grab is always the freshest --
                    # this throttles the rate without adding latency.
                    next_send += interval
                    delay = next_send - time.monotonic()
                    if delay > 0:
                        time.sleep(delay)
                    else:
                        next_send = time.monotonic()  # fell behind; resync the clock
            except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                pass  # client disconnected

        def log_message(self, *a) -> None:
            pass  # silence per-request stderr logging

    return Handler


def main() -> None:
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
    sock.bind(("0.0.0.0", UDP_PORT))
    sock.settimeout(0.5)

    boards: "dict[str, Board]" = {}
    print(f"UDP {UDP_PORT} listening -> each board gets http://{local_ip()}:{HTTP_PORT}+ as it appears")
    try:
        reader(sock, boards)  # runs until the socket closes
    except KeyboardInterrupt:
        pass
    finally:
        for board in boards.values():
            board.server.shutdown()
        sock.close()


if __name__ == "__main__":
    main()
