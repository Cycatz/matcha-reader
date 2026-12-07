#include "DashboardTheme.h"

#include <Bitmap.h>
#include <BoardConfig.h>
#include <Epub.h>
#include <FsHelpers.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalGPIO.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <utility>

#include "CrossPointSettings.h"
#include "RecentBook.h"
#include "SdCardFontSystem.h"
#include "activities/home/EpubProgressUtil.h"
#include "components/UITheme.h"
#include "components/icons/cover.h"
#include "components/themes/dashboard/DashboardIcons.h"
#include "fontIds.h"
#include "util/BookProgress.h"

namespace {
constexpr int CONTENT_INSET = 20;
constexpr int CONTENT_INSET_WIDE = 75;
constexpr int TOP_INSET = 20;
constexpr int COVER_CORNER_RADIUS = 8;
constexpr int STATS_COLUMN_WIDTH = 105;
constexpr int STATS_COLUMN_WIDTH_WIDE = 120;
constexpr int COVER_STATS_GAP = 15;
constexpr int PAIR_INWARD_SHIFT_X3 = 15;
constexpr int TITLE_TOP_GAP = 28;
constexpr int TITLE_CHAPTER_GAP = 8;
constexpr int BOOK_TITLE_MAX_LINES = 2;
constexpr int BOOK_CHAPTER_MAX_LINES = 2;
constexpr int FOOTER_ICON_SIZE = 24;
constexpr int FOOTER_ICON_TEXT_GAP = 18;
constexpr int FOOTER_BOTTOM_GAP = 57;
constexpr int STATS_ROW_COUNT = 6;
constexpr int STATS_ROW_COUNT_X3 = 7;
constexpr int STATS_VALUE_LABEL_GAP = 1;
constexpr int BUTTON_CORNER_RADIUS = 6;
// Each UI Font Size step widens the stats column for its larger labels; the cover gives way.
constexpr int STATS_COLUMN_GROWTH = 18;

bool isWideScreen(const GfxRenderer& renderer) { return renderer.getScreenWidth() >= 560; }

int contentInset(const GfxRenderer& renderer) { return isWideScreen(renderer) ? CONTENT_INSET_WIDE : CONTENT_INSET; }

int pairShift() { return gpio.deviceIsX3() ? PAIR_INWARD_SHIFT_X3 : 0; }

int statsColumnWidth(const GfxRenderer& renderer) {
  return (isWideScreen(renderer) ? STATS_COLUMN_WIDTH_WIDE : STATS_COLUMN_WIDTH) +
         STATS_COLUMN_GROWTH * sdFontSystem.uiFontSize();
}

Rect coverRectForScreen(const GfxRenderer& renderer, const Rect& rect) {
  const int inset = contentInset(renderer);
  const int statsW = statsColumnWidth(renderer);
  const int maxCoverW = renderer.getScreenWidth() - inset * 2 - statsW - COVER_STATS_GAP;
  const int coverW = std::min(DashboardMetrics::coverImageWidth, maxCoverW);
  const int coverH = std::min(DashboardMetrics::coverImageHeight, (coverW * 3) / 2);
  return Rect{inset + pairShift(), rect.y + TOP_INSET, coverW, coverH};
}

Rect fittedBitmapRect(const Bitmap& bitmap, const Rect& target) {
  if (bitmap.getWidth() <= 0 || bitmap.getHeight() <= 0 || target.width <= 0 || target.height <= 0) return target;
  const float scale = std::min(1.0f, std::min(static_cast<float>(target.width) / bitmap.getWidth(),
                                              static_cast<float>(target.height) / bitmap.getHeight()));
  const int drawnW = std::min(target.width, std::max(1, static_cast<int>(std::ceil(bitmap.getWidth() * scale))));
  const int drawnH = std::min(target.height, std::max(1, static_cast<int>(std::ceil(bitmap.getHeight() * scale))));
  return Rect{target.x + (target.width - drawnW) / 2, target.y + (target.height - drawnH) / 2, drawnW, drawnH};
}

// Matcha's drawIcon only inks black; the sleep screen needs white icons on black.
void drawIcon(const GfxRenderer& renderer, const uint8_t* icon, const int x, const int y, const int size,
              const bool black) {
  const int rowBytes = (size + 7) / 8;
  for (int row = 0; row < size; row++) {
    for (int col = 0; col < size; col++) {
      if (((icon[row * rowBytes + (col >> 3)] >> (7 - (col & 7))) & 1) == 0) {
        renderer.drawPixel(x + (size - 1 - row), y + col, black);
      }
    }
  }
}

void drawMissingBookCover(const GfxRenderer& renderer, const Rect& coverRect, const RecentBook& book) {
  renderer.fillRoundedRect(coverRect.x, coverRect.y, coverRect.width, coverRect.height, COVER_CORNER_RADIUS,
                           Color::White);
  renderer.drawRoundedRect(coverRect.x, coverRect.y, coverRect.width, coverRect.height, 1, COVER_CORNER_RADIUS, true);
  constexpr int iconSize = 32;
  renderer.drawIcon(CoverIcon, coverRect.x + (coverRect.width - iconSize) / 2, coverRect.y + 36, iconSize);

  constexpr int textPadding = 14;
  const char* title = book.title.empty() ? book.path.c_str() : book.title.c_str();
  const auto lines =
      renderer.wrappedText(UI_12_FONT_ID, title, coverRect.width - textPadding * 2, 4, EpdFontFamily::BOLD);
  const int lineH = renderer.getLineHeight(UI_12_FONT_ID);
  int textY = coverRect.y + (coverRect.height - static_cast<int>(lines.size()) * lineH) / 2;
  for (const auto& line : lines) {
    const int lineW = renderer.getTextWidth(UI_12_FONT_ID, line.c_str(), EpdFontFamily::BOLD);
    renderer.drawText(UI_12_FONT_ID, coverRect.x + (coverRect.width - lineW) / 2, textY, line.c_str(), true,
                      EpdFontFamily::BOLD);
    textY += lineH;
  }
}

void drawBookCover(const GfxRenderer& renderer, const Rect& coverRect, const RecentBook& book, const Color background) {
  if (!book.coverBmpPath.empty()) {
    const std::string thumbPath = UITheme::getCoverThumbPath(book.coverBmpPath, DashboardMetrics::coverImageHeight);
    HalFile file;
    if (Storage.openFileForRead("DASH", thumbPath, file)) {
      Bitmap bitmap(file);
      if (bitmap.parseHeaders() == BmpReaderError::Ok) {
        const Rect r = fittedBitmapRect(bitmap, coverRect);
        renderer.fillRoundedRect(coverRect.x, coverRect.y, coverRect.width, coverRect.height, COVER_CORNER_RADIUS,
                                 background);
        renderer.fillRoundedRect(r.x, r.y, r.width, r.height, COVER_CORNER_RADIUS, Color::White);
        renderer.drawBitmap(bitmap, r.x, r.y, r.width, r.height);
        renderer.maskRoundedRectOutsideCorners(r.x, r.y, r.width, r.height, COVER_CORNER_RADIUS, background);
        renderer.drawRoundedRect(r.x, r.y, r.width, r.height, 1, COVER_CORNER_RADIUS, true);
        return;
      }
    }
  }
  drawMissingBookCover(renderer, coverRect, book);
}

// CrossInk measures text by its ink box; Matcha's getTextWidth() uses advances once a font has a
// fallback, which lands right-aligned text a pixel or two off. ASCII text is measured CrossInk's way.
int textWidth(const GfxRenderer& renderer, const int fontId, const char* text,
              const EpdFontFamily::Style style = EpdFontFamily::REGULAR) {
  for (const char* c = text; *c; ++c) {
    if (static_cast<unsigned char>(*c) >= 0x80) return renderer.getTextWidth(fontId, text, style);
  }
  const auto& fonts = renderer.getFontMap();
  const auto it = fonts.find(fontId);
  if (it == fonts.end()) return renderer.getTextWidth(fontId, text, style);
  int w = 0, h = 0;
  it->second.getTextDimensions(text, &w, &h, style);
  // A built-in face enlarged for the UI Font Size draws its glyphs at that scale.
  const uint16_t own = renderer.faceScaleFor(fontId).own;
  return own == 256 ? w : (w * own + 128) / 256;
}

void drawRightAlignedText(const GfxRenderer& renderer, const int fontId, const int rightX, const int y,
                          const char* text, const bool bold, const bool black) {
  const EpdFontFamily::Style style = bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
  renderer.drawText(fontId, rightX - textWidth(renderer, fontId, text, style), y, text, black, style);
}

// "2h 30m"; CrossInk's short form for the time-left estimate.
void formatCompactDuration(const uint32_t seconds, char* buf, const size_t len) {
  if (seconds < 60) {
    snprintf(buf, len, "%s", tr(STR_TIME_LEFT_UNDER_MIN));
    return;
  }
  const uint32_t minutes = (seconds + 30u) / 60u;
  if (minutes < 60) {
    snprintf(buf, len, tr(STR_STATS_DURATION_MIN), static_cast<unsigned long>(minutes));
  } else if (minutes % 60 == 0) {
    snprintf(buf, len, tr(STR_STATS_DURATION_H), static_cast<unsigned long>(minutes / 60));
  } else {
    snprintf(buf, len, tr(STR_STATS_DURATION_H_M), static_cast<unsigned long>(minutes / 60),
             static_cast<unsigned long>(minutes % 60));
  }
}

// The reader's last estimate (saved with the book's stats), else reading time scaled by progress.
bool estimatedTimeLeft(const BookReadingStats& stats, const float progressPercent, uint32_t& seconds) {
  seconds = 0;
  if (stats.estimatedTimeLeftSeconds > 0) {
    seconds = stats.estimatedTimeLeftSeconds;
    return true;
  }
  if (progressPercent <= 0.0f || progressPercent >= 100.0f || stats.totalReadingSeconds < 120) return false;
  const float progress = progressPercent / 100.0f;
  const float estimate = static_cast<float>(stats.totalReadingSeconds) * (1.0f - progress) / progress;
  if (estimate <= 0.0f) return false;
  seconds = static_cast<uint32_t>(estimate + 0.5f);
  return seconds > 0;
}

// X3: the finish date at the calendar pace read since the start date.
bool estimateFinishDateFromDailyPace(const BookReadingStats& stats, const ReadingStatsDateTime& today,
                                     const uint32_t estimatedReadingSeconds, ReadingStatsDate& outDate) {
  outDate = {};
  if (!today.isValid() || !stats.startDate.isValid() || estimatedReadingSeconds == 0 ||
      stats.totalReadingSeconds == 0) {
    return false;
  }
  const uint16_t readingDays = std::max<uint16_t>(1, readingSpanDaysElapsed(stats.startDate, today.date));
  const uint64_t calendarSeconds =
      (static_cast<uint64_t>(estimatedReadingSeconds) * readingDays * 86400ULL + stats.totalReadingSeconds / 2ULL) /
      stats.totalReadingSeconds;
  if (calendarSeconds == 0) return false;
  ReadingStatsDateTime finish = today;
  addSecondsToReadingStatsDateTime(finish, static_cast<uint32_t>(std::min<uint64_t>(calendarSeconds, UINT32_MAX)));
  outDate = finish.date;
  return outDate.isValid();
}

float pagesPerMinute(const uint32_t pages, const uint32_t seconds) {
  return seconds <= 60 ? 0.0f : static_cast<float>(pages) * 60.0f / static_cast<float>(seconds);
}

int statsBlockHeight(const GfxRenderer& renderer) {
  return renderer.getLineHeight(UI_12_FONT_ID) + STATS_VALUE_LABEL_GAP + renderer.getLineHeight(SMALL_FONT_ID);
}

int statsBlockTop(const Rect& coverRect, const int index, const int blockH, const int rowCount) {
  const int remainingH = std::max(0, coverRect.height - blockH * rowCount);
  const int gapCount = rowCount - 1;
  return coverRect.y + index * (blockH + remainingH / gapCount) + std::min(index, remainingH % gapCount);
}

// maxLabelW: the room left of rightX up to the cover. A longer label is cut short instead of
// running into the cover (at the larger UI Font Sizes).
void drawStatsRow(const GfxRenderer& renderer, const int rightX, const int maxLabelW, const int y, const char* value,
                  const char* label, const bool black) {
  drawRightAlignedText(renderer, UI_12_FONT_ID, rightX, y, value, true, black);
  const std::string visibleLabel = renderer.truncatedText(SMALL_FONT_ID, label, maxLabelW);
  drawRightAlignedText(renderer, SMALL_FONT_ID, rightX,
                       y + renderer.getLineHeight(UI_12_FONT_ID) + STATS_VALUE_LABEL_GAP, visibleLabel.c_str(), false,
                       black);
}

// X4: reading time, time left, progress, pages per minute, sessions, average session. The X3, which
// keeps the date, swaps sessions for the daily average, the start date and the finish date.
void drawDashboardStats(const GfxRenderer& renderer, const Rect& coverRect, const DashboardStats& dash,
                        const bool black) {
  const int rightX = renderer.getScreenWidth() - contentInset(renderer) - pairShift();
  const int maxLabelW = rightX - (coverRect.x + coverRect.width) - 4;
  const int blockH = statsBlockHeight(renderer);
  const bool showRtcStats = gpio.deviceIsX3();
  const int rowCount = showRtcStats ? STATS_ROW_COUNT_X3 : STATS_ROW_COUNT;
  const auto rowTop = [&](const int row) { return statsBlockTop(coverRect, row, blockH, rowCount); };
  const BookReadingStats& stats = dash.book;
  char value[40];
  char label[40];
  int row = 0;
  uint32_t estimatedSeconds = 0;
  const bool hasEstimate = estimatedTimeLeft(stats, dash.progressPercent, estimatedSeconds);
  ReadingStatsDateTime today;
  const bool hasToday = showRtcStats && getCurrentLocalReadingStatsDateTime(today);
  const ReadingStatsDate endDate = stats.isCompleted && stats.finishedDate.isValid()
                                       ? stats.finishedDate
                                       : (hasToday ? today.date : ReadingStatsDate{});
  const bool hasDaySpan = stats.startDate.isValid() && endDate.isValid();
  const uint16_t daysReading = hasDaySpan ? readingSpanDaysElapsed(stats.startDate, endDate) : 0;

  BookReadingStats::formatDuration(stats.totalReadingSeconds, value, sizeof(value));
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_STATS_TIME_LBL), black);

  if (hasEstimate && !stats.isCompleted) {
    formatCompactDuration(estimatedSeconds, value, sizeof(value));
  } else {
    snprintf(value, sizeof(value), "-");
  }
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_TIME_LEFT), black);

  if (dash.progressPercent >= 0.0f) {
    snprintf(value, sizeof(value), "%d%%", static_cast<int>(dash.progressPercent + 0.5f));
  } else {
    snprintf(value, sizeof(value), "-");
  }
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_STATS_PROGRESS_LBL), black);

  if (showRtcStats) {
    if (hasDaySpan) {
      BookReadingStats::formatDuration(stats.totalReadingSeconds / std::max<uint16_t>(1, daysReading), value,
                                       sizeof(value));
    } else {
      snprintf(value, sizeof(value), "-");
    }
    drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_STATS_DAILY_AVG_LBL), black);
  }

  snprintf(value, sizeof(value), "%.1f", pagesPerMinute(stats.totalPagesTurned, stats.totalReadingSeconds));
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_STATS_PAGES_PER_MIN), black);

  if (!showRtcStats) {
    snprintf(value, sizeof(value), "%u", static_cast<unsigned>(stats.sessionCount));
    drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, tr(STR_STATS_SESSIONS_LBL), black);
    BookReadingStats::formatDuration(stats.sessionCount > 0 ? stats.totalReadingSeconds / stats.sessionCount : 0, value,
                                     sizeof(value));
    drawStatsRow(renderer, rightX, maxLabelW, rowTop(row), value, tr(STR_STATS_AVG_SESSION_LBL), black);
    return;
  }

  if (hasDaySpan) {
    snprintf(value, sizeof(value), "%u %s", static_cast<unsigned>(daysReading),
             daysReading == 1 ? tr(STR_STATS_DAY) : tr(STR_STATS_DAYS));
  } else {
    snprintf(value, sizeof(value), "-");
  }
  char date[24];
  formatReadingStatsShortDate(stats.startDate, date, sizeof(date));
  snprintf(label, sizeof(label), "%s %s", tr(STR_STATS_STARTED), date);
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row++), value, label, black);

  ReadingStatsDate finishDate;
  if (stats.isCompleted) {
    finishDate = stats.finishedDate;
  } else if (hasToday && hasEstimate && !estimateFinishDateFromDailyPace(stats, today, estimatedSeconds, finishDate)) {
    ReadingStatsDateTime finish = today;
    addSecondsToReadingStatsDateTime(finish, estimatedSeconds);
    finishDate = finish.date;
  }
  formatReadingStatsShortDate(finishDate, date, sizeof(date));
  drawStatsRow(renderer, rightX, maxLabelW, rowTop(row), date,
               stats.isCompleted ? tr(STR_STATS_FINISHED_DATE) : tr(STR_STATS_EST_FINISH_DATE), black);
}

// Index of the time of day with the most reading, or -1 with none recorded.
int dominantTimeOfDay(const GlobalReadingStats& stats) {
  const auto& values = stats.timeOfDaySeconds;
  if (std::all_of(values.begin(), values.end(), [](const uint32_t v) { return v == 0; })) return -1;
  return static_cast<int>(std::distance(values.begin(), std::max_element(values.begin(), values.end())));
}

void drawFooterStat(const GfxRenderer& renderer, const int labelX, const int centerY, const int maxTextW,
                    const char* value, const char* label, const bool rightAnchored, const bool black) {
  const int valueLineH = renderer.getLineHeight(UI_12_FONT_ID);
  const int totalH = valueLineH + STATS_VALUE_LABEL_GAP + renderer.getLineHeight(UI_10_FONT_ID);
  const int valueW = textWidth(renderer, UI_12_FONT_ID, value, EpdFontFamily::BOLD);
  const std::string visibleLabel = renderer.truncatedText(UI_10_FONT_ID, label, maxTextW);
  const int labelW = textWidth(renderer, UI_10_FONT_ID, visibleLabel.c_str());
  const int x = rightAnchored ? labelX - labelW : labelX;
  const int topY = centerY - totalH / 2;
  renderer.drawText(UI_12_FONT_ID, x + (labelW - valueW) / 2, topY, value, black, EpdFontFamily::BOLD);
  renderer.drawText(UI_10_FONT_ID, x, topY + valueLineH + STATS_VALUE_LABEL_GAP, visibleLabel.c_str(), black);
}

void drawIconLabel(const GfxRenderer& renderer, const uint8_t* icon, const int x, const int centerY, const char* label,
                   const int maxTextW, const bool rightAligned, const bool black) {
  const std::string visibleLabel = renderer.truncatedText(UI_10_FONT_ID, label, maxTextW);
  const int lineH = renderer.getLineHeight(UI_10_FONT_ID);
  const int labelW = textWidth(renderer, UI_10_FONT_ID, visibleLabel.c_str());
  const int iconX = rightAligned ? x - labelW - FOOTER_ICON_TEXT_GAP - FOOTER_ICON_SIZE : x;
  drawIcon(renderer, icon, iconX, centerY - FOOTER_ICON_SIZE / 2, FOOTER_ICON_SIZE, black);
  renderer.drawText(UI_10_FONT_ID, iconX + FOOTER_ICON_SIZE + FOOTER_ICON_TEXT_GAP, centerY - lineH / 2,
                    visibleLabel.c_str(), black);
}

int footerCenterY(const GfxRenderer& renderer, const Rect& coverRect) {
  const int hintsH = UITheme::getInstance().getMetrics().buttonHintsHeight;
  const int footerY = renderer.getScreenHeight() - std::max(hintsH, 40) - FOOTER_BOTTOM_GAP;
  return std::max(coverRect.y + coverRect.height + 120, footerY);
}

// Top of the footer stats: the book's title and chapter stop above it.
int footerTop(const GfxRenderer& renderer, const Rect& coverRect) {
  const int footerH = renderer.getLineHeight(UI_12_FONT_ID) + STATS_VALUE_LABEL_GAP +
                      std::max(renderer.getLineHeight(UI_10_FONT_ID), FOOTER_ICON_SIZE);
  return footerCenterY(renderer, coverRect) - footerH / 2;
}

// X4: total time and books read. X3 (which keeps time): streak and reader type, as in CrossInk.
void drawFooterStats(const GfxRenderer& renderer, const Rect& coverRect, const GlobalReadingStats& stats,
                     const bool black) {
  const int inset = contentInset(renderer);
  const int centerY = footerCenterY(renderer, coverRect);
  const int halfW = renderer.getScreenWidth() / 2;

  if (!gpio.deviceIsX3()) {
    char totalTime[32];
    char booksRead[16];
    BookReadingStats::formatDuration(stats.totalReadingSeconds, totalTime, sizeof(totalTime));
    snprintf(booksRead, sizeof(booksRead), "%lu", static_cast<unsigned long>(stats.completedBooks));
    const int maxTextW = std::max(1, halfW - inset * 2);
    drawFooterStat(renderer, coverRect.x, centerY, maxTextW, totalTime, tr(STR_STATS_TOTAL_READING_TIME_LBL), false,
                   black);
    drawFooterStat(renderer, renderer.getScreenWidth() - inset, centerY, maxTextW, booksRead,
                   tr(STR_STATS_COMPLETED_LBL), true, black);
    return;
  }

  char streak[48];
  ReadingStatsDateTime today;
  const uint16_t streakDays = getCurrentLocalReadingStatsDateTime(today) ? stats.currentReadingStreak(&today.date) : 0;
  if (streakDays > 0) {
    snprintf(streak, sizeof(streak), tr(STR_STATS_DAY_STREAK_FORMAT), static_cast<unsigned>(streakDays));
  } else {
    snprintf(streak, sizeof(streak), "%s", tr(STR_STATS_NO_STREAK));
  }
  const int maxTextW = std::max(1, halfW - inset - FOOTER_ICON_SIZE - FOOTER_ICON_TEXT_GAP);
  drawIconLabel(renderer, StreakIcon, coverRect.x, centerY, streak, maxTextW, false, black);

  static constexpr StrId READER_LABELS[] = {StrId::STR_STATS_MORNING_READER, StrId::STR_STATS_AFTERNOON_READER,
                                            StrId::STR_STATS_EVENING_READER, StrId::STR_STATS_NIGHT_READER};
  static const uint8_t* const READER_ICONS[] = {MorningReaderIcon, AfternoonReaderIcon, EveningReaderIcon,
                                                NightReaderIcon};
  const int bucket = dominantTimeOfDay(stats);
  const char* readerLabel = bucket < 0 ? tr(STR_STATS_NEW_READER) : I18N.get(READER_LABELS[bucket]);
  const uint8_t* readerIcon = bucket < 0 ? Book24Icon : READER_ICONS[bucket];
  drawIconLabel(renderer, readerIcon, renderer.getScreenWidth() - inset - PAIR_INWARD_SHIFT_X3, centerY, readerLabel,
                maxTextW, true, black);
}

void drawBookText(const GfxRenderer& renderer, const Rect& coverRect, const RecentBook& book,
                  const std::string& chapterTitle, const bool black) {
  const int textW = renderer.getScreenWidth() - contentInset(renderer) * 2;
  const char* title = book.title.empty() ? book.path.c_str() : book.title.c_str();
  const int lineH = renderer.getLineHeight(UI_12_FONT_ID);
  int textY = coverRect.y + coverRect.height + TITLE_TOP_GAP;
  for (const auto& line :
       renderer.wrappedText(UI_12_FONT_ID, title, textW, BOOK_TITLE_MAX_LINES, EpdFontFamily::BOLD)) {
    renderer.drawText(UI_12_FONT_ID, coverRect.x, textY, line.c_str(), black, EpdFontFamily::BOLD);
    textY += lineH;
  }
  const char* subtitle = chapterTitle.empty() ? book.author.c_str() : chapterTitle.c_str();
  if (subtitle[0] == '\0') return;
  textY += TITLE_CHAPTER_GAP;
  // At the larger UI Font Sizes two title and two chapter lines can reach the footer: drop lines.
  const int fitLines = (footerTop(renderer, coverRect) - textY) / std::max(1, lineH);
  const int chapterLines = std::min(BOOK_CHAPTER_MAX_LINES, fitLines);
  if (chapterLines <= 0) return;
  for (const auto& line : renderer.wrappedText(UI_12_FONT_ID, subtitle, textW, chapterLines)) {
    renderer.drawText(UI_12_FONT_ID, coverRect.x, textY, line.c_str(), black);
    textY += lineH;
  }
}
}  // namespace

void DashboardStats::load(const std::string& bookPath, const float progress, std::string chapter) {
  progressPercent = progress;
  chapterTitle = std::move(chapter);
  book = bookPath.empty() ? BookReadingStats{} : BookReadingStats::load(BookReadingStats::dirForBook(bookPath));
  global = GlobalReadingStats::load();
}

std::string DashboardTheme::chapterTitle(const Epub& epub) {
  const int spineIndex = EpubProgress::spineIndexFromCache(epub.getCachePath(), "DASH");
  if (spineIndex < 0 || spineIndex >= epub.getSpineItemsCount()) return {};
  const int tocIndex = epub.getSpineItem(spineIndex).tocIndex;
  return tocIndex >= 0 ? epub.getTocItem(tocIndex).title : std::string{};
}

std::string DashboardTheme::chapterTitle(const std::string& bookPath) {
  if (!FsHelpers::hasEpubExtension(bookPath)) return {};
  // Metadata only, from the book's cache; skipped when the book was never opened.
  if (EpubProgress::spineIndexFromCache(bookCachePath(bookPath), "DASH") < 0) return {};
  Epub epub(bookPath, "/.crosspoint");
  return epub.load(false, true) ? chapterTitle(epub) : std::string{};
}

Rect DashboardTheme::coverRect(const GfxRenderer& renderer, const Rect& content) {
  return coverRectForScreen(renderer, content);
}

void DashboardTheme::drawCover(const GfxRenderer& renderer, const Rect& content, const RecentBook* book) {
  const Rect cover = coverRectForScreen(renderer, content);
  if (book) {
    drawBookCover(renderer, cover, *book, Color::White);
  } else {
    renderer.drawRoundedRect(cover.x, cover.y, cover.width, cover.height, 1, COVER_CORNER_RADIUS, true);
  }
}

void DashboardTheme::drawHome(const GfxRenderer& renderer, const Rect& content, const RecentBook* book,
                              const DashboardStats& stats) {
  if (!book) return;
  const Rect cover = coverRectForScreen(renderer, content);
  drawDashboardStats(renderer, cover, stats, true);
  drawBookText(renderer, cover, *book, stats.chapterTitle, true);
  drawFooterStats(renderer, cover, stats.global, true);
}

// CrossInk's tab-shaped hints: four fixed slots, an unlabeled slot drawn as a short stub.
void DashboardTheme::drawButtonHints(GfxRenderer& renderer, const char* btn1, const char* btn2, const char* btn3,
                                     const char* btn4) const {
  const GfxRenderer::Orientation origOrientation = renderer.getOrientation();
  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  const int pageHeight = renderer.getScreenHeight();
  constexpr int buttonWidth = 80;
  constexpr int smallButtonHeight = 15;
  // Taller above the Small UI Font Size (UITheme::getMetrics()).
  const int buttonHeight = std::max(UITheme::getInstance().getMetrics().buttonHintsHeight, 40);
  constexpr int textYOffset = 7;
  static constexpr int X4_POSITIONS[] = {58, 146, 254, 342};
  static constexpr int X3_POSITIONS[] = {65, 157, 291, 383};
  const int* positions = renderer.getScreenWidth() > 500 ? X3_POSITIONS : X4_POSITIONS;
  const char* labels[] = {btn1, btn2, btn3, btn4};

  for (int i = 0; i < 4; i++) {
    const bool hasLabel = labels[i] != nullptr && labels[i][0] != '\0';
    const int h = hasLabel ? buttonHeight : smallButtonHeight;
    renderer.fillRoundedRect(positions[i], pageHeight - h, buttonWidth, h, BUTTON_CORNER_RADIUS, Color::White);
    renderer.drawRoundedRect(positions[i], pageHeight - h, buttonWidth, h, 1, BUTTON_CORNER_RADIUS, true, true, false,
                             false, true);
    if (!hasLabel) continue;
    const int labelW = textWidth(renderer, SMALL_FONT_ID, labels[i]);
    // At Small every label keeps CrossInk's placement, even one wider than its tab.
    if (sdFontSystem.uiFontSize() == 0 || labelW <= buttonWidth - 8) {
      const int textX = positions[i] + (buttonWidth - 1 - labelW) / 2;
      renderer.drawText(SMALL_FONT_ID, textX, pageHeight - buttonHeight + textYOffset, labels[i]);
    } else if (!drawShrunkLabel(renderer, SMALL_FONT_ID, labels[i], positions[i], buttonWidth,
                                pageHeight - buttonHeight + textYOffset, buttonWidth - 8)) {
      // Too wide even shrunk: wrap it inside the tab.
      drawHintLabel(renderer, SMALL_FONT_ID, labels[i], positions[i], buttonWidth, pageHeight - buttonHeight,
                    buttonHeight);
    }
  }
  renderer.setOrientation(origOrientation);
}

void DashboardTheme::drawSleepScreen(const GfxRenderer& renderer, const RecentBook& book, const DashboardStats& stats) {
  renderer.clearScreen(0x00);
  const Rect contentRect{0, DashboardMetrics::values.homeTopPadding, renderer.getScreenWidth(),
                         DashboardMetrics::values.homeCoverTileHeight};
  const Rect coverRect = coverRectForScreen(renderer, contentRect);
  drawBookCover(renderer, coverRect, book, Color::Black);
  drawDashboardStats(renderer, coverRect, stats, false);
  drawBookText(renderer, coverRect, book, stats.chapterTitle, false);
  drawFooterStats(renderer, coverRect, stats.global, false);
}

namespace {
// Width as CrossInk measures it: the glyphs' ink bounds. The renderer sums advances instead when
// the font has a fallback (the small font falls back to CJK), which is up to a pixel wider.
// Text outside ASCII keeps the renderer's measure, since its glyphs may come from the fallback.
int statusTextWidth(const GfxRenderer& renderer, const char* text) {
  for (const char* p = text; *p != '\0'; ++p) {
    if (static_cast<unsigned char>(*p) >= 0x80) return renderer.getTextWidth(UITheme::statusBarFontId(), text);
  }
  const auto it = renderer.getFontMap().find(UITheme::statusBarFontId());
  if (it == renderer.getFontMap().end()) return renderer.getTextWidth(UITheme::statusBarFontId(), text);
  int width = 0;
  int height = 0;
  it->second.getTextDimensions(text, &width, &height);
  return width;
}

// CrossInk's compact time left: "<1m", "45m", "2h", "1h 20m".
void formatCompactTimeLeft(const int seconds, char* out, const size_t outSize) {
  if (seconds < 60) {
    snprintf(out, outSize, "%s", tr(STR_TIME_LEFT_COMPACT_UNDER_MIN));
    return;
  }
  const int minutes = (seconds + 30) / 60;
  if (minutes < 60) {
    snprintf(out, outSize, tr(STR_TIME_LEFT_COMPACT_MIN), minutes);
  } else if (minutes % 60 == 0) {
    snprintf(out, outSize, tr(STR_TIME_LEFT_COMPACT_H), minutes / 60);
  } else {
    snprintf(out, outSize, tr(STR_TIME_LEFT_COMPACT_H_MIN), minutes / 60, minutes % 60);
  }
}
}  // namespace

void DashboardTheme::drawStatusBar(GfxRenderer& renderer, const float bookProgress, const int currentPage,
                                   const int pageCount, std::string title, const int paddingBottom,
                                   const int textYOffset, const bool /*fillMargin*/, const bool isPageBookmarked,
                                   const bool /*pageCountEstimated*/, const int timeLeftSeconds,
                                   const int stableCurrentPage, const int stablePageCount) const {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int statusFont = UITheme::statusBarFontId();
  int orientedMarginTop, orientedMarginRight, orientedMarginBottom, orientedMarginLeft;
  renderer.getOrientedViewableTRBL(&orientedMarginTop, &orientedMarginRight, &orientedMarginBottom,
                                   &orientedMarginLeft);
  const auto sb = SETTINGS.statusBarSpec();
  // Rounded panels also keep the side clusters out of their bottom corners (0 on the X3 and X4).
  const int corner = BoardConfig::ACTIVE.bottomCornerRadius != 0 ? BoardConfig::ACTIVE.bottomCornerRadius
                                                                 : BoardConfig::ACTIVE.cornerRadius;
  const int sideMarginLeft = std::max(orientedMarginLeft, corner);
  const int sideMarginRight = std::max(orientedMarginRight, corner);

  const int screenWidth = renderer.getScreenWidth();
  const int screenHeight = renderer.getScreenHeight();
  int textY = screenHeight - UITheme::getInstance().getStatusBarHeight() - orientedMarginBottom - paddingBottom - 4 +
              BoardConfig::ACTIVE.statusBarOffsetY;

  int rightClusterWidth = 0;
  const bool showStable = sb.showStablePageNumbers && stableCurrentPage > 0 && stablePageCount > 0;
  if (sb.showBookProgressPercent || sb.showChapterPageCount || showStable) {
    char progressStr[48];
    formatStatusProgress(progressStr, sizeof(progressStr), sb.showChapterPageCount, sb.showBookProgressPercent,
                         bookProgress, currentPage, pageCount, showStable ? stableCurrentPage : 0,
                         showStable ? stablePageCount : 0);
    rightClusterWidth = statusTextWidth(renderer, progressStr);
    renderer.drawText(statusFont, screenWidth - metrics.statusBarHorizontalMargin - sideMarginRight - rightClusterWidth,
                      textY, progressStr);
  }

  if (sb.showsProgressBar()) {
    const int progressBarMaxWidth = screenWidth - orientedMarginLeft - orientedMarginRight;
    const int progressBarY = screenHeight - orientedMarginBottom - sb.progressBarHeightPx - paddingBottom;
    const int barWidth = statusProgressFill(
        progressBarMaxWidth, sb.progressBarMode == CrossPointSettings::STATUS_BAR_PROGRESS_BAR::BOOK_PROGRESS,
        bookProgress, currentPage, pageCount);
    renderer.fillRect(orientedMarginLeft, progressBarY, barWidth, sb.progressBarHeightPx, true);
  }

  // Bookmark ribbon at the far left; the battery follows it.
  constexpr int bmIconW = 9;
  constexpr int bmIconH = 14;
  constexpr int bmIconGap = 4;
  constexpr int bmNotchDepth = 5;
  constexpr int statusItemGap = 8;
  const int leftClusterX = metrics.statusBarHorizontalMargin + sideMarginLeft + 1;
  int leftClusterWidth = isPageBookmarked ? (bmIconW + bmIconGap) : 0;
  if (isPageBookmarked) {
    const int bmX = leftClusterX;
    // +5 lines the ribbon up with the battery body, which sits 6 px below the text line.
    const int bmY = textY + (metrics.batteryHeight - bmIconH) / 2 + 5;
    renderer.fillRect(bmX, bmY, bmIconW, bmIconH, true);
    const int xNotch[3] = {bmX, bmX + bmIconW, bmX + bmIconW / 2};
    const int yNotch[3] = {bmY + bmIconH, bmY + bmIconH, bmY + bmIconH - bmNotchDepth};
    renderer.fillPolygon(xNotch, yNotch, 3, false);
  }

  if (sb.showBattery) {
    const int batteryX = leftClusterX + leftClusterWidth;
    const uint16_t percentage = powerManager.getBatteryPercentage();
    int batteryWidth = metrics.batteryWidth;
    if (sb.showBatteryPercent) {
      char batteryPercent[8];
      snprintf(batteryPercent, sizeof(batteryPercent), "%u%%", static_cast<unsigned>(percentage));
      renderer.drawText(statusFont, batteryX + batteryPercentSpacing + metrics.batteryWidth, textY, batteryPercent);
      batteryWidth += batteryPercentSpacing + statusTextWidth(renderer, batteryPercent);
    }
    const int iconY = textY + 6;
    drawBatteryOutline(renderer, batteryX, iconY, metrics.batteryWidth, metrics.batteryHeight);
    fillBatteryIcon(renderer, Rect{batteryX, iconY, metrics.batteryWidth, metrics.batteryHeight}, percentage);
    leftClusterWidth += batteryWidth;
  }

  if (sb.timeLeftMode != CrossPointSettings::TIME_LEFT_HIDE &&
      (timeLeftSeconds >= 0 || timeLeftSeconds == TIME_LEFT_CALCULATING)) {
    char timeLeft[24];
    if (timeLeftSeconds >= 0) {
      formatCompactTimeLeft(timeLeftSeconds, timeLeft, sizeof(timeLeft));
    } else {
      snprintf(timeLeft, sizeof(timeLeft), "%s", tr(STR_TIME_LEFT_CALCULATING));
    }
    const int gap = leftClusterWidth > 0 ? statusItemGap : 0;
    renderer.drawText(statusFont, leftClusterX + leftClusterWidth + gap, textY, timeLeft);
    leftClusterWidth += gap + statusTextWidth(renderer, timeLeft);
  }

  // Matcha's status bar clock (CrossInk has none here): next to the side clusters, as on other themes.
  if (sb.showsClock() && halClock.hasTime()) {
    char timeBuf[9];
    if (halClock.formatTime(timeBuf, sizeof(timeBuf), sb.clock12h)) {
      const int clockWidth = statusTextWidth(renderer, timeBuf);
      if (sb.clockMode == CrossPointSettings::STATUS_BAR_CLOCK_LEFT) {
        const int gap = leftClusterWidth > 0 ? statusItemGap : 0;
        renderer.drawText(statusFont, leftClusterX + leftClusterWidth + gap, textY, timeBuf);
        leftClusterWidth += gap + clockWidth;
      } else {
        const int gap = rightClusterWidth > 0 ? statusItemGap : 0;
        renderer.drawText(
            statusFont,
            screenWidth - metrics.statusBarHorizontalMargin - sideMarginRight - rightClusterWidth - gap - clockWidth,
            textY, timeBuf);
        rightClusterWidth += gap + clockWidth;
      }
    }
  }

  if (!title.empty()) {
    textY -= textYOffset;
    // Center the title on the screen, or in the space between the side clusters when it does not fit.
    const int renderableWidth =
        screenWidth - (metrics.statusBarHorizontalMargin * 2) - orientedMarginLeft - orientedMarginRight;
    const int titleMarginLeft = leftClusterWidth + 30;
    const int titleMarginRight = rightClusterWidth + 30;
    int titleMarginLeftAdjusted = std::max(titleMarginLeft, titleMarginRight);
    int availableTitleSpace = renderableWidth - 2 * titleMarginLeftAdjusted;
    int titleWidth = statusTextWidth(renderer, title.c_str());
    if (titleWidth > availableTitleSpace) {
      availableTitleSpace = renderableWidth - titleMarginLeft - titleMarginRight;
      titleMarginLeftAdjusted = titleMarginLeft;
    }
    if (titleWidth > availableTitleSpace) {
      title = renderer.truncatedText(statusFont, title.c_str(), availableTitleSpace);
      titleWidth = statusTextWidth(renderer, title.c_str());
    }
    renderer.drawText(statusFont,
                      titleMarginLeftAdjusted + metrics.statusBarHorizontalMargin + orientedMarginLeft +
                          (availableTitleSpace - titleWidth) / 2,
                      textY, title.c_str());
  }
}
