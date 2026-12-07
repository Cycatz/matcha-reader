#include "HalUsbSerial.h"

#include <algorithm>

#include "Logging.h"

#if !defined(SIMULATOR) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#include <hal/usb_serial_jtag_ll.h>
#define HAL_USB_SERIAL_HWCDC 1
#else
#define HAL_USB_SERIAL_HWCDC 0
#endif

namespace {
#if HAL_USB_SERIAL_HWCDC
// The RX queue holds one whole frame (4 KB of file data plus framing), so a host that waits for
// each reply never overruns it, even while the render task holds the CPU.
constexpr size_t RX_BUFFER_BYTES = 4096 + 4 + 6 + 4 + 512;
constexpr size_t DEFAULT_RX_BUFFER_BYTES = 256;
// Longer than main.cpp's 1 ms: replies must not be cut short while the host is reading.
constexpr uint32_t TX_TIMEOUT_MS = 20;
constexpr uint32_t DEFAULT_TX_TIMEOUT_MS = 1;  // main.cpp's value

bool setRxBuffer(const size_t bytes) {
  // The queue is rebuilt here; keep the RX interrupt off meanwhile so it never writes to a freed
  // queue. The USB FIFO holds the host back with NAKs until it is on again.
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  const size_t got = logSerial.setRxBufferSize(bytes);
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  return got == bytes;
}
#endif
}  // namespace

HalUsbSerial::HalUsbSerial() {
  setLogSerialMuted(true);
#ifndef ENABLE_SERIAL_LOG
  logSerial.begin(115200);
#endif
#if HAL_USB_SERIAL_HWCDC
  if (!setRxBuffer(RX_BUFFER_BYTES)) return;
  logSerial.setTxTimeoutMs(TX_TIMEOUT_MS);
#endif
  ok_ = true;
}

HalUsbSerial::~HalUsbSerial() {
#if HAL_USB_SERIAL_HWCDC
  logSerial.setTxTimeoutMs(DEFAULT_TX_TIMEOUT_MS);
  setRxBuffer(DEFAULT_RX_BUFFER_BYTES);
#endif
  setLogSerialMuted(false);
}

size_t HalUsbSerial::read(uint8_t* buf, const size_t cap) {
#if HAL_USB_SERIAL_HWCDC
  const int available = logSerial.available();
  if (available <= 0) return 0;
  return logSerial.read(buf, std::min(static_cast<size_t>(available), cap));
#else
  (void)buf;
  (void)cap;
  return 0;
#endif
}

size_t HalUsbSerial::write(const uint8_t* data, const size_t len) { return logSerial.write(data, len); }
