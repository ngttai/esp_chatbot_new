#!/usr/bin/env python3
"""Serial log monitor and UI remote control for the ESP VoCat board.

One process, ``vocat_ctl.py monitor``, keeps the serial port open and writes
the log file. Every other subcommand talks to that process through a Unix
socket, so the port is opened only once.
"""
import argparse
import base64
import json
import os
import re
import shlex
import signal
import socket
import struct
import sys
import threading
import time
import zlib

DATA_PREFIX = "@rc "
REPLY_RE = re.compile(r"remote_control: #(\d+) (ok|err)(?: (.*?))?\s*(?:\x1b\[0m)?\s*$")
DEFAULT_TIMEOUT_S = 10.0
BAUDRATE = 115200
SHOT_ATTEMPTS = 3


def default_socket_path():
    env = os.environ.get("VOCAT_CTL_SOCKET")
    if env:
        return env
    base = os.environ.get("XDG_RUNTIME_DIR") or "/tmp"
    return os.path.join(base, "vocat-ctl-%d.sock" % os.getuid())


# --------------------------------------------------------------------------
# Wire helpers


def quote_arg(value):
    """Quote one argument for the board's command parser."""
    if value and not re.search(r'[\s"\\]', value):
        return value
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


def build_command(name, args):
    return " ".join([name] + [quote_arg(str(a)) for a in args])


def parse_fields(text):
    """Turn ``word key=value key=value`` into (word, dict)."""
    parts = (text or "").split()
    fields = {}
    head = ""
    for index, part in enumerate(parts):
        if "=" in part:
            key, value = part.split("=", 1)
            fields[key] = value
        elif index == 0:
            head = part
    return head, fields


def rle16_decode(data):
    out = bytearray()
    index = 0
    size = len(data)
    while index < size:
        control = data[index]
        index += 1
        if control < 128:
            count = (control + 1) * 2
            if index + count > size:
                raise ValueError("truncated literal run")
            out += data[index:index + count]
            index += count
        else:
            if index + 2 > size:
                raise ValueError("truncated repeat run")
            out += data[index:index + 2] * (control - 126)
            index += 2
    return bytes(out)


def rle16_encode(pixels):
    """Reference encoder matching the firmware; used by the tests."""
    count = len(pixels) // 2
    px = [pixels[i * 2:i * 2 + 2] for i in range(count)]
    out = bytearray()
    index = 0
    while index < count:
        run = 1
        while index + run < count and run < 129 and px[index + run] == px[index]:
            run += 1
        if run >= 2:
            out.append(run + 126)
            out += px[index]
            index += run
            continue
        literal = bytearray()
        length = 0
        while index + length < count and length < 128:
            at = index + length
            if at + 1 < count and px[at] == px[at + 1]:
                break
            literal += px[at]
            length += 1
        out.append(length - 1)
        out += literal
        index += length
    return bytes(out)


def rgb565_to_rgb888(pixels, big_endian=False):
    out = bytearray(len(pixels) // 2 * 3)
    fmt = ">%dH" if big_endian else "<%dH"
    values = struct.unpack(fmt % (len(pixels) // 2), pixels)
    for index, value in enumerate(values):
        r = (value >> 11) & 0x1F
        g = (value >> 5) & 0x3F
        b = value & 0x1F
        out[index * 3] = (r << 3) | (r >> 2)
        out[index * 3 + 1] = (g << 2) | (g >> 4)
        out[index * 3 + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def encode_png(width, height, rgb):
    def chunk(kind, payload):
        body = kind + payload
        return struct.pack(">I", len(payload)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    stride = width * 3
    raw = bytearray()
    for row in range(height):
        raw.append(0)
        raw += rgb[row * stride:(row + 1) * stride]
    header = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
            chunk(b"IEND", b""))


def decode_shot(data_lines, reply_text):
    """Rebuild the raw RGB565 frame from a shot reply. Returns (width, height, pixels, info)."""
    if not data_lines:
        raise ValueError("no image data received")
    head, header = parse_fields(data_lines[0])
    if head != "shot" or header.get("fmt") not in ("rle565", "rle565be"):
        raise ValueError("unexpected image header: %r" % data_lines[0])
    info_big_endian = header["fmt"] == "rle565be"
    width, height = int(header["w"]), int(header["h"])
    _, info = parse_fields(reply_text)
    encoded = bytearray()
    expected = 0
    for line in data_lines[1:]:
        parts = line.split(" ", 2)
        if len(parts) != 3 or parts[0] != "d":
            raise ValueError("unexpected image line: %r" % line[:40])
        if int(parts[1]) != expected:
            raise ValueError("image line %d is missing" % expected)
        encoded += base64.b64decode(parts[2], validate=True)
        expected += 1
    if expected != int(info.get("lines", -1)):
        raise ValueError("expected %s image lines, got %d" % (info.get("lines"), expected))
    if len(encoded) != int(info.get("bytes", -1)):
        raise ValueError("expected %s image bytes, got %d" % (info.get("bytes"), len(encoded)))
    if (zlib.crc32(bytes(encoded)) & 0xFFFFFFFF) != int(info.get("crc", "0"), 16):
        raise ValueError("image checksum mismatch")
    pixels = rle16_decode(bytes(encoded))
    if len(pixels) != width * height * 2:
        raise ValueError("decoded image has %d bytes, expected %d" % (len(pixels), width * height * 2))
    info["big_endian"] = info_big_endian
    return width, height, pixels, info


# --------------------------------------------------------------------------
# Monitor process


class Pending:
    def __init__(self):
        self.done = threading.Event()
        self.data = []
        self.status = None
        self.text = ""


class Monitor:
    """Reads the serial port, writes the log and routes command replies."""

    def __init__(self, port, log_file, clock=time.strftime):
        self.port = port
        self.log_file = log_file
        self.clock = clock
        self.lock = threading.Lock()
        self.write_lock = threading.Lock()
        self.pending = {}
        self.next_id = 1
        self.buffer = b""

    def feed(self, data):
        self.buffer += data
        while b"\n" in self.buffer:
            raw, self.buffer = self.buffer.split(b"\n", 1)
            self.handle_line(raw.decode("utf-8", "replace").rstrip("\r"))

    def handle_line(self, line):
        if line.startswith(DATA_PREFIX):
            parts = line[len(DATA_PREFIX):].split(" ", 1)
            if parts[0].isdigit():
                with self.lock:
                    request = self.pending.get(int(parts[0]))
                if request is not None:
                    request.data.append(parts[1] if len(parts) > 1 else "")
                return  # Payload lines never reach the log file.
        self.log_file.write(self.clock("%H:%M:%S ") + line + "\n")
        match = REPLY_RE.search(line)
        if match:
            with self.lock:
                request = self.pending.get(int(match.group(1)))
            if request is not None:
                request.status = match.group(2)
                request.text = match.group(3) or ""
                request.done.set()

    def request(self, command, timeout):
        with self.lock:
            request_id = self.next_id
            self.next_id += 1
            request = Pending()
            self.pending[request_id] = request
        try:
            with self.write_lock:
                self.port.write(("%s%d %s\n" % (DATA_PREFIX, request_id, command)).encode("utf-8"))
                self.port.flush()
            if not request.done.wait(timeout):
                return {"ok": False, "error": "timeout", "text": "no reply within %.1f s" % timeout, "data": []}
            return {"ok": request.status == "ok", "text": request.text, "data": request.data}
        finally:
            with self.lock:
                self.pending.pop(request_id, None)


def serve_socket(monitor, path, stop):
    if os.path.exists(path):
        os.unlink(path)
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(path)
    os.chmod(path, 0o600)
    server.listen(4)
    server.settimeout(0.5)

    def handle(connection):
        with connection:
            try:
                payload = b""
                while not payload.endswith(b"\n"):
                    piece = connection.recv(4096)
                    if not piece:
                        return
                    payload += piece
                message = json.loads(payload.decode("utf-8"))
                result = monitor.request(message["command"], float(message.get("timeout", DEFAULT_TIMEOUT_S)))
            except Exception as error:  # Report the failure to the client instead of dropping it.
                result = {"ok": False, "error": "monitor", "text": str(error), "data": []}
            connection.sendall((json.dumps(result) + "\n").encode("utf-8"))

    def loop():
        while not stop.is_set():
            try:
                connection, _ = server.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            threading.Thread(target=handle, args=(connection,), daemon=True).start()
        server.close()
        if os.path.exists(path):
            os.unlink(path)

    thread = threading.Thread(target=loop, daemon=True)
    thread.start()
    return thread


def run_monitor(args):
    import serial  # pyserial; imported here so the other subcommands do not need it.

    port = serial.Serial()
    port.port, port.baudrate, port.timeout = args.port, BAUDRATE, 0.2
    port.dtr = False
    port.rts = False
    port.open()
    stop = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: stop.set())
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    deadline = time.time() + args.seconds if args.seconds else None
    with open(args.log, "w", buffering=1) as log_file:
        monitor = Monitor(port, log_file)
        server = serve_socket(monitor, args.socket, stop)
        try:
            while not stop.is_set() and (deadline is None or time.time() < deadline):
                monitor.feed(port.read(4096))
        finally:
            stop.set()
            server.join(2)
            port.close()
    return 0


# --------------------------------------------------------------------------
# Client side


def send(socket_path, command, timeout):
    if not os.path.exists(socket_path):
        return {"ok": False, "error": "no-monitor", "data": [],
                "text": "no monitor is running (start 'vocat_ctl.py monitor' first)"}
    client = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    client.settimeout(timeout + 5)
    try:
        client.connect(socket_path)
        client.sendall((json.dumps({"command": command, "timeout": timeout}) + "\n").encode("utf-8"))
        payload = b""
        while not payload.endswith(b"\n"):
            piece = client.recv(65536)
            if not piece:
                break
            payload += piece
        return json.loads(payload.decode("utf-8"))
    except (OSError, ValueError) as error:
        return {"ok": False, "error": "socket", "text": str(error), "data": []}
    finally:
        client.close()


def save_shot(result, path):
    width, height, pixels, info = decode_shot(result["data"], result["text"])
    with open(path, "wb") as image:
        image.write(encode_png(width, height, rgb565_to_rgb888(pixels, info["big_endian"])))
    return "%s %dx%d rows=%s" % (path, width, height, info.get("rows", "?"))


def execute(socket_path, name, args, timeout, out=sys.stdout):
    """Run one command. Returns True on success and prints one result line."""
    if name == "shot":
        if len(args) != 1:
            print("shot needs an output file", file=out)
            return False
        error = None
        for _ in range(SHOT_ATTEMPTS):
            result = send(socket_path, "shot", max(timeout, 30.0))
            if not result["ok"]:
                break
            try:
                print("ok " + save_shot(result, args[0]), file=out)
                return True
            except ValueError as failure:  # A damaged transfer is captured again.
                error = failure
        if error is not None:
            print("err %s" % error, file=out)
            return False
    elif name == "tree":
        result = send(socket_path, "tree", timeout)
        if result["ok"]:
            for line in result["data"]:
                parts = line.split(" ", 5)
                if len(parts) >= 5 and parts[0] == "n":
                    print("%4s %4s %4s %4s  %s" % (parts[1], parts[2], parts[3], parts[4],
                                                   parts[5] if len(parts) > 5 else ""), file=out)
    else:
        if name == "wait-screen" and len(args) > 1:
            timeout = max(timeout, float(args[1]) / 1000 + 2)
        result = send(socket_path, build_command(name, args), timeout)
    print(("ok " if result["ok"] else "err ") + result.get("text", ""), file=out)
    return bool(result["ok"])


def run_script(socket_path, script_path, out_dir, timeout):
    """Run a step file: one command per line, plus ``sleep <ms>``. Stops at the first failure."""
    os.makedirs(out_dir, exist_ok=True)
    with open(script_path) as script, open(os.path.join(out_dir, "steps.log"), "w", buffering=1) as steps:
        for number, raw in enumerate(script, 1):
            tokens = shlex.split(raw, comments=True)
            if not tokens:
                continue
            name, args = tokens[0], tokens[1:]
            steps.write("%s step %d: %s\n" % (time.strftime("%H:%M:%S"), number, " ".join(tokens)))
            if name == "sleep":
                time.sleep(float(args[0]) / 1000)
                continue
            if name == "shot":
                args = [os.path.join(out_dir, os.path.basename(args[0]))]

            class Tee:
                def write(self, text):
                    steps.write(text)
                    sys.stdout.write(text)

                def flush(self):
                    sys.stdout.flush()

            if not execute(socket_path, name, args, timeout, out=Tee()):
                steps.write("FAILED at step %d\n" % number)
                return False
    return True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--socket", default=default_socket_path(), help="control socket of the monitor process")
    parser.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT_S, help="seconds to wait for a reply")
    sub = parser.add_subparsers(dest="name", required=True)
    monitor = sub.add_parser("monitor", help="open the serial port, write the log, accept commands")
    monitor.add_argument("--port", default=os.environ.get("VOCAT_CTL_PORT"), help="serial port (by-id path)")
    monitor.add_argument("--log", required=True, help="log file to write")
    monitor.add_argument("--seconds", type=float, default=0, help="stop after this many seconds (0: run until killed)")
    run = sub.add_parser("run", help="run a step file and keep the evidence")
    run.add_argument("script")
    run.add_argument("--out", required=True, help="directory for screenshots and the step log")
    for name, usage in (("ping", ""), ("state", ""), ("wake", ""), ("tree", ""), ("release", ""),
                        ("tap", "X Y [HOLD_MS]"), ("press", "X Y"), ("move", "X Y"),
                        ("swipe", "X1 Y1 X2 Y2 [MS]"), ("wait-screen", "NAME [MS]"),
                        ("tap-label", "TEXT"), ("shot", "FILE.png")):
        command = sub.add_parser(name, help=usage or None)
        command.add_argument("args", nargs="*")
    args = parser.parse_args(argv)

    if args.name == "monitor":
        if not args.port:
            parser.error("monitor needs --port or VOCAT_CTL_PORT")
        return run_monitor(args)
    if args.name == "run":
        return 0 if run_script(args.socket, args.script, args.out, args.timeout) else 1
    return 0 if execute(args.socket, args.name, args.args, args.timeout) else 1


if __name__ == "__main__":
    sys.exit(main())
