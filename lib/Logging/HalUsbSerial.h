#pragma once

#include <BoardConfig.h>

#include <cstddef>
#include <cstdint>

// USB Transfer needs the chip's native USB Serial/JTAG port behind Serial. Boards with USB Drive
// (MSC) offer that instead, and Sticky's USB-C port is a UART bridge. The simulator shows the
// screen without a port.
#if defined(SIMULATOR) || \
    (defined(FREEINK_SERIAL_HAS_TX_TIMEOUT) && FREEINK_SERIAL_HAS_TX_TIMEOUT && !FREEINK_CAP_USB_MSC)
#define MATCHA_CAP_USB_TRANSFER 1
#else
#define MATCHA_CAP_USB_TRANSFER 0
#endif

// The serial port as a raw byte pipe for another protocol. While an object exists, log lines and
// main.cpp's serial commands stay off the port; the destructor gives it back. One at a time.
class HalUsbSerial final {
 public:
  HalUsbSerial();
  ~HalUsbSerial();
  HalUsbSerial(const HalUsbSerial&) = delete;
  HalUsbSerial& operator=(const HalUsbSerial&) = delete;

  // False when the port could not be taken over; the destructor still restores it.
  bool ok() const { return ok_; }
  // Copies up to cap received bytes; never blocks. 0 when nothing is waiting.
  size_t read(uint8_t* buf, size_t cap);
  // Queues a reply. A short write means the host stopped reading; it repeats its request.
  size_t write(const uint8_t* data, size_t len);

 private:
  bool ok_ = false;
};
