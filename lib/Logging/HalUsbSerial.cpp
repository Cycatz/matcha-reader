#include "HalUsbSerial.h"

#include "Logging.h"

#if !defined(SIMULATOR) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#include <hal/usb_serial_jtag_ll.h>
#define HAL_USB_SERIAL_HWCDC 1
#else
#define HAL_USB_SERIAL_HWCDC 0
#endif

namespace {
#if HAL_USB_SERIAL_HWCDC
// Longer than main.cpp's 1 ms: replies must not be cut short while the host is reading.
constexpr uint32_t TX_TIMEOUT_MS = 20;
constexpr uint32_t DEFAULT_TX_TIMEOUT_MS = 1;  // main.cpp's value
#endif
}  // namespace

// Received bytes are read straight from the 64-byte USB FIFO instead of through HWCDC's RX
// queue, which moves one byte per FreeRTOS queue call in the interrupt and again in read().
// While the FIFO is full the USB hardware NAKs the host's next packet, so no byte is ever
// dropped; the host simply waits until read() makes room.
HalUsbSerial::HalUsbSerial() {
  setLogSerialMuted(true);
#ifndef ENABLE_SERIAL_LOG
  logSerial.begin(115200);
#endif
#if HAL_USB_SERIAL_HWCDC
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  // Bytes queued before the takeover belong to nobody; the host repeats its first request.
  while (logSerial.read() >= 0) {
  }
  logSerial.setTxTimeoutMs(TX_TIMEOUT_MS);
#endif
}

HalUsbSerial::~HalUsbSerial() {
#if HAL_USB_SERIAL_HWCDC
  logSerial.setTxTimeoutMs(DEFAULT_TX_TIMEOUT_MS);
  // Leftover protocol bytes would reach main.cpp's serial command reader.
  uint8_t discard[64];
  for (int i = 0; i < 16 && usb_serial_jtag_ll_read_rxfifo(discard, sizeof(discard)) > 0; i++) {
  }
  usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
#endif
  setLogSerialMuted(false);
}

size_t HalUsbSerial::read(uint8_t* buf, const size_t cap) {
#if HAL_USB_SERIAL_HWCDC
  return static_cast<size_t>(usb_serial_jtag_ll_read_rxfifo(buf, static_cast<uint32_t>(cap)));
#else
  (void)buf;
  (void)cap;
  return 0;
#endif
}

size_t HalUsbSerial::write(const uint8_t* data, const size_t len) { return logSerial.write(data, len); }
