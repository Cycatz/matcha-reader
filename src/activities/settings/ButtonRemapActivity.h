#pragma once

#include <string>

#include "activities/Activity.h"
#include "components/UiAppHost.h"

class ButtonRemapActivity final : public Activity, private UiAppHost {
 public:
  // readerMode: edit the reader-only mapping (readerFrontButton*) instead of the system one.
  explicit ButtonRemapActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, const bool readerMode = false)
      : Activity("ButtonRemap", renderer, mappedInput), UiAppHost(renderer), readerMode(readerMode) {}

  void onEnter() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  const bool readerMode;

  // Index of the logical role currently awaiting input.
  uint8_t currentStep = 0;
  // Temporary mapping from logical role -> hardware button index.
  uint8_t tempMapping[4] = {0xFF, 0xFF, 0xFF, 0xFF};
  // Error banner timing (used when reassigning duplicate buttons).
  unsigned long errorUntil = 0;
  std::string errorMessage;
  freeink::ui::ListItem rowItems[4]{};

  static void screenTrampoline(UiScreen& screen, void* user);
  void buildScreen(UiScreen& screen);
  // Commit temporary mapping to settings.
  void applyTempMapping();
  // Returns false if a hardware button is already assigned to a different role.
  bool validateUnassigned(uint8_t pressedButton);
  // Labels for UI display.
  static const char* getRoleName(uint8_t roleIndex);
  const char* getHardwareName(uint8_t buttonIndex) const;
};
