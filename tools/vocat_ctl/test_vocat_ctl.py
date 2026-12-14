#!/usr/bin/env python3
"""Tests for vocat_ctl.py that need no board: run with ``python3 test_vocat_ctl.py``."""
import base64
import io
import os
import random
import struct
import tempfile
import threading
import unittest
import zlib

import vocat_ctl


def make_shot_lines(width, height, pixels, request_id=7, drop=None, line_bytes=192, fmt="rle565be"):
    """Serial lines the firmware would print for one capture."""
    encoded = vocat_ctl.rle16_encode(pixels)
    lines = ["@rc %d shot w=%d h=%d fmt=%s" % (request_id, width, height, fmt)]
    count = 0
    for offset in range(0, len(encoded), line_bytes):
        if drop != count:
            piece = base64.b64encode(encoded[offset:offset + line_bytes]).decode()
            lines.append("@rc %d d %d %s" % (request_id, count, piece))
        count += 1
    reply = "shot lines=%d bytes=%d crc=%08x rows=%d/%d" % (
        count, len(encoded), zlib.crc32(encoded) & 0xFFFFFFFF, height, height)
    return lines, reply


class FakePort:
    """Stands in for the serial port: answers each written command through a callback."""

    def __init__(self, responder):
        self.responder = responder
        self.monitor = None
        self.written = []

    def write(self, data):
        self.written.append(data.decode())
        for line in self.responder(data.decode().strip()):
            self.monitor.feed((line + "\r\n").encode())

    def flush(self):
        pass


def make_monitor(responder):
    log = io.StringIO()
    port = FakePort(responder)
    monitor = vocat_ctl.Monitor(port, log, clock=lambda fmt: "00:00:00 ")
    port.monitor = monitor
    return monitor, log, port


class WireTest(unittest.TestCase):
    def test_quote_arg(self):
        self.assertEqual(vocat_ctl.quote_arg("180"), "180")
        self.assertEqual(vocat_ctl.quote_arg("Run all tests"), '"Run all tests"')
        self.assertEqual(vocat_ctl.quote_arg('a"b\\'), '"a\\"b\\\\"')
        self.assertEqual(vocat_ctl.quote_arg(""), '""')
        self.assertEqual(vocat_ctl.build_command("tap", [10, 20]), "tap 10 20")

    def test_rle_round_trip(self):
        rng = random.Random(1)
        cases = [b"", b"\x01\x02", b"\x01\x02" * 2, b"\x01\x02" * 129, b"\x01\x02" * 130, b"\x01\x02" * 1000,
                 bytes(rng.randrange(256) for _ in range(2 * 700)),
                 b"".join(struct.pack("<H", i) for i in range(128)),
                 b"".join(struct.pack("<H", i) for i in range(129)),
                 b"\xaa\xbb" * 5 + b"\x01\x02\x03\x04" + b"\xcc\xdd" * 300 + b"\x09\x08"]
        for pixels in cases:
            self.assertEqual(vocat_ctl.rle16_decode(vocat_ctl.rle16_encode(pixels)), pixels)

    def test_rle_rejects_truncated_input(self):
        with self.assertRaises(ValueError):
            vocat_ctl.rle16_decode(b"\x01\x00\x00")
        with self.assertRaises(ValueError):
            vocat_ctl.rle16_decode(b"\x80\x00")

    def test_rgb565_conversion(self):
        pixels = struct.pack("<3H", 0xF800, 0x07E0, 0x001F)
        self.assertEqual(vocat_ctl.rgb565_to_rgb888(pixels), bytes([255, 0, 0, 0, 255, 0, 0, 0, 255]))
        swapped = struct.pack(">3H", 0xF800, 0x07E0, 0x001F)
        self.assertEqual(vocat_ctl.rgb565_to_rgb888(swapped, big_endian=True),
                         bytes([255, 0, 0, 0, 255, 0, 0, 0, 255]))

    def test_png_is_well_formed(self):
        png = vocat_ctl.encode_png(2, 1, bytes([255, 0, 0, 0, 0, 255]))
        self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertEqual(struct.unpack(">II", png[16:24]), (2, 1))
        idat = png.index(b"IDAT")
        length = struct.unpack(">I", png[idat - 4:idat])[0]
        self.assertEqual(zlib.decompress(png[idat + 4:idat + 4 + length]), bytes([0, 255, 0, 0, 0, 0, 255]))


class ShotTest(unittest.TestCase):
    def setUp(self):
        rng = random.Random(2)
        self.width, self.height = 24, 16
        self.pixels = b"\x10\x20" * 200 + bytes(rng.randrange(256) for _ in range(2 * (24 * 16 - 200)))

    def decode(self, lines, reply):
        return vocat_ctl.decode_shot([line.split(" ", 2)[2] for line in lines], reply)

    def test_decodes_complete_capture(self):
        lines, reply = make_shot_lines(self.width, self.height, self.pixels, line_bytes=48)
        width, height, pixels, info = self.decode(lines, reply)
        self.assertEqual((width, height, pixels), (self.width, self.height, self.pixels))
        self.assertEqual(info["rows"], "16/16")
        self.assertTrue(info["big_endian"])
        lines, reply = make_shot_lines(self.width, self.height, self.pixels, fmt="rle565")
        self.assertFalse(self.decode(lines, reply)[3]["big_endian"])
        lines, reply = make_shot_lines(self.width, self.height, self.pixels, fmt="jpeg")
        with self.assertRaisesRegex(ValueError, "unexpected image header"):
            self.decode(lines, reply)

    def test_missing_line_is_an_error(self):
        lines, reply = make_shot_lines(self.width, self.height, self.pixels, drop=1, line_bytes=48)
        with self.assertRaisesRegex(ValueError, "line 1 is missing"):
            self.decode(lines, reply)

    def test_corrupt_data_is_an_error(self):
        lines, reply = make_shot_lines(self.width, self.height, self.pixels, line_bytes=48)
        head, seq, payload = lines[2].rsplit(" ", 2)
        raw = bytearray(base64.b64decode(payload))
        raw[0] ^= 0xFF
        lines[2] = "%s %s %s" % (head, seq, base64.b64encode(bytes(raw)).decode())
        with self.assertRaisesRegex(ValueError, "checksum"):
            self.decode(lines, reply)

    def test_empty_capture_is_an_error(self):
        with self.assertRaises(ValueError):
            vocat_ctl.decode_shot([], "shot lines=0 bytes=0 crc=00000000 rows=0/16")


class MonitorTest(unittest.TestCase):
    def test_log_lines_keep_their_format(self):
        monitor, log, _ = make_monitor(lambda command: [])
        monitor.feed(b"I (10) app: first\r\nI (20) app: sec")
        monitor.feed(b"ond\r\n")
        self.assertEqual(log.getvalue(), "00:00:00 I (10) app: first\n00:00:00 I (20) app: second\n")

    def test_reply_is_matched_and_logged(self):
        def responder(command):
            request_id = command.split()[1]
            return ["I (5) other: noise", "I (6) remote_control: #%s ok ping version=1.4.0" % request_id]

        monitor, log, port = make_monitor(responder)
        result = monitor.request("ping", 1)
        self.assertEqual(result, {"ok": True, "text": "ping version=1.4.0", "data": []})
        self.assertEqual(port.written, ["@rc 1 ping\n"])
        self.assertIn("remote_control: #1 ok ping", log.getvalue())
        self.assertIn("other: noise", log.getvalue())

    def test_error_reply_and_colour_suffix(self):
        monitor, _, _ = make_monitor(
            lambda command: ["\x1b[0;32mI (6) remote_control: #1 err label-not-found\x1b[0m"])
        result = monitor.request('tap-label "Nope"', 1)
        self.assertFalse(result["ok"])
        self.assertEqual(result["text"], "label-not-found")

    def test_timeout_when_board_is_silent(self):
        monitor, _, _ = make_monitor(lambda command: [])
        result = monitor.request("ping", 0.05)
        self.assertEqual(result["error"], "timeout")
        self.assertEqual(monitor.pending, {})

    def test_payload_lines_stay_out_of_the_log(self):
        pixels = b"\x12\x34" * (8 * 4)

        def responder(command):
            request_id = int(command.split()[1])
            lines, reply = make_shot_lines(8, 4, pixels, request_id=request_id, line_bytes=6)
            # A log line in the middle of the payload must not disturb the image.
            lines.insert(2, "W (7) wifi: unrelated line")
            return lines + ["I (9) remote_control: #%d ok %s" % (request_id, reply)]

        monitor, log, _ = make_monitor(responder)
        result = monitor.request("shot", 1)
        self.assertTrue(result["ok"])
        self.assertEqual(vocat_ctl.decode_shot(result["data"], result["text"])[2], pixels)
        self.assertNotIn("@rc", log.getvalue())
        self.assertIn("wifi: unrelated line", log.getvalue())

    def test_stray_payload_for_unknown_request_is_dropped(self):
        monitor, log, _ = make_monitor(lambda command: [])
        monitor.feed(b"@rc 99 d 0 AAAA\r\n")
        self.assertEqual(log.getvalue(), "")


class SocketTest(unittest.TestCase):
    def test_client_round_trip_through_socket(self):
        pixels = b"\x00\xf8" * (6 * 2)

        def responder(command):
            request_id = int(command.split()[1])
            name = command.split()[2]
            if name == "shot":
                lines, reply = make_shot_lines(6, 2, pixels, request_id=request_id)
                return lines + ["I (1) remote_control: #%d ok %s" % (request_id, reply)]
            if name == "tree":
                return ["@rc %d n 180 60 120 40 Run all tests" % request_id,
                        "I (1) remote_control: #%d ok tree nodes=1" % request_id]
            return ["I (1) remote_control: #%d ok %s" % (request_id, command.split(" ", 2)[2])]

        monitor, _, port = make_monitor(responder)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "ctl.sock")
            stop = threading.Event()
            thread = vocat_ctl.serve_socket(monitor, path, stop)
            try:
                out = io.StringIO()
                self.assertTrue(vocat_ctl.execute(path, "tap-label", ["Run all tests"], 1, out=out))
                self.assertEqual(port.written[-1], '@rc 1 tap-label "Run all tests"\n')
                out = io.StringIO()
                self.assertTrue(vocat_ctl.execute(path, "tree", [], 1, out=out))
                self.assertIn("Run all tests", out.getvalue())
                image = os.path.join(folder, "shot.png")
                self.assertTrue(vocat_ctl.execute(path, "shot", [image], 1, out=io.StringIO()))
                with open(image, "rb") as handle:
                    self.assertTrue(handle.read().startswith(b"\x89PNG"))
                script = os.path.join(folder, "steps.txt")
                with open(script, "w") as handle:
                    handle.write("# comment\nping\nsleep 1\nshot home.png\ntap 10 20\n")
                evidence = os.path.join(folder, "evidence")
                self.assertTrue(vocat_ctl.run_script(path, script, evidence, 1))
                self.assertTrue(os.path.exists(os.path.join(evidence, "home.png")))
                with open(os.path.join(evidence, "steps.log")) as handle:
                    self.assertIn("step 5: tap 10 20", handle.read())
            finally:
                stop.set()
                thread.join(2)

    def test_damaged_capture_is_taken_again(self):
        pixels = b"".join(struct.pack("<H", value) for value in range(6 * 2))
        attempts = []

        def responder(command):
            request_id = int(command.split()[1])
            attempts.append(request_id)
            lines, reply = make_shot_lines(6, 2, pixels, request_id=request_id, line_bytes=3,
                                           drop=1 if len(attempts) == 1 else None)
            return lines + ["I (1) remote_control: #%d ok %s" % (request_id, reply)]

        monitor, _, _ = make_monitor(responder)
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "ctl.sock")
            stop = threading.Event()
            thread = vocat_ctl.serve_socket(monitor, path, stop)
            try:
                out = io.StringIO()
                self.assertTrue(vocat_ctl.execute(path, "shot", [os.path.join(folder, "a.png")], 1, out=out))
                self.assertEqual(len(attempts), 2)
                self.assertEqual(out.getvalue().count("\n"), 1)
            finally:
                stop.set()
                thread.join(2)

    def test_command_without_monitor_fails_cleanly(self):
        out = io.StringIO()
        self.assertFalse(vocat_ctl.execute("/nonexistent/ctl.sock", "ping", [], 1, out=out))
        self.assertIn("no monitor is running", out.getvalue())


if __name__ == "__main__":
    unittest.main()
