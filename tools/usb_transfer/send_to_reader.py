#!/usr/bin/env python3
"""Send files to a Matcha Reader over the USB cable.

On the reader open File Transfer > USB Transfer first, then run:

    send_to_reader.py [--port /dev/ttyACM0] <local files or folders>... <remote dir>

Folders are sent with everything inside them. The remote dir is an absolute
path on the SD card, for example /books. Protocol: docs/usb-transfer.md.
Needs pyserial (pip install pyserial).
"""

import argparse
import os
import struct
import sys
import time
import zlib

try:
    import serial
    from serial.tools import list_ports
except ImportError:  # pragma: no cover - message for users without pyserial
    sys.exit("This tool needs pyserial: pip install pyserial")

PROTOCOL_VERSION = 1
MAGIC = b"MT"
MAX_PAYLOAD = 4 + 4096

HELLO, PUT, DATA, END, MKDIR, LIST, BYE, ABORT = 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08
OK, ERR, ACK, NAK = 0x81, 0x82, 0x83, 0x84

ESPRESSIF_USB_VID = 0x303A


class TransferError(Exception):
    """The reader refused a request; the message says why."""


class LinkError(Exception):
    """The reader stopped answering."""


def encode(frame_type, seq, payload=b""):
    head = struct.pack("<BBH", frame_type, seq, len(payload))
    crc = zlib.crc32(head + payload) & 0xFFFFFFFF
    return MAGIC + head + payload + struct.pack("<I", crc)


class Link:
    """Stop-and-wait request/reply over the serial port. Bytes that are not a
    valid frame (log lines, a garbled reply) are skipped."""

    def __init__(self, port, timeout=2.0, retries=8):
        self.port = port
        self.timeout = timeout
        self.retries = retries
        self.seq = 0
        self.rx = bytearray()

    def _read_frame(self, deadline):
        while time.monotonic() < deadline:
            start = self.rx.find(MAGIC)
            if start < 0:
                del self.rx[: max(0, len(self.rx) - 1)]
            else:
                del self.rx[:start]
                if len(self.rx) >= 6:
                    frame_type, seq, length = struct.unpack_from("<BBH", self.rx, 2)
                    if length > MAX_PAYLOAD:
                        del self.rx[:1]
                        continue
                    total = 6 + length + 4
                    if len(self.rx) >= total:
                        body = bytes(self.rx[2 : 6 + length])
                        (crc,) = struct.unpack_from("<I", self.rx, 6 + length)
                        if zlib.crc32(body) & 0xFFFFFFFF != crc:
                            del self.rx[:1]
                            continue
                        del self.rx[:total]
                        return frame_type, seq, body[4:]
            chunk = self.port.read(max(1, self.port.in_waiting))
            if chunk:
                self.rx.extend(chunk)
        return None

    def request(self, frame_type, payload=b""):
        """Send one request and return (reply type, payload). Repeats it on a
        lost or garbled exchange; the reader answers a repeat without acting twice."""
        self.seq = (self.seq + 1) & 0xFF
        frame = encode(frame_type, self.seq, payload)
        for _ in range(self.retries):
            self.port.write(frame)
            deadline = time.monotonic() + self.timeout
            while True:
                reply = self._read_frame(deadline)
                if reply is None:
                    break  # timed out: send again
                reply_type, seq, body = reply
                if reply_type == NAK:
                    break  # the reader saw a damaged frame: send again
                if seq != self.seq:
                    continue  # a late reply to an earlier attempt
                if reply_type == ERR:
                    code = body[0] if body else 0
                    raise TransferError(f"{body[1:].decode('utf-8', 'replace')} (code {code})")
                return reply_type, body
        raise LinkError("the reader does not answer; is the USB Transfer screen open?")


def human(n):
    for unit in ("B", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return f"{n:.0f} {unit}" if unit == "B" else f"{n:.1f} {unit}"
        n /= 1024
    return str(n)


def remote_join(*parts):
    path = "/".join(p.strip("/") for p in parts if p.strip("/"))
    return "/" + path


class Sender:
    def __init__(self, link, skip_existing=False, quiet=False):
        self.link = link
        self.skip_existing = skip_existing
        self.quiet = quiet
        self.made_dirs = {"/"}
        self.listings = {}
        self.chunk = 4096
        self.sent = self.skipped = self.failed = 0

    def hello(self, attempts=10):
        last = None
        for _ in range(attempts):
            try:
                self.link.retries = 1
                _, body = self.link.request(HELLO, bytes([PROTOCOL_VERSION]))
                break
            except LinkError as error:
                last = error
                self.link.port.reset_input_buffer()
        else:
            raise last
        self.link.retries = 8
        version, chunk = struct.unpack_from("<BH", body)
        self.chunk = min(chunk, 4096)
        return version

    def mkdir(self, path):
        if path in self.made_dirs:
            return
        self.link.request(MKDIR, path.encode("utf-8"))
        self.made_dirs.add(path)

    def remote_sizes(self, folder):
        """Name -> size of the files in a remote folder, from LIST pages."""
        if folder in self.listings:
            return self.listings[folder]
        sizes = {}
        start = 0
        while True:
            try:
                _, body = self.link.request(LIST, struct.pack("<I", start) + folder.encode("utf-8"))
            except TransferError:
                break  # no such folder yet
            more, at = body[0], 1
            while at < len(body):
                is_dir, size, name_len = struct.unpack_from("<BIB", body, at)
                name = body[at + 6 : at + 6 + name_len].decode("utf-8", "replace")
                if not is_dir:
                    sizes[name] = size
                at += 6 + name_len
                start += 1
            if not more:
                break
        self.listings[folder] = sizes
        return sizes

    def progress(self, name, done, size, started, final=False):
        if self.quiet:
            return
        elapsed = max(time.monotonic() - started, 1e-6)
        percent = 100 if size == 0 else done * 100 // size
        line = f"\r  {name}  {percent:3d}%  {human(done)}/{human(size)}  {human(done / elapsed)}/s"
        sys.stdout.write(line + ("\n" if final else ""))
        sys.stdout.flush()

    def send_file(self, local, remote):
        folder, name = remote.rsplit("/", 1)
        folder = folder or "/"
        size = os.path.getsize(local)
        if size > 0xFFFFFFFF:
            raise TransferError("file is larger than 4 GB")
        if self.skip_existing and self.remote_sizes(folder).get(name) == size:
            if not self.quiet:
                print(f"  {remote}  already there, skipped")
            self.skipped += 1
            return
        self.mkdir(folder)
        self.link.request(PUT, struct.pack("<I", size) + remote.encode("utf-8"))
        crc = 0
        offset = 0
        started = time.monotonic()
        last_shown = 0.0
        with open(local, "rb") as f:
            while offset < size:
                f.seek(offset)
                data = f.read(self.chunk)
                reply_type, body = self.link.request(DATA, struct.pack("<I", offset) + data)
                (next_offset,) = struct.unpack_from("<I", body)
                if next_offset == offset + len(data):
                    crc = zlib.crc32(data, crc)
                elif next_offset != offset:
                    # The reader is somewhere else (a lost reply): restart the checksum there.
                    f.seek(0)
                    crc = zlib.crc32(f.read(next_offset)) if next_offset else 0
                offset = next_offset
                now = time.monotonic()
                if now - last_shown > 0.2:
                    self.progress(remote, offset, size, started)
                    last_shown = now
        self.link.request(END, struct.pack("<I", crc & 0xFFFFFFFF))
        self.progress(remote, size, size, started, final=True)
        self.sent += 1

    def send(self, sources, remote_dir):
        for source in sources:
            source = os.path.abspath(source)
            if os.path.isdir(source):
                base = os.path.basename(source.rstrip(os.sep))
                for dirpath, dirnames, filenames in os.walk(source):
                    dirnames.sort()
                    rel = os.path.relpath(dirpath, source)
                    rel_parts = [] if rel == "." else rel.split(os.sep)
                    for filename in sorted(filenames):
                        self.send_one(
                            os.path.join(dirpath, filename), remote_join(remote_dir, base, *rel_parts, filename)
                        )
            elif os.path.isfile(source):
                self.send_one(source, remote_join(remote_dir, os.path.basename(source)))
            else:
                print(f"  {source}: not found", file=sys.stderr)
                self.failed += 1

    def send_one(self, local, remote):
        try:
            self.send_file(local, remote)
        except TransferError as error:
            if not self.quiet:
                sys.stdout.write("\n")
            print(f"  {remote}: {error}", file=sys.stderr)
            self.failed += 1


def default_port():
    ports = list(list_ports.comports())
    for p in ports:
        if p.vid == ESPRESSIF_USB_VID:
            return p.device
    if sys.platform.startswith("linux"):
        return "/dev/ttyACM0"
    if ports:
        return ports[0].device
    sys.exit("No serial port found. Connect the reader and pass --port.")


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Send files to a Matcha Reader over the USB cable (File Transfer > USB Transfer on the reader)."
    )
    parser.add_argument("--port", help="serial port (default: the first Espressif USB device, or /dev/ttyACM0)")
    parser.add_argument(
        "--skip-existing",
        action="store_true",
        help="skip files that are already on the card with the same size (resume an interrupted run)",
    )
    parser.add_argument("--timeout", type=float, default=2.0, help="seconds to wait for each reply (default 2)")
    parser.add_argument("--quiet", action="store_true", help="print errors only")
    parser.add_argument("paths", nargs="+", metavar="PATH", help="local files or folders, then the remote folder")
    args = parser.parse_args(argv)
    if len(args.paths) < 2:
        parser.error("give at least one local file or folder and the remote folder")
    *sources, remote_dir = args.paths
    if not remote_dir.startswith("/"):
        parser.error("the remote folder must be an absolute path on the card, for example /books")

    port_name = args.port or default_port()
    try:
        port = serial.Serial(port_name, 115200, timeout=0.05, write_timeout=5)
    except serial.SerialException as error:
        hint = ""
        if sys.platform.startswith("linux") and "ermission" in str(error):
            hint = "\nOn Linux, add yourself to the dialout group (sudo usermod -aG dialout $USER) and log in again."
        sys.exit(f"Cannot open {port_name}: {error}{hint}")

    link = Link(port, timeout=args.timeout)
    sender = Sender(link, skip_existing=args.skip_existing, quiet=args.quiet)
    started = time.monotonic()
    try:
        sender.hello()
        sender.send(sources, remote_join(remote_dir))
        link.request(BYE)
    except KeyboardInterrupt:
        try:
            link.retries = 1
            link.request(ABORT)
            link.request(BYE)
        except (LinkError, TransferError):
            pass
        print("\nStopped. Run again with --skip-existing to continue.", file=sys.stderr)
        return 130
    except (LinkError, TransferError) as error:
        print(f"\n{error}", file=sys.stderr)
        return 1
    finally:
        port.close()
    if not args.quiet:
        print(
            f"Sent {sender.sent}, skipped {sender.skipped}, failed {sender.failed} "
            f"in {time.monotonic() - started:.1f} s"
        )
    return 1 if sender.failed else 0


if __name__ == "__main__":
    sys.exit(main())
