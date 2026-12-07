# USB Transfer protocol

**File Transfer → USB Transfer** receives files over the USB cable. The X3 and X4 (ESP32-C3) have
only the chip's USB Serial/JTAG port, which the computer sees as a serial port (`/dev/ttyACM0` on
Linux). The firmware speaks a small framed protocol on that port while the screen is open. The
host side is [`tools/usb_transfer/send_to_reader.py`](../tools/usb_transfer/send_to_reader.py).

The screen is offered on boards whose USB port is the chip's native serial port and that have no
**USB Drive** mode. Boards with USB Drive (X4 Pro, X4 Classic, Paper Mono) use that instead; Sticky's USB-C port
is a UART bridge and is left out.

## While the screen is open

- `HalUsbSerial` (`lib/Logging/HalUsbSerial.h`) owns the port. Log lines do not go to the serial
  port; the RTC log ring buffer still keeps them. `main.cpp` stops reading `CMD:` lines from the
  port too. `MATCHA_CAP_USB_TRANSFER` in the same header says which boards offer the screen.
- Received bytes are read straight from the chip's 64-byte USB receive FIFO. The core's receive
  interrupt and its byte queue are off meanwhile. While the FIFO is full, the USB hardware answers
  the host's next packet with NAK and the host sends it again later, so no byte is lost even while
  the render task holds the CPU. This needs no buffer beyond one frame, because the host waits for
  each reply before it sends the next frame. On exit, leftover bytes are discarded and the
  interrupt is turned on again.
- Within 2 minutes of the last byte from the host, the reader stays awake and the main loop runs
  without its usual delay. After that, the normal loop delay and auto-sleep apply again.
- **Back**, or going to sleep, leaves the screen. A file that is not complete is deleted (its
  `.part` file). The host tool then gets no replies: it repeats each request 8 times (2 s each by
  default), then stops with an error. Open **USB Transfer** again and resend with
  `--skip-existing`.

Some SDK code still prints to the port directly (the display driver's "Wait complete" lines).
Both sides therefore skip any bytes that are not a valid frame.

## Frames

Every message in both directions is one frame. Numbers are little-endian.

| Offset | Size | Field |
| --- | --- | --- |
| 0 | 2 | Magic `M` `T` (0x4D 0x54) |
| 2 | 1 | Type |
| 3 | 1 | Sequence number |
| 4 | 2 | Payload length N (at most 4100) |
| 6 | N | Payload |
| 6+N | 4 | CRC-32 (IEEE, as zlib's `crc32`) of bytes 2 to 6+N-1 |

A receiver looks for the magic and drops everything before it. A frame with a bad CRC or a length
over 4100 is dropped; the device answers it with `NAK`. If a frame stops arriving for 500 ms, the
device drops what it has of it.

The host sends one request and waits for its reply before it sends the next one. Each new request
takes the next sequence number (0 to 255, then 0 again). A reply carries the sequence number of its
request. The host ignores replies with another number. When no reply comes within the timeout
(2 s by default), or a `NAK` comes, the host sends the same frame again with the same number. If
the device sees the same type and number twice in a row, it sends its last reply again and does not
act twice. `DATA` and `LIST` are not cached this way: `DATA` is matched by offset, and `LIST` only
reads.

## Requests (host to device)

| Type | Name | Payload | Reply |
| --- | --- | --- | --- |
| 0x01 | `HELLO` | version (u8, now 1) | `OK`: version (u8), largest chunk (u16, 4096) |
| 0x02 | `PUT` | file size (u32), path | `OK` |
| 0x03 | `DATA` | offset (u32), up to 4096 file bytes | `ACK` |
| 0x04 | `END` | CRC-32 of the whole file (u32) | `OK` |
| 0x05 | `MKDIR` | path | `OK` |
| 0x06 | `LIST` | first entry (u32), path | `OK`: one page of entries |
| 0x07 | `BYE` | none | `OK` |
| 0x08 | `ABORT` | none | `OK` |

Paths are UTF-8 without a terminator, at most 255 bytes, and absolute on the SD card, e.g.
`/books/Dune.epub`.

- `HELLO` starts a session and drops any file that is not complete.
- `PUT` opens `<path>.part` for writing. The folder must exist; the host sends `MKDIR` first.
  `MKDIR` creates missing parent folders too and succeeds if the folder is already there.
- `DATA` writes the bytes at `offset`. The offset must equal the bytes written so far. The `ACK`
  payload is the number of bytes written so far (u32). If the offset is lower (the host lost an
  `ACK`), the device does not write and just sends the `ACK` again. If it is higher, the device
  sends `NAK` with the offset it wants.
- `END` checks that all announced bytes came and that the CRC matches. Then it closes the file and
  moves `<path>.part` over `<path>`, replacing an older file. After it sends `OK`, the device does
  what a web upload does: it drops the book's cache, marks the Library index for a rebuild, and for a path
  under `/fonts/` marks the font list for a rescan, so new fonts appear like a web font upload.
- `LIST` returns the entries of a folder, starting at the given entry. Payload: a "more" flag (u8,
  1 when another page follows), then entries of: is-folder (u8), size (u32, 0 for folders), name
  length (u8), name. A page holds at most 1024 bytes of entries. The host asks again from the next
  entry while "more" is 1. `System Volume Information` and `XTCache` are not listed (in any
  letter case).
- `ABORT` drops the open file. `BYE` ends the session: the screen says **Transfer complete**.

## Replies (device to host)

| Type | Name | Payload |
| --- | --- | --- |
| 0x81 | `OK` | depends on the request |
| 0x82 | `ERR` | error code (u8), then an English message |
| 0x83 | `ACK` | bytes written so far (u32) |
| 0x84 | `NAK` | bytes written so far (u32); sequence number 0 |

Error codes: 1 bad request, 2 invalid path, 3 protected path, 4 SD card error, 5 no such file or
folder, 6 size mismatch, 7 checksum mismatch, 8 unsupported version. After an `ERR` in `DATA` or
`END`, the device has already deleted the `.part` file; the host goes on with the next file.

## Paths the device refuses

- Not absolute, a `.` or `..` segment, an empty segment (`//`), a trailing `/`, a backslash or a
  control character: error 2.
- A segment named `System Volume Information` or `XTCache` (in any letter case), or a credential store that the web file
  manager also refuses (`/.crosspoint/wifi.json`, `opds.json`, `koreader.json`, `ai.json`, also by
  their 8.3 short names): error 3. The checks reuse `src/network/ProtectedPaths.h` and
  `lib/FsHelpers/HiddenItems.h`.
- `PUT` to a path that is a folder: error 2.

## Memory

The device allocates once when the screen opens: one frame buffer (4.1 KB) and the reply buffer
(1.3 KB). Nothing grows with the file size or the
number of files. All of it is freed when the screen closes.

## Speed

Each 4 KB `DATA` frame waits for its `ACK`, so the speed is set by USB full speed through a
64-byte FIFO, the SD card write of each chunk, and one reply round trip per chunk. The expected
speed on an X4 is roughly 300 to 700 KB/s; it has not been measured on a device yet. The host
tool shows the speed of each file. On a pseudo-terminal (`test/test_usb_transfer.py`'s setup) the
protocol and the host tool move about 20 MB/s, so they are not the limit.

## Host tool

```sh
python3 tools/usb_transfer/send_to_reader.py [--port /dev/ttyACM0] [--skip-existing] <files or folders>... <remote dir>
```

- Without `--port` it picks the first Espressif USB device (vendor 0x303A), else `/dev/ttyACM0`
  on Linux.
- On Linux, opening `/dev/ttyACM0` needs the group that owns it: `dialout` on Debian, Ubuntu
  and Fedora, `uucp` on Arch. Check with `ls -l /dev/ttyACM0`, add yourself with
  `sudo usermod -aG dialout $USER` (or `uucp`), then log out and in again.
- Folders are sent recursively; `My Series` sent to `/books` arrives as `/books/My Series`.
- `--skip-existing` reads the remote folders with `LIST` and skips files that are already there
  with the same size. Use it to resume an interrupted run.
- Progress shows percent and speed per file. Ctrl-C sends `ABORT` and `BYE`.

## Tests

- `test/usb_transfer/` (gtest): CRC, frame parsing and resync, path rules, and the session
  (`PUT`/`DATA`/`END`, repeats, `NAK`, errors, `LIST` pages).
- `python3 test/test_usb_transfer.py`: builds `test/usb_transfer/host_device.cpp`, which runs the
  firmware's session on a pseudo-terminal with a folder as the card, and sends real folders with
  `send_to_reader.py`, also on a line that corrupts bytes and adds log noise.

Neither test covers the ESP32's USB Serial/JTAG driver itself; that needs a device.
