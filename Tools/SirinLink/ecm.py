"""Single-owner ECM client for the SDK host protocol. Python 3 standard library."""
import argparse
import secrets
import socket
import struct
import sys
import time
from contextlib import ExitStack

from .imu_telemetry import Decoder, pack, unpack


def _receive_exact(sock, length, deadline):
    data = bytearray()
    while len(data) < length:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("ECM handshake timed out")
        sock.settimeout(remaining)
        chunk = sock.recv(length - len(data))
        if not chunk:
            raise ConnectionError("ECM peer closed the connection")
        data.extend(chunk)
    return data


class Session:
    """One TCP request reader. Use independent sockets for telemetry and text logs."""

    def __init__(self, host, port, timeout=3.0):
        self.host, self.port, self.timeout = host, port, timeout
        self.resources = ExitStack()
        self.decoder = Decoder()
        self.sequence = secrets.randbits(32)
        self.control = self.udp = self.log_socket = None
        self.last_datagram = None

    def __enter__(self):
        try:
            self.control = self.resources.enter_context(socket.create_connection(
                (self.host, self.port), self.timeout))
            self.control.sendall(b"SLK1")
            welcome = _receive_exact(self.control, 36, time.monotonic() + self.timeout)
            if welcome[:4] != b"SLK1":
                raise ValueError("Unsupported ECM handshake")
            self.token, self.identity = welcome[4:20], welcome[20:32]
            self.udp_port, self.log_port = struct.unpack_from("<HH", welcome, 32)
            self.peer = self.control.getpeername()[0]
            self.decoder = Decoder()
            self.last_datagram = None
            return self
        except BaseException:
            self.resources.close()
            raise

    def __exit__(self, *args):
        if self.log_socket is not None:
            self.log_socket.close()
            self.log_socket = None
        self.resources.close()
        self.control = self.udp = None

    def _read_frames(self, deadline):
        while True:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("Timed out waiting for SirinLink frames")
            self.control.settimeout(remaining)
            chunk = self.control.recv(4096)
            if not chunk:
                raise ConnectionError("ECM protocol connection closed")
            frames = self.decoder.feed(chunk)
            if frames:
                return frames

    def receive_events(self):
        """Read an event batch while no request owns the protocol stream."""
        deadline = time.monotonic() + self.timeout
        while True:
            events = [f for f in self._read_frames(deadline) if f[0] == 2]
            if events:
                return events

    def request(self, service, message, payload=b"", on_event=None):
        """Return response body; a timeout on a write leaves its outcome unknown."""
        self.sequence = (self.sequence + 1) & 0xffffffff
        seq = self.sequence
        self.control.settimeout(self.timeout)
        self.control.sendall(pack(service, message, seq, payload))
        deadline = time.monotonic() + self.timeout
        while True:
            result = None
            for frame in self._read_frames(deadline):
                kind, svc, msg, number, body = frame
                if kind == 2 and on_event is not None:
                    on_event(frame)
                if (kind, svc, msg, number) == (1, service, message, seq):
                    if len(body) < 2:
                        raise ValueError("Truncated response")
                    status, = struct.unpack_from("<H", body)
                    if status == 1:  # deferred work accepted
                        continue
                    if status:
                        raise ValueError(f"SirinLink status 0x{status:04x}")
                    result = body[2:]
            if result is not None:
                return result

    def open_log(self):
        """Caller may close/reopen this socket independently of the session."""
        if not self.log_port:
            raise ValueError("USB logging is disabled")
        if self.log_socket is not None and self.log_socket.fileno() >= 0:
            raise RuntimeError("Log connection already open")
        sock = socket.create_connection((self.peer, self.log_port), self.timeout)
        try:
            sock.sendall(b"SLG1" + self.token)
            sock.settimeout(None)
            self.log_socket = sock
            return sock
        except BaseException:
            sock.close()
            raise

    def bind_udp(self):
        if self.udp is not None:
            return
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            sock.connect((self.peer, self.udp_port))
            deadline = time.monotonic() + self.timeout
            while time.monotonic() < deadline:
                sock.send(b"SUB1" + self.token)
                sock.settimeout(max(0.001, min(0.25, deadline - time.monotonic())))
                try:
                    reply = sock.recv(2048)
                except TimeoutError:
                    continue
                if reply == b"SUA1" + self.identity:
                    self.udp = self.resources.enter_context(sock)
                    return
            raise TimeoutError("No UDP binding acknowledgement")
        except BaseException:
            sock.close()
            raise

    def receive_sample(self):
        if self.udp is None:
            raise RuntimeError("Bind UDP first")
        deadline = time.monotonic() + self.timeout
        while time.monotonic() < deadline:
            self.udp.settimeout(max(0.001, deadline - time.monotonic()))
            wire = self.udp.recv(2048)
            if not (22 <= len(wire) <= 520 and wire[:4] == b"SUT1" and
                    wire[4:16] == self.identity and wire[20] == wire[-1] == 0):
                continue
            seq, = struct.unpack_from("<I", wire, 16)
            if self.last_datagram is not None:
                delta = (seq - self.last_datagram) & 0xffffffff
                if not 0 < delta < 0x80000000:
                    continue
            try:
                frame = unpack(wire[21:-1])
            except ValueError:
                continue
            if frame[:2] == (2, 4) and frame[2] in (0x02, 0x07, 0x12):
                self.last_datagram = seq
                return frame
        raise TimeoutError("No current telemetry sample")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("port", type=int, help="protocol TCP port")
    parser.add_argument("action", choices=("hello", "log", "sample"))
    parser.add_argument("--index", type=int, default=0, help="SOURCE V2 signal index")
    parser.add_argument("--hz", type=int, default=10)
    args = parser.parse_args()
    with Session(args.host, args.port) as session:
        if args.action == "hello":
            print(session.request(0, 1).hex())
        elif args.action == "log":
            with session.open_log() as log:
                while chunk := log.recv(4096):
                    sys.stdout.buffer.write(chunk)
                    sys.stdout.buffer.flush()
        else:
            session.bind_udp()
            catalog = session.request(4, 0x10, struct.pack("<HB", 0, 1))
            session.request(4, 0x11, catalog[:4] + struct.pack("<BHH", 1, args.index, args.hz))
            while True:
                print(session.receive_sample()[4].hex(), flush=True)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
