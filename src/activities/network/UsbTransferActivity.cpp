#include "UsbTransferActivity.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <I18n.h>
#include <LibraryBuilder.h>
#include <Logging.h>
#include <Memory.h>
#include <strings.h>

#include <algorithm>
#include <cstring>

#include "MappedInputManager.h"
#include "SdCardFontSystem.h"
#include "components/UITheme.h"
#include "network/UsbTransferProtocol.h"
#include "util/BookCacheUtils.h"

#if !defined(SIMULATOR) && defined(ARDUINO_USB_CDC_ON_BOOT) && ARDUINO_USB_CDC_ON_BOOT
#include <hal/usb_serial_jtag_ll.h>
#define USB_TRANSFER_HWCDC 1
#else
#define USB_TRANSFER_HWCDC 0
#endif

namespace fui = freeink::ui;
using usbtransfer::Session;

namespace {
// The RX queue holds one whole frame, so a host that waits for each reply never overruns it,
// even while the render task holds the CPU. Restored to the core's default on exit.
constexpr size_t RX_BUFFER_BYTES = usbtransfer::MAX_FRAME + 512;
constexpr size_t DEFAULT_RX_BUFFER_BYTES = 256;
// Longer than main.cpp's 1 ms: replies must not be cut short while the host is reading.
constexpr uint32_t TX_TIMEOUT_MS = 20;
constexpr unsigned long FRAME_GAP_RESET_MS = 500;
constexpr unsigned long PROGRESS_REFRESH_MS = 2000;
constexpr unsigned long READ_BUDGET_MS = 30;

bool setRxBuffer(const size_t bytes) {
#if USB_TRANSFER_HWCDC
  // The queue is rebuilt here; keep the RX interrupt off meanwhile so it never writes to a freed
  // queue. The USB FIFO holds the host back with NAKs until it is on again.
  usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  const size_t got = logSerial.setRxBufferSize(bytes);
  usb_serial_jtag_ll_ena_intr_mask(USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT);
  return got == bytes;
#else
  (void)bytes;
  return true;
#endif
}

// The SD card through HalStorage.
class HalFileStore final : public usbtransfer::FileStore {
 public:
  bool openWrite(const char* path) override { return Storage.openFileForWrite("USBX", path, file); }
  bool write(const uint8_t* data, size_t len) override { return file.write(data, len) == len; }
  bool closeWrite() override { return file.close(); }
  void remove(const char* path) override { Storage.remove(path); }
  bool exists(const char* path) override { return Storage.exists(path); }
  bool isDirectory(const char* path) override {
    HalFile f = Storage.open(path);
    return f && f.isDirectory();
  }
  bool replace(const char* from, const char* to) override { return Storage.replaceFile(from, to); }
  bool makeDirs(const char* path) override { return Storage.mkdir(path, true); }
  bool openDir(const char* path) override {
    dir = Storage.open(path);
    if (dir && dir.isDirectory()) return true;
    dir.close();
    return false;
  }
  bool nextEntry(char* name, size_t cap, uint32_t& size, bool& isDir) override {
    HalFile entry = dir.openNextFile();
    if (!entry) return false;
    entry.getName(name, cap);
    isDir = entry.isDirectory();
    size = isDir ? 0 : static_cast<uint32_t>(entry.fileSize());
    return true;
  }
  void closeDir() override { dir.close(); }
  // As a web upload does: stale caches and the Library index, and the font list for /fonts/.
  void fileWritten(const char* path) override {
    clearBookCache(path);
    if (library::isLibraryBookFile(path)) library::markLibraryIndexDirty();
    if (strncasecmp(path, "/fonts/", 7) == 0) sdFontSystem.markRegistryDirty();
  }

 private:
  HalFile file;
  HalFile dir;
};

class SerialSink final : public usbtransfer::FrameSink {
 public:
  void send(const uint8_t* frame, size_t len) override {
    const size_t sent = logSerial.write(frame, len);
    // No log line: the port is the protocol now. The host times out and repeats the request.
    (void)sent;
  }
};
}  // namespace

// Everything the transfer needs, allocated once on entry: the frame buffer (one 4 KB chunk)
// and the session's reply buffer. Nothing grows with file size.
struct UsbTransferActivity::Link {
  HalFileStore store;
  SerialSink sink;
  Session session{store, sink};
  uint8_t frame[usbtransfer::MAX_FRAME];
  usbtransfer::FrameParser parser{frame, sizeof(frame)};
  unsigned long lastByteMs = 0;
};

UsbTransferActivity::UsbTransferActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
    : Activity("UsbTransfer", renderer, mappedInput), UiAppHost(renderer) {}

UsbTransferActivity::~UsbTransferActivity() = default;

void UsbTransferActivity::onEnter() {
  Activity::onEnter();
  resetUi();
  app.setScreen(&UsbTransferActivity::transferScreen, this);

  link = makeUniqueNoThrow<Link>();
  if (!link) {
    LOG_ERR("USBX", "OOM: USB Transfer link (%u bytes)", static_cast<unsigned>(sizeof(Link)));
    linkFailed = true;
    requestUpdate();
    return;
  }
  LOG_INF("USBX", "USB Transfer open; muting serial log");
  setLogSerialMuted(true);
#ifndef ENABLE_SERIAL_LOG
  logSerial.begin(115200);
#endif
  if (!setRxBuffer(RX_BUFFER_BYTES)) {
    setRxBuffer(DEFAULT_RX_BUFFER_BYTES);
    setLogSerialMuted(false);
    LOG_ERR("USBX", "OOM: USB serial RX buffer");
    link.reset();
    linkFailed = true;
    requestUpdate();
    return;
  }
#if USB_TRANSFER_HWCDC
  logSerial.setTxTimeoutMs(TX_TIMEOUT_MS);
#endif
  requestUpdate();
}

void UsbTransferActivity::onExit() {
  if (link) {
    link->session.abortFile();
    link.reset();
#if USB_TRANSFER_HWCDC
    logSerial.setTxTimeoutMs(1);  // main.cpp's value
#endif
    setRxBuffer(DEFAULT_RX_BUFFER_BYTES);
    setLogSerialMuted(false);
    LOG_INF("USBX", "USB Transfer closed");
  }
  Activity::onExit();
}

void UsbTransferActivity::loop() {
  if (mappedInput.wasPressed(MappedInputManager::Button::Back) || mappedInput.wasHomeGesture()) {
    finish();
    return;
  }
  if (!link) return;

#if USB_TRANSFER_HWCDC
  uint8_t chunk[128];
  const unsigned long start = millis();
  while (millis() - start < READ_BUDGET_MS) {
    const int available = logSerial.available();
    if (available <= 0) break;
    const size_t n = logSerial.read(chunk, std::min(static_cast<size_t>(available), sizeof(chunk)));
    link->lastByteMs = millis();
    for (size_t off = 0; off < n;) {
      size_t used = 0;
      const auto result = link->parser.feed(chunk + off, n - off, used);
      off += used;
      if (result == usbtransfer::FrameParser::Result::Frame) {
        link->session.handle(link->parser.type(), link->parser.seq(), link->parser.payload(), link->parser.length());
      } else if (result == usbtransfer::FrameParser::Result::BadFrame) {
        link->session.badFrame();
      }
    }
  }
#endif
  // A frame cut off mid-way (cable pulled, host restarted) must not swallow the next one.
  if (link->parser.midFrame() && millis() - link->lastByteMs > FRAME_GAP_RESET_MS) link->parser.reset();

  updateStatus();
}

void UsbTransferActivity::updateStatus() {
  const Session& s = link->session;
  const auto status = static_cast<uint8_t>(s.status());
  const int percent =
      s.expected() > 0 ? static_cast<int>(static_cast<uint64_t>(s.received()) * 100 / s.expected()) : 100;
  const bool changed = status != shownStatus || s.filesDone() != shownFiles;
  const bool progressed = s.status() == Session::Status::Receiving && percent != shownPercent &&
                          millis() - lastRefreshMs >= PROGRESS_REFRESH_MS;
  if (!changed && !progressed) return;

  {
    RenderLock lock(*this);
    shownStatus = status;
    shownFiles = s.filesDone();
    shownPercent = percent;
    const char* path = s.currentPath();
    const char* slash = strrchr(path, '/');
    const char* name = slash ? slash + 1 : path;
    switch (s.status()) {
      case Session::Status::Receiving:
        snprintf(detail, sizeof(detail), "%s  %d%%", name, percent);
        break;
      case Session::Status::Error:
        snprintf(detail, sizeof(detail), "%s", name);
        break;
      case Session::Status::Connected:
      case Session::Status::Done:
        snprintf(detail, sizeof(detail), tr(STR_USB_TRANSFER_FILES), static_cast<int>(shownFiles));
        break;
      case Session::Status::Waiting:
        detail[0] = '\0';
        break;
    }
  }
  lastRefreshMs = millis();
  requestUpdate();
}

void UsbTransferActivity::render(RenderLock&&) {
  renderer.clearScreen();
  const auto& metrics = UITheme::getInstance().getMetrics();
  GUI.drawHeader(renderer, Rect{0, metrics.topPadding, renderer.getScreenWidth(), metrics.headerHeight},
                 tr(STR_USB_TRANSFER));
  renderUi();
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

void UsbTransferActivity::transferScreen(UiScreen& screen, void* user) {
  static_cast<UsbTransferActivity*>(user)->buildTransferScreen(screen);
}

void UsbTransferActivity::buildTransferScreen(UiScreen& screen) const {
  const char* message = tr(STR_USB_TRANSFER_WAITING);
  const char* detailText = tr(STR_USB_TRANSFER_HINT);
  if (linkFailed) {
    message = tr(STR_MEMORY_ERROR);
    detailText = nullptr;
  } else {
    switch (static_cast<Session::Status>(shownStatus)) {
      case Session::Status::Waiting:
        break;
      case Session::Status::Connected:
        message = tr(STR_USB_TRANSFER_CONNECTED);
        detailText = detail;
        break;
      case Session::Status::Receiving:
        message = tr(STR_USB_TRANSFER_RECEIVING);
        detailText = detail;
        break;
      case Session::Status::Done:
        message = tr(STR_USB_TRANSFER_DONE);
        detailText = detail;
        break;
      case Session::Status::Error:
        message = tr(STR_USB_TRANSFER_ERROR);
        detailText = detail;
        break;
    }
  }
  if (detailText && detailText[0] == '\0') detailText = nullptr;

  const auto& metrics = UITheme::getInstance().getMetrics();
  screen.setContentMarginFromScreen(fui::Insets{
      static_cast<int16_t>(metrics.topPadding + metrics.headerHeight), static_cast<int16_t>(metrics.contentSidePadding),
      static_cast<int16_t>(metrics.buttonHintsHeight), static_cast<int16_t>(metrics.contentSidePadding)});

  auto messageStyle = screen.theme().smallText;
  messageStyle.align = fui::TextAlign::Center;
  messageStyle.bold = true;
  messageStyle.maxLines = 2;
  auto detailStyle = screen.theme().smallText;
  detailStyle.align = fui::TextAlign::Center;
  detailStyle.maxLines = 3;

  const fui::Rect body = screen.body();
  const int16_t messageHeight = fui::measureWrappedText(screen.target(), message, messageStyle, body.width).height;
  const int16_t detailHeight =
      detailText ? fui::measureWrappedText(screen.target(), detailText, detailStyle, body.width).height : 0;
  const int16_t gap = detailText ? screen.theme().spaceMd : 0;
  const int16_t totalHeight = static_cast<int16_t>(messageHeight + gap + detailHeight);
  if (body.height > totalHeight) screen.spacer(static_cast<int16_t>((body.height - totalHeight) / 2));

  screen.target().text(screen.takeTop(messageHeight, gap), message, messageStyle);
  if (detailText) screen.target().text(screen.takeTop(detailHeight), detailText, detailStyle);
}
