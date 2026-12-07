#pragma once

#include <cstdint>

#include "CrossPointSettings.h"

// One name for what a button shortcut does, whichever setting chose it. The power button
// (shortPwrBtn, longPwrBtn) and the long presses of Confirm and Back (longPressMenuFunction,
// longPressBackAction) store their choice in two different persisted enums; both translate to
// this one, so the reader and main.cpp each dispatch a shortcut in one place. Not persisted.
enum class ButtonShortcut : uint8_t {
  None,
  // Run by main.cpp on any screen.
  Sleep,
  Refresh,
  Screenshot,
  FileTransfer,
  CalibreWireless,
  JoinNetwork,
  CreateHotspot,
  SyncStatsClock,
  SyncClock,
  SyncCatalogs,
  // Run by the open book.
  NextPage,
  PrevPage,
  Footnotes,
  WordLookup,
  CreateClipping,
  Bookmark,
  KoSync,
  ReaderMenu,
  ChangeFont,
  CycleFontSize,
  FocusReading,
  MarkFinished,
  ReadingStats,
  AutoPageTurn,
  TiltPageTurn,
  NightMode,
  FileBrowser,
  Home,
};

namespace button_shortcut {

// True for the shortcuts main.cpp runs whatever screen is up; the rest only act in a book.
inline bool isGlobal(const ButtonShortcut s) { return s >= ButtonShortcut::Sleep && s <= ButtonShortcut::SyncCatalogs; }

// A SHORT_PWRBTN value (shortPwrBtn or longPwrBtn). Confirm has no shortcut: it is a key role.
inline ButtonShortcut fromPowerAction(const uint8_t value) {
  using S = CrossPointSettings::SHORT_PWRBTN;
  switch (value) {
    case S::SLEEP:
      return ButtonShortcut::Sleep;
    case S::PAGE_TURN:
      return ButtonShortcut::NextPage;
    case S::PWR_PREV_PAGE:
      return ButtonShortcut::PrevPage;
    case S::FORCE_REFRESH:
      return ButtonShortcut::Refresh;
    case S::FOOTNOTES:
      return ButtonShortcut::Footnotes;
    case S::WORD_LOOKUP:
      return ButtonShortcut::WordLookup;
    case S::CREATE_CLIPPING:
      return ButtonShortcut::CreateClipping;
    case S::PWR_BOOKMARK:
      return ButtonShortcut::Bookmark;
    case S::PWR_SYNC:
      return ButtonShortcut::KoSync;
    case S::PWR_READER_MENU:
      return ButtonShortcut::ReaderMenu;
    case S::PWR_SYNC_STATS_CLOCK:
      return ButtonShortcut::SyncStatsClock;
    case S::PWR_SYNC_CLOCK:
      return ButtonShortcut::SyncClock;
    case S::PWR_CHANGE_FONT:
      return ButtonShortcut::ChangeFont;
    case S::PWR_FOCUS_READING:
      return ButtonShortcut::FocusReading;
    case S::PWR_MARK_FINISHED:
      return ButtonShortcut::MarkFinished;
    case S::PWR_READING_STATS:
      return ButtonShortcut::ReadingStats;
    case S::PWR_SCREENSHOT:
      return ButtonShortcut::Screenshot;
    case S::PWR_AUTO_PAGE_TURN:
      return ButtonShortcut::AutoPageTurn;
    case S::PWR_FILE_TRANSFER:
      return ButtonShortcut::FileTransfer;
    case S::PWR_TILT_PAGE_TURN:
      return ButtonShortcut::TiltPageTurn;
    case S::PWR_NIGHT_MODE:
      return ButtonShortcut::NightMode;
    case S::PWR_FILE_BROWSER:
      return ButtonShortcut::FileBrowser;
    case S::PWR_CALIBRE_WIRELESS:
      return ButtonShortcut::CalibreWireless;
    case S::PWR_JOIN_NETWORK:
      return ButtonShortcut::JoinNetwork;
    case S::PWR_CREATE_HOTSPOT:
      return ButtonShortcut::CreateHotspot;
    case S::PWR_SYNC_CATALOGS:
      return ButtonShortcut::SyncCatalogs;
    case S::PWR_CYCLE_FONT_SIZE:
      return ButtonShortcut::CycleFontSize;
    default:
      return ButtonShortcut::None;
  }
}

// A LONG_PRESS_MENU_FUNCTION value (longPressMenuFunction or longPressBackAction).
inline ButtonShortcut fromLongPressAction(const uint8_t value) {
  using L = CrossPointSettings::LONG_PRESS_MENU_FUNCTION;
  switch (value) {
    case L::LP_MENU_KOSYNC:
      return ButtonShortcut::KoSync;
    case L::LP_MENU_BOOKMARK:
      return ButtonShortcut::Bookmark;
    case L::LP_MENU_DICTIONARY:
      return ButtonShortcut::WordLookup;
    case L::LP_MENU_READER_MENU:
      return ButtonShortcut::ReaderMenu;
    case L::LP_MENU_CREATE_CLIPPING:
      return ButtonShortcut::CreateClipping;
    case L::LP_MENU_FOOTNOTES:
      return ButtonShortcut::Footnotes;
    case L::LP_MENU_SLEEP:
      return ButtonShortcut::Sleep;
    case L::LP_MENU_CHANGE_FONT:
      return ButtonShortcut::ChangeFont;
    case L::LP_MENU_FOCUS_READING:
      return ButtonShortcut::FocusReading;
    case L::LP_MENU_REFRESH:
      return ButtonShortcut::Refresh;
    case L::LP_MENU_MARK_FINISHED:
      return ButtonShortcut::MarkFinished;
    case L::LP_MENU_READING_STATS:
      return ButtonShortcut::ReadingStats;
    case L::LP_MENU_SCREENSHOT:
      return ButtonShortcut::Screenshot;
    case L::LP_MENU_AUTO_PAGE_TURN:
      return ButtonShortcut::AutoPageTurn;
    case L::LP_MENU_FILE_TRANSFER:
      return ButtonShortcut::FileTransfer;
    case L::LP_MENU_TILT_PAGE_TURN:
      return ButtonShortcut::TiltPageTurn;
    case L::LP_MENU_NIGHT_MODE:
      return ButtonShortcut::NightMode;
    case L::LP_MENU_FILE_BROWSER:
      return ButtonShortcut::FileBrowser;
    case L::LP_MENU_CALIBRE_WIRELESS:
      return ButtonShortcut::CalibreWireless;
    case L::LP_MENU_JOIN_NETWORK:
      return ButtonShortcut::JoinNetwork;
    case L::LP_MENU_CREATE_HOTSPOT:
      return ButtonShortcut::CreateHotspot;
    case L::LP_MENU_HOME:
      return ButtonShortcut::Home;
    case L::LP_MENU_SYNC_STATS_CLOCK:
      return ButtonShortcut::SyncStatsClock;
    case L::LP_MENU_SYNC_CLOCK:
      return ButtonShortcut::SyncClock;
    case L::LP_MENU_SYNC_CATALOGS:
      return ButtonShortcut::SyncCatalogs;
    case L::LP_MENU_CYCLE_FONT_SIZE:
      return ButtonShortcut::CycleFontSize;
    default:
      return ButtonShortcut::None;
  }
}

}  // namespace button_shortcut
