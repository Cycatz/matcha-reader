#pragma once

#include <cstdint>
#include <string>

#include "activities/reader/BookReadingStats.h"
#include "activities/reader/GlobalReadingStats.h"
#include "components/themes/lyra/LyraTheme.h"

class GfxRenderer;

// Ported from CrossInk's Dashboard theme (uxjulia/CrossInk v1.4.0.1, MIT): Home is one large
// cover with the book's reading numbers beside it, its title and chapter under it, and the
// reader's totals at the bottom. The same layout, inverted, is the Dashboard sleep screen. Every
// other screen keeps Lyra's look; only the button hints take CrossInk's tab shape.
namespace DashboardMetrics {
constexpr ThemeMetrics values = [] {
  ThemeMetrics v = LyraMetrics::values;
  v.homeTopPadding = 50;
  v.homeCoverHeight = 444;  // thumb height the cover worker generates
  v.homeCoverTileHeight = 690;
  v.homeRecentBooksCount = 1;
  v.homeContinueReadingInMenu = false;
  v.homeMenuTopOffset = 0;
  return v;
}();
constexpr int coverImageWidth = 296;
constexpr int coverImageHeight = 444;
}  // namespace DashboardMetrics

// The numbers the dashboard shows: CrossInk's own reading stats, which the readers keep in its
// file format (see ReaderActivity), plus the book's progress and chapter.
struct DashboardStats {
  BookReadingStats book;
  GlobalReadingStats global;
  float progressPercent = -1.0f;  // -1: unknown
  std::string chapterTitle;       // empty: show the author

  // Fills this in place (it is too big for the stack). bookPath may be empty.
  void load(const std::string& bookPath, float progress);
};

class DashboardTheme : public LyraTheme {
 public:
  // Home sets these before drawing; the theme API has no slot for them.
  static void loadHomeStats(const std::string& bookPath, float progressPercent);
  static void setHomeButtonHintSelection(int selectedIndex);

  void drawRecentBookCover(GfxRenderer& renderer, Rect rect, const std::vector<RecentBook>& recentBooks,
                           int selectorIndex, bool& coverRendered, bool& coverBufferStored, bool& bufferRestored,
                           std::function<bool()> storeCoverBuffer, int progressPercent = -1) const override;
  void drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                       const char* btn4) const override;

  // Full-screen sleep image: the home layout on black.
  static void drawSleepScreen(const GfxRenderer& renderer, const RecentBook& book, const DashboardStats& stats);
};
