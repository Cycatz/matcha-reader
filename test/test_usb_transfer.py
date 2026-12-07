"""End-to-end check of USB Transfer without a device.

Builds test/usb_transfer/host_device.cpp (the firmware's protocol Session with a folder as the
SD card), connects it to tools/usb_transfer/send_to_reader.py through a pseudo-terminal, and
checks the files that arrive, including runs with corrupted bytes and log noise on the line.

Run with python3 test/test_usb_transfer.py (needs a host C++ compiler and pyserial).
"""

import os
import pty
import random
import subprocess
import sys
import tempfile
import tty
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "usb_transfer"))
import send_to_reader  # noqa: E402


def build(out_dir):
    exe = Path(out_dir) / "host_device"
    subprocess.run(
        [
            os.environ.get("CXX", "c++"),
            "-std=c++20",
            "-O1",
            "-Wall",
            "-Wextra",
            "-I",
            str(ROOT / "src" / "network"),
            "-I",
            str(ROOT / "lib" / "FsHelpers"),
            str(ROOT / "test" / "usb_transfer" / "host_device.cpp"),
            str(ROOT / "src" / "network" / "UsbTransferProtocol.cpp"),
            "-o",
            str(exe),
        ],
        check=True,
    )
    return exe


class Device:
    def __init__(self, exe, card, corrupt_every=0, noise_every=0):
        self.master, slave = pty.openpty()
        tty.setraw(slave)
        tty.setraw(self.master)
        self.port = os.ttyname(slave)
        self.slave = slave
        self.log = tempfile.TemporaryFile()
        self.proc = subprocess.Popen(
            [str(exe), str(self.master), str(card), str(corrupt_every), str(noise_every)],
            pass_fds=[self.master],
            stderr=self.log,
        )

    def stop(self):
        self.proc.kill()
        self.proc.wait()
        os.close(self.master)
        os.close(self.slave)
        self.log.seek(0)
        return self.log.read().decode()


def run_tool(device, *args):
    return send_to_reader.main(["--port", device.port, "--quiet", "--timeout", "0.5", *args])


def make_tree(base):
    rng = random.Random(7)
    files = {
        "a.epub": rng.randbytes(10_000),
        "empty.txt": b"",
        "exact.bin": rng.randbytes(4096 * 3),
        "series/vol 1.epub": rng.randbytes(70_001),
        "series/deep/notes.txt": "日本語のメモ\n".encode(),
    }
    for rel, data in files.items():
        path = Path(base) / "src" / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    return files


def check(card, files, prefix):
    for rel, data in files.items():
        got = (Path(card) / prefix / rel).read_bytes()
        assert got == data, f"{rel}: {len(got)} bytes, expected {len(data)}"
    leftovers = list(Path(card).rglob("*.part"))
    assert not leftovers, leftovers


def main():
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        files = make_tree(tmp)
        src = Path(tmp) / "src"
        single = src / "a.epub"

        # Clean line: a folder and a single file.
        card = Path(tmp) / "card1"
        card.mkdir()
        dev = Device(exe, card)
        try:
            assert run_tool(dev, str(src), str(single), "/books") == 0
        finally:
            log = dev.stop()
        check(card, files, "books/src")
        assert (card / "books" / "a.epub").read_bytes() == files["a.epub"]
        assert "WRITTEN /books/src/series/vol 1.epub" in log, log

        # Corrupted bytes and log noise on the line: retries must still deliver every byte.
        card = Path(tmp) / "card2"
        card.mkdir()
        dev = Device(exe, card, corrupt_every=10007, noise_every=3)
        try:
            assert run_tool(dev, str(src), "/books") == 0
        finally:
            log = dev.stop()
        check(card, files, "books/src")
        assert log.count("BADFRAME") >= 5, log

        # Overwrite, and resume: --skip-existing skips files of the same size.
        (card / "books" / "src" / "a.epub").write_bytes(b"short")
        dev = Device(exe, card)
        try:
            assert run_tool(dev, "--skip-existing", str(src), "/books") == 0
        finally:
            log = dev.stop()
        check(card, files, "books/src")
        written = [line for line in log.splitlines() if line.startswith("WRITTEN")]
        assert written == ["WRITTEN /books/src/a.epub"], written

        # Protected and invalid targets are refused; the tool reports a failure.
        dev = Device(exe, card)
        try:
            assert run_tool(dev, str(single), "/.crosspoint/wifi.json") == 1
            assert run_tool(dev, str(single), "/System Volume Information") == 1
        finally:
            dev.stop()
        assert not (card / ".crosspoint").exists()

        # Font uploads are reported like any file, so the firmware can refresh its font list.
        font = src / "Noto-Regular.cpfont"
        font.write_bytes(b"CPFONT" + bytes(100))
        dev = Device(exe, card)
        try:
            assert run_tool(dev, str(font), "/fonts/Noto") == 0
        finally:
            log = dev.stop()
        assert "WRITTEN /fonts/Noto/Noto-Regular.cpfont" in log, log

    print("PASS: USB Transfer loopback (clean, corrupted+noisy line, resume, protected paths, fonts)")


if __name__ == "__main__":
    main()
