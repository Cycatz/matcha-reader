#pragma once

#include <cstdint>
#include <string>

#include "activities/reader/BookReadingStats.h"
#include "activities/reader/GlobalReadingStats.h"
#include "components/themes/lyra/LyraTheme.h"

class Epub;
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

// The numbers the dashboard shows: CrossInk's own reading stats (see InkStatsRecorder), plus the
// book's progress and chapter. Owned by whoever draws: Home while it is shown, the sleep screen once.
struct DashboardStats {
  BookReadingStats book;
  GlobalReadingStats global;
  float progressPercent = -1.0f;  // -1: unknown
  std::string chapterTitle;       // empty: show the author

  // bookPath may be empty.
  void load(const std::string& bookPath, float progress, std::string chapter);
};

class DashboardTheme : public LyraTheme {
 public:
  void drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                       const char* btn4) const override;
  // CrossInk's reader status bar: battery, bookmark and time left on the left, page count and
  // percent on the right, title centered.
  // Defaults come from the BaseTheme declaration.
  void drawStatusBar(GfxRenderer& renderer, float bookProgress, int currentPage, int pageCount, std::string title,
                     int paddingBottom, int textYOffset, bool fillMargin, bool isPageBookmarked,
                     bool pageCountEstimated, int timeLeftSeconds, int stableCurrentPage,
                     int stablePageCount) const override;

  // Home, inside `content` (the area under the header). The cover is drawn apart so Home can keep a
  // snapshot of just that rect; book is null when there is no recent book.
  static Rect coverRect(const GfxRenderer& renderer, const Rect& content);
  static void drawCover(const GfxRenderer& renderer, const Rect& content, const RecentBook* book);
  static void drawHome(const GfxRenderer& renderer, const Rect& content, const RecentBook* book,
                       const DashboardStats& stats);

  // Full-screen sleep image: the home layout on black.
  static void drawSleepScreen(const GfxRenderer& renderer, const RecentBook& book, const DashboardStats& stats);

  // Title of the chapter the book was last left in, or empty. The path form loads the book's metadata.
  static std::string chapterTitle(const Epub& epub);
  static std::string chapterTitle(const std::string& bookPath);
};
