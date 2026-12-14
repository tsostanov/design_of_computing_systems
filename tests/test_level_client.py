import json
from pathlib import Path
import tempfile
import unittest
from client.protocol import Frame, LineDecoder, OledFps, parse_frame
from client.transport import SerialLink


class ProtocolTests(unittest.TestCase):
    def test_oled_fps_uses_board_time_and_completed_frames(self):
        rate = OledFps()
        self.assertIsNone(rate.update("OLED 1000 25"))
        self.assertEqual(rate.update("OLED 2000 50"), 25.0)
        self.assertEqual(rate.update("OLED 4000 90"), 20.0)
        self.assertEqual(rate.update("OLED 5000 90"), 0.0)
        self.assertIsNone(rate.update("OLED 100 2"))  # board reboot
        self.assertEqual(rate.update("OLED 1100 27"), 25.0)
        rate.reset()
        self.assertIsNone(rate.update("OLED 2100 52"))

    def test_oled_fps_wraparound_and_invalid_messages(self):
        rate = OledFps()
        rate.update(f"OLED {0xFFFFFFFF-499} {0xFFFFFFFF-9}")
        self.assertEqual(rate.update("OLED 500 15"), 25.0)
        for line in ("OLED 1", "OLED -1 0", "OLED 0 -1", "OLED 0 4294967296"):
            with self.subTest(line=line), self.assertRaises(ValueError):
                rate.update(line)

    def test_exact_firmware_data(self):
        self.assertEqual(parse_frame("DATA 0 0 ARROW 1000 0 0 -18 0 1 1"),
                         Frame(0, 0, "ARROW", (1000, 0, 0), -18, 0, True, True))

    def test_bad_frames(self):
        for line in ("DATA 0", "DATA 1 0 BAD 0 0 1000 18 0 1 1",
                     "DATA 1 0 HORIZ 0 0 1000 19 0 1 1",
                     "DATA 1 0 HORIZ 0 0 1000 18 0 2 1",
                     "DATA -1 0 HORIZ 0 0 1000 18 0 1 1",
                     "DATA 1 0 HORIZ 0 0 99999 18 0 1 1"):
            with self.subTest(line=line), self.assertRaises(ValueError):
                parse_frame(line)

    def test_fragmentation_crlf(self):
        decoder = LineDecoder()
        self.assertEqual(decoder.feed(b"PO"), [])
        self.assertEqual(decoder.feed(b"NG\r\nOK\n"), ["PONG", "OK"])

    def test_resynchronizes_after_overlong_and_non_ascii(self):
        decoder = LineDecoder(8)
        self.assertEqual(decoder.feed(b"x" * 10000 + b"\nPING\n"), ["PING"])
        self.assertEqual(decoder.feed(b"MO\xffDE\nGET\n"), ["GET"])
        self.assertEqual(decoder.buffer, b"")


class FakeSerial:
    def __init__(self, *args, **kwargs):
        self.written = bytearray()
        self.received = bytearray(b"PONG LEVEL3 1 LSM9DS0\r\n")
        self.closed = False
        self.limit = 2
        self.options = kwargs

    @property
    def in_waiting(self):
        return len(self.received)

    def write(self, data):
        count = min(self.limit, len(data))
        self.written.extend(data[:count])
        return count

    def read(self, count):
        result = bytes(self.received[:count])
        del self.received[:count]
        return result

    def close(self):
        self.closed = True


class TransportTests(unittest.TestCase):
    def test_partial_writes_and_log_has_every_actual_byte(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "uart.jsonl"
            link = SerialLink("COM99", path, factory=FakeSerial)
            link.send("PING")
            self.assertEqual(link.poll(), b"PONG LEVEL3 1 LSM9DS0\r\n")
            while link.pending:
                link.poll()
            self.assertEqual(link.serial.written, b"PING\n")
            self.assertEqual(link.serial.options["timeout"], 0)
            self.assertEqual(link.serial.options["write_timeout"], 0)
            link.close()
            records = [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]
            self.assertTrue(all(record["time"] for record in records))
            tx = b"".join(bytes.fromhex(r["hex"]) for r in records if r["direction"] == "TX")
            rx = b"".join(bytes.fromhex(r["hex"]) for r in records if r["direction"] == "RX")
            self.assertEqual(tx, b"PING\n")
            self.assertEqual(rx, b"PONG LEVEL3 1 LSM9DS0\r\n")

    def test_zero_write_keeps_pending_and_capacity_is_bounded(self):
        with tempfile.TemporaryDirectory() as directory:
            link = SerialLink("COM99", Path(directory)/"log", factory=FakeSerial)
            link.serial.limit = 0
            link.send("PING")
            link.poll()
            self.assertEqual(link.pending, b"PING\n")
            with self.assertRaises(BufferError):
                link.send("X" * 4096)
            link.close()


class GuiTests(unittest.TestCase):
    def setUp(self):
        import tkinter as tk
        from client.gui import LevelWindow
        try:
            self.root = tk.Tk()
        except tk.TclError:
            self.skipTest("Tk display unavailable")
        self.root.withdraw()
        class Link:
            def __init__(self): self.commands = []
            def send(self, command): self.commands.append(command)
            def poll(self): return b""
            def close(self): pass
        self.link = Link()
        self.window = LevelWindow(self.root, self.link)

    def tearDown(self):
        self.window.close()

    def test_ping_and_mode_require_board_confirmation(self):
        self.assertEqual(self.link.commands, ["PING"])
        self.window.set_mode("ARROW")
        self.assertEqual(self.link.commands, ["PING"])
        self.window.handle("PONG LEVEL3 1 LSM9DS0", 1.0)
        self.assertEqual(self.link.commands[-1], "GET")
        self.window.set_mode("ARROW")
        self.assertEqual(self.link.commands[-1], "MODE ARROW")
        self.assertIsNone(self.window.last_frame)
        self.window.handle("OK MODE ARROW", 1.1)
        self.assertIsNone(self.window.pending_mode)
        self.window.handle("DATA 1 100 ARROW 0 1000 0 0 18 1 1", 1.2)
        self.root.update_idletasks()
        self.assertEqual(self.window.last_frame.mode, "ARROW")
        self.assertIn("+1.000", self.window.axes[1].get())

    def test_sensor_error_does_not_show_stale_values(self):
        self.window.handle("DATA 1 100 HORIZ 0 0 0 0 0 0 1", 1.0)
        self.assertEqual(self.window.axes[0].get(), "X: —")

    def test_oled_fps_is_independent_of_uart_frame_rate(self):
        self.window.handle("OLED 1000 25", 1.0)
        self.window.handle("DATA 10 1000 HORIZ 0 0 1000 18 0 1 1", 1.0)
        self.window.handle("OLED 2000 50", 2.0)
        self.assertIn("25.0", self.window.fps_text.get())
        self.assertIn("≥20: выполнено", self.window.fps_text.get())
        self.assertIn("Кадры OLED: 25 → 50", self.window.fps_math.get())
        self.assertIn("FPS = 25 × 1000 / 1000 = 25.0", self.window.fps_math.get())
        self.window.handle("OLED 3000 65", 3.0)
        self.assertIn("15.0", self.window.fps_text.get())
        self.assertIn("не выполнено", self.window.fps_text.get())
        self.assertIn("Кадры OLED: 50 → 65", self.window.fps_math.get())
        self.assertIn("FPS = 15 × 1000 / 1000 = 15.0", self.window.fps_math.get())


if __name__ == "__main__":
    unittest.main()
