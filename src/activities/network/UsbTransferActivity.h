#pragma once

#include <memory>

#include "activities/Activity.h"
#include "components/UiAppHost.h"

// Receives files over the USB cable (docs/usb-transfer.md). While open, the serial port carries
// the transfer protocol instead of log lines.
class UsbTransferActivity final : public Activity, private UiAppHost {
 public:
  UsbTransferActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);
  ~UsbTransferActivity() override;

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  // Only while a host is sending: an idle screen keeps the normal loop delay and auto-sleep.
  // Sleeping goes through onExit(), which drops a half-received file.
  bool preventAutoSleep() override { return hostActive(); }
  bool skipLoopDelay() override { return hostActive(); }

 private:
  struct Link;

  static void transferScreen(UiScreen& screen, void* user);
  void buildTransferScreen(UiScreen& screen) const;
  void updateStatus();
  bool hostActive() const;

  std::unique_ptr<Link> link;
  bool linkFailed = false;

  // What the screen shows; written under RenderLock in updateStatus().
  uint8_t shownStatus = 0;
  uint16_t shownFiles = 0;
  int shownPercent = -1;
  unsigned long lastRefreshMs = 0;
  char detail[96] = "";
};
