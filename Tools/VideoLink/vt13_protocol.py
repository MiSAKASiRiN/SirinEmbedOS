#!/usr/bin/env python3
"""VT13 Protocol-only receive and SRVL Ping diagnostics; no device I/O on import."""
import argparse
import importlib
import json
import math
import os
from pathlib import Path
import secrets
import struct
import sys
import threading
import time


def load_vtlink(root):
    """Load the caller-selected DJIC5 kit; never bundle or modify that library."""
    root = Path(root).expanduser().resolve()
    expected = root / "vtlink" / "__init__.py"
    if not expected.is_file():
        raise ValueError("--vtlink-root must contain vtlink/__init__.py")
    existing = sys.modules.get("vtlink")
    if existing and Path(existing.__file__).resolve() != expected:
        raise ValueError("another vtlink package is already imported")
    sys.path.insert(0, str(root))
    kit = importlib.import_module("vtlink")
    if Path(kit.__file__).resolve() != expected:
        raise ValueError("loaded vtlink does not match --vtlink-root")
    for name in ("DumlParser", "UplinkDecoder", "vt13_custom"):
        if not hasattr(kit, name):
            raise ValueError("vtlink kit lacks " + name)
    return kit


def ping_request(request_id):
    if not 0 <= request_id <= 0xffffffff:
        raise ValueError("request_id must fit uint32")
    payload = bytearray(30)
    payload[:6] = b"SRVL\x01\x81"
    struct.pack_into("<I", payload, 8, request_id)
    for i in range(12, 30):
        payload[i] = (request_id + i * 17) & 255
    return bytes(payload)


def downlink_packet(kit, payload, *, a5_sequence=0, transport_sequence=0, timestamp_ms=0):
    """Encode one 0311 command without opening a port. Never pad or truncate."""
    if not isinstance(payload, (bytes, bytearray)) or len(payload) not in (30, 60):
        raise ValueError("0311 requires 30 or 60 bytes")
    if len(payload) == 30:
        return kit.vt13_custom(bytes(payload), a5_sequence=a5_sequence,
                               transport_sequence=transport_sequence, timestamp_ms=timestamp_ms)
    # vtlink 1.0 limits vt13_custom to 30 B. Reuse its lower layers so the
    # AA trailer and both CRCs follow the same contract at either length.
    protocol = kit.protocol
    inner = protocol.business_frame(0x0311, bytes(payload), a5_sequence)
    segment = protocol.aa_type2_transport(inner, timestamp_ms=timestamp_ms,
                                          sequence=transport_sequence)
    return protocol.duml(0x63, segment, sender=0xAA, receiver=0x77, sequence=0)


def ping_packet(kit, request_id, transport_sequence, milliseconds):
    return downlink_packet(kit, ping_request(request_id),
                          a5_sequence=transport_sequence & 255,
                          transport_sequence=transport_sequence & 65535,
                          timestamp_ms=milliseconds & 65535)


class Observer:
    """Pure incremental parser. Callers serialize expect/feed/expire/summary.

    An ACK must match all 30 bytes of one pending request. Unsolicited or late
    ACKs never count as success. Only host-monotonic times enter RTT statistics.
    """
    def __init__(self, kit):
        self.duml = kit.DumlParser()
        self.uplink = kit.UplinkDecoder()
        self.pending = {}
        self.stats = dict(duml_frames=0, monitor_frames=0, custom_0309=0,
                          custom_0310=0, unsupported_envelopes=0,
                          srvl_acks=0, malformed_srvl_acks=0,
                          exact_ack_matches=0, unmatched_acks=0,
                          ping_timeouts=0)
        self.monitor_first = None
        self.monitor_last = None
        self.rtt_count = 0
        self.rtt_sum = 0.0
        self.rtt_min = None
        self.rtt_max = None

    def expect(self, payload, sent_at):
        payload = bytes(payload)
        if len(payload) != 30 or payload[:8] != b"SRVL\x01\x81\0\0":
            raise ValueError("only SRVL v1 diagnostic Ping requests are tracked")
        request_id = struct.unpack_from("<I", payload, 8)[0]
        if request_id in self.pending or len(self.pending) >= 8:
            raise ValueError("duplicate request ID or eight pending requests")
        self.pending[request_id] = (payload, sent_at)

    def expire(self, now, timeout):
        expired = [key for key, (_, sent) in self.pending.items()
                   if now - sent >= timeout]
        for key in expired:
            del self.pending[key]
            self.stats["ping_timeouts"] += 1
        return [{"kind": "ping_timeout", "request_id": key} for key in expired]

    def feed(self, data, received_at):
        events = []
        for frame in self.duml.feed(data):
            self.stats["duml_frames"] += 1
            endpoint = (frame["sender"], frame["receiver"], frame["set"], frame["id"])
            payload = frame["payload"]
            if endpoint == (0x77, 0xaa, 0x3f, 0xf6):
                self.stats["monitor_frames"] += 1
                event = {"kind": "monitor", "payload_hex": payload.hex()}
                if len(payload) in (10, 12):
                    event["words_u16"] = list(struct.unpack("<" + "H" * (len(payload) // 2), payload))
                self.monitor_first = self.monitor_first or event
                self.monitor_last = event
                events.append(event)
                continue
            if endpoint != (0x77, 0xaa, 9, 0x62):
                continue
            try:
                messages, encoding = self.uplink.feed(payload)
            except ValueError:
                # Background AA redundancy/FEC is not a malformed SRVL ACK.
                self.stats["unsupported_envelopes"] += 1
                continue
            for message in messages:
                command = message["command_id"]
                if command not in (0x0309, 0x0310):
                    continue
                self.stats[f"custom_{command:04x}"] += 1
                body = bytes.fromhex(message["payload_hex"])
                if command != 0x0310 or body[:6] != b"SRVL\x01\x03":
                    continue
                if len(body) != 300 or any(body[6:8]) or any(body[46:]):
                    self.stats["malformed_srvl_acks"] += 1
                    continue
                self.stats["srvl_acks"] += 1
                ack = body[16:46]
                request_id = struct.unpack_from("<I", ack, 8)[0]
                sequence, uptime_ms = struct.unpack_from("<II", body, 8)
                event = dict(kind="srvl_ack", request_id=request_id,
                             srvl_sequence=sequence, mcu_uptime_ms=uptime_ms,
                             encoding=encoding, exact_match=False, ack_hex=ack.hex())
                pending = self.pending.get(request_id)
                if pending is not None and ack == pending[0]:
                    del self.pending[request_id]
                    self.stats["exact_ack_matches"] += 1
                    rtt = (received_at - pending[1]) * 1000
                    self.rtt_count += 1
                    self.rtt_sum += rtt
                    self.rtt_min = rtt if self.rtt_min is None else min(self.rtt_min, rtt)
                    self.rtt_max = rtt if self.rtt_max is None else max(self.rtt_max, rtt)
                    event.update(exact_match=True, host_observed_rtt_ms=rtt)
                else:
                    self.stats["unmatched_acks"] += 1
                events.append(event)
        return events

    def summary(self):
        return {**self.stats, "invalid_duml_bytes": self.duml.invalid,
                "invalid_a5_bytes": self.uplink.invalid_bytes,
                "pending_request_ids": sorted(self.pending),
                "monitor_first": self.monitor_first, "monitor_last": self.monitor_last,
                "monitor_note": "Preserved raw words; firmware layouts differ. No automatic RC/loss inference.",
                "host_observed_rtt_ms": {"count": self.rtt_count,
                    "min": self.rtt_min, "max": self.rtt_max,
                    "mean": self.rtt_sum / self.rtt_count if self.rtt_count else None}}


def run_session(port, kit, *, duration=30.0, ping_rate=0.0, ping_timeout=3.0,
                emit=None, stop_event=None):
    """Use one already-open, exclusively owned serial port; never close it.

    A dedicated thread owns read() throughout the run; the calling thread only
    schedules bounded Ping writes. The caller must set finite read/write timeouts.
    Tests may supply an in-memory port implementing read/write/in_waiting.
    """
    if not math.isfinite(duration) or duration < 0:
        raise ValueError("duration must be finite and nonnegative; zero runs until stopped")
    if not math.isfinite(ping_rate) or not 0 <= ping_rate <= 40:
        raise ValueError("ping_rate must be between 0 and 40 Hz")
    if not math.isfinite(ping_timeout) or ping_timeout <= 0:
        raise ValueError("ping_timeout must be finite and positive")
    if ping_rate and duration and duration <= ping_timeout:
        raise ValueError("Ping duration must exceed ping_timeout")
    observer = Observer(kit)
    lock = threading.Lock()
    stop = stop_event if stop_event is not None else threading.Event()
    started = time.monotonic()
    deadline = started + duration if duration else None
    counters = dict(rx_bytes=0, tx_bytes=0, ping_writes=0,
                    skipped_full_pending=0, reader_iterations=0)
    errors = []

    def event(item):
        if emit is not None:
            emit({"elapsed_s": time.monotonic() - started, **item})

    def reader():
        try:
            while not stop.is_set():
                # Wake on the first byte instead of adding a full timeout to
                # every small ACK, then drain only bytes already available.
                data = port.read(1)
                available = min(port.in_waiting, 16383)
                if available:
                    data += port.read(available)
                received_at = time.monotonic()
                with lock:
                    counters["reader_iterations"] += 1
                    if not data:
                        continue
                    counters["rx_bytes"] += len(data)
                    for item in observer.feed(data, received_at):
                        event(item)
        except Exception as error:
            with lock:
                errors.append("reader: " + str(error))
            stop.set()

    request_id = secrets.randbits(32)
    transport_sequence = 0
    next_ping = started
    thread = threading.Thread(target=reader, name="vt13-protocol-reader", daemon=True)
    thread.start()
    interrupted = False
    try:
        while not stop.is_set() and (deadline is None or time.monotonic() < deadline):
            now = time.monotonic()
            with lock:
                for item in observer.expire(now, ping_timeout):
                    event(item)
            # Reserve the last timeout interval for replies; no retry/replay.
            if ping_rate and now >= next_ping and (deadline is None or now < deadline - ping_timeout):
                next_ping = now + 1.0 / ping_rate
                with lock:
                    available = len(observer.pending) < 8
                    if not available:
                        counters["skipped_full_pending"] += 1
                if available:
                    request_id = (request_id + 1) & 0xffffffff
                    transport_sequence = (transport_sequence + 1) & 65535
                    payload = ping_request(request_id)
                    packet = ping_packet(kit, request_id, transport_sequence, int(now * 1000))
                    with lock:
                        observer.expect(payload, now)
                    written = port.write(packet)
                    with lock:
                        counters["tx_bytes"] += written
                        if written != len(packet):
                            raise OSError(f"short Ping write: {written}/{len(packet)}")
                        counters["ping_writes"] += 1
                        event({"kind": "ping_write", "request_id": request_id,
                               "payload_hex": payload.hex(), "bytes": written})
            stop.wait(0.005)
    except KeyboardInterrupt:
        interrupted = True
    except Exception as error:
        errors.append("session: " + str(error))
    finally:
        stop.set()
        thread.join(timeout=1.0)
    if thread.is_alive():
        errors.append("reader did not stop within 1 second; verify finite port.read timeout")
    with lock:
        for item in observer.expire(time.monotonic(), ping_timeout):
            event(item)
        report = {**counters, **observer.summary(), "errors": errors}
    report.update(duration_s=time.monotonic() - started, requested_duration_s=duration,
                  interrupted=interrupted, ping_rate_hz=ping_rate,
                  ping_timeout_s=ping_timeout, mode="ping" if ping_rate else "receive_only",
                  all_sent_pings_acked=bool(counters["ping_writes"]) and
                  report["exact_ack_matches"] == counters["ping_writes"],
                  limits=["Host RTT includes USB, wireless, UART, FDCAN and software scheduling where present; not a one-way delay or hard bound.",
                          "Opening Protocol CDC correlated with continuous RC in one device/host test; continuous application reads were not proven necessary.",
                          "No keyboard, motor, arbitrary custom, video, or Debug CDC commands are sent."])
    return report


def finite_nonnegative(value):
    result = float(value)
    if not math.isfinite(result) or result < 0:
        raise argparse.ArgumentTypeError("must be finite and nonnegative")
    return result


def finite_positive(value):
    result = float(value)
    if not math.isfinite(result) or result <= 0:
        raise argparse.ArgumentTypeError("must be finite and positive")
    return result


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vtlink-root", required=True, type=Path,
                        help="DJIC5 VT_Link_Development_Kit directory containing vtlink/")
    parser.add_argument("--port", required=True, help="explicit VT13 Protocol CDC path; never auto-selected")
    parser.add_argument("--duration", type=finite_nonnegative, default=30.0,
                        help="seconds, default 30; 0 keeps Protocol open until Ctrl-C")
    parser.add_argument("--ping-rate", type=float, default=0.0,
                        help="0 (default): receive only; 1 Hz recommended, maximum 40 Hz shared SDK limit")
    parser.add_argument("--ping-timeout", type=finite_positive, default=3.0)
    parser.add_argument("--report", type=Path, help="also save final JSON report")
    parser.add_argument("--jsonl", type=Path, help="optional incremental monitor/Ping/ACK events")
    args = parser.parse_args(argv)
    if not math.isfinite(args.ping_rate) or not 0 <= args.ping_rate <= 40:
        parser.error("--ping-rate must be finite and between 0 and 40 Hz")
    if args.ping_rate and args.duration and args.duration <= args.ping_timeout:
        parser.error("--duration must exceed --ping-timeout when sending Ping")
    if args.report and args.jsonl and args.report.resolve() == args.jsonl.resolve():
        parser.error("--report and --jsonl must use different files")
    events = None
    port = None
    report = {"errors": [], "port": args.port}
    try:
        kit = load_vtlink(args.vtlink_root)
        import serial
        if args.jsonl:
            events = args.jsonl.open("w", encoding="utf-8")
        if args.report and not args.report.parent.is_dir():
            raise ValueError("--report parent directory does not exist")
        kwargs = dict(port=None, baudrate=961200, bytesize=8, parity="N", stopbits=1,
                      timeout=0.02, write_timeout=0.2, xonxoff=False,
                      rtscts=False, dsrdtr=False)
        if os.name == "posix":
            kwargs["exclusive"] = True
        port = serial.Serial(**kwargs)
        port.dtr = False
        port.rts = False
        port.port = args.port
        port.open()

        def emit(item):
            if events:
                events.write(json.dumps(item, ensure_ascii=False) + "\n")
                events.flush()

        report = run_session(port, kit, duration=args.duration, ping_rate=args.ping_rate,
                             ping_timeout=args.ping_timeout, emit=emit)
        report.update(port=args.port, baudrate=961200, data_bits=8, stop_bits=1,
                      parity="N", flow_control=False, dtr=False, rts=False,
                      vtlink_version=getattr(kit, "__version__", None))
    except Exception as error:
        report = {"errors": [str(error)], "port": args.port}
    finally:
        if port is not None:
            try:
                port.close()
            except Exception as error:
                report["errors"].append("close: " + str(error))
        if events:
            try:
                events.close()
            except Exception as error:
                report["errors"].append("JSONL close: " + str(error))
    encoded = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if args.report:
        try:
            args.report.write_text(encoded, encoding="utf-8")
        except OSError as error:
            report["errors"].append("report: " + str(error))
            encoded = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    print(encoded, end="")
    if report["errors"]:
        return 1
    if report.get("interrupted"):
        return 130
    return 2 if args.ping_rate and not report["all_sent_pings_acked"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
