#pragma once
#include <string>

#include "activities/UiListActivity.h"
#include "components/OptionPopup.h"

// Reader status bar configuration activity
class StatusBarSettingsActivity final : public UiListActivity {
 public:
  explicit StatusBarSettingsActivity(GfxRenderer& renderer, MappedInputManager& mappedInput);

  // Must equal ITEM_COUNT in the .cpp (static_assert'd there) — the max
  // possible row count.
  static constexpr int MAX_STATUS_BAR_ITEMS = 10;

  void onEnter() override;
  void render(RenderLock&&) override;

 private:
  OptionPopup optionPopup;

  // Decided in onEnter(): the stable page numbers row needs a book that has them, and the clock
  // row a readable clock, which an RTC-less board still has through the system clock.
  int visibleItemCount = 0;
  bool stablePagesAvailable = false;
  // Menu item shown at a visible row.
  int itemAt(int visibleIndex) const;

  int listCount() const override { return visibleItemCount; }
  void buildScreen(UiScreen& screen) override;
  void activateIndex(int index) override;
  bool handleCustomInput() override;

  std::string rowValueText(int index);
  // True when the row is an element-visibility switch, so it draws one in place of its value.
  // `checked` is only written when it is.
  static bool rowIsSwitch(int index, bool& checked);

  void handleSelection();

  // Row storage: MAX_STATUS_BAR_ITEMS is a compile-time constant, so
  // fixed-capacity storage avoids any heap allocation for the row list.
  // Labels are set once in onEnter() (visibleItemCount is decided there);
  // buildScreen() only refreshes the live value text (rowValues_) by
  // assigning into the existing strings (no array growth).
  std::string rowValues_[MAX_STATUS_BAR_ITEMS];
  freeink::ui::ListItem rowItems_[MAX_STATUS_BAR_ITEMS]{};
};
