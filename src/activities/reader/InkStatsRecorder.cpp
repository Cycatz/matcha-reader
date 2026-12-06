#include "InkStatsRecorder.h"

#include <Arduino.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>

#include <algorithm>
#include <limits>

// CrossInk's thresholds (EpubReaderActivity in CrossInk 1.4): a page shown 2 s or more counts as
// turned; its time counts as reading up to the idle limit; forward pages of 2 s up to that limit
// feed the pace, except the first after an open, a jump or a back turn.
namespace {
constexpr uint32_t MIN_PAGE_MS = 2000;
constexpr uint32_t MIN_PACE_SECONDS = 2;
constexpr uint32_t IDLE_SECONDS = 5 * 60;  // CrossInk's default idle threshold
constexpr uint16_t MIN_STORED_PACE_SAMPLES = 3;
constexpr uint16_t MIN_SESSION_PACE_SAMPLES = 10;
constexpr uint16_t SLOWER_RECOVERY_SAMPLES = 10;
constexpr uint32_t SLOWER_RECOVERY_PERCENT = 110;
constexpr uint16_t FASTER_RECOVERY_SAMPLES = 15;
constexpr uint32_t FASTER_RECOVERY_PERCENT = 90;
constexpr uint32_t PROGRESS_FLOOR_PERCENT = 90;

uint32_t addCapped(const uint32_t a, const uint32_t b) {
  return a > std::numeric_limits<uint32_t>::max() - b ? std::numeric_limits<uint32_t>::max() : a + b;
}
}  // namespace

void InkStatsRecorder::start(const std::string& statsDir) {
  std::lock_guard<std::mutex> lock(mutex);
  dir = statsDir;
  if (dir.empty()) return;
  book = BookReadingStats::load(dir);
  global = GlobalReadingStats::load();
  hasSessionStart = getCurrentLocalReadingStatsDateTime(sessionStart);
  paceWarmup = true;
  dirty = false;
  pageShownMs = 0;
  turnAtMs.store(0, std::memory_order_relaxed);
  pageProgressBp = -1;
  pageChapter = -1;
  pagesLeft = 0.0f;
  sessionSeconds = 0;
  paceSampleSeconds = 0;
  paceSampleCount = 0;
}

void InkStatsRecorder::noteTurnPressed() { turnAtMs.store(millis() | 1, std::memory_order_release); }

bool InkStatsRecorder::paceSeconds(uint16_t& seconds) const {
  if (paceSampleCount >= MIN_SESSION_PACE_SAMPLES && paceSampleSeconds > 0) {
    const uint32_t avg = (paceSampleSeconds + paceSampleCount / 2) / paceSampleCount;
    seconds = static_cast<uint16_t>(std::min<uint32_t>(avg, UINT16_MAX));
    return seconds > 0;
  }
  if (book.avgSecondsPerForwardPage > 0 && book.paceSampleCount >= MIN_STORED_PACE_SAMPLES) {
    seconds = book.avgSecondsPerForwardPage;
    return true;
  }
  seconds = 0;
  return false;
}

// The open page's time up to endMs counts as reading when under the idle limit.
void InkStatsRecorder::addPageTime(const uint32_t endMs) {
  const uint32_t seconds = (endMs - pageShownMs) / 1000;
  if (seconds > 0 && seconds <= IDLE_SECONDS) {
    sessionSeconds = addCapped(sessionSeconds, seconds);
    dirty = true;
  }
}

void InkStatsRecorder::onPageShown(const bool forwardTurn, const int progressBp, const int chapter,
                                   const float pagesLeftNow) {
  std::lock_guard<std::mutex> lock(mutex);
  if (dir.empty()) return;
  const uint32_t now = millis();
  const uint32_t turnAt = turnAtMs.exchange(0, std::memory_order_acq_rel);
  pagesLeft = pagesLeftNow;
  // The same page drawn again (a menu closed, a refresh, a status update): it is still being read.
  if (!forwardTurn && turnAt == 0 && pageShownMs != 0 && progressBp == pageProgressBp && chapter == pageChapter) {
    return;
  }
  const bool leftChapter = chapter != pageChapter;
  if (pageShownMs != 0) {
    const uint32_t end = turnAt != 0 && turnAt - pageShownMs <= now - pageShownMs ? turnAt : now;
    const uint32_t elapsedMs = end - pageShownMs;
    const uint32_t seconds = elapsedMs / 1000;
    addPageTime(end);
    if (forwardTurn && elapsedMs >= MIN_PAGE_MS) {
      if (leftChapter) {
        // No sample; the warmup still waits for the next one.
      } else if (paceWarmup) {
        paceWarmup = false;
      } else if (seconds >= MIN_PACE_SECONDS && seconds <= IDLE_SECONDS) {
        if (paceSampleCount < UINT16_MAX) {
          paceSampleSeconds = addCapped(paceSampleSeconds, seconds);
          paceSampleCount++;
        }
        book.recordForwardPageRead(seconds);
        // A session pace well off the stored one replaces it, as in CrossInk.
        uint16_t sessionAvg = 0;
        if (book.avgSecondsPerForwardPage > 0 && paceSampleCount >= MIN_SESSION_PACE_SAMPLES &&
            paceSeconds(sessionAvg)) {
          const uint32_t stored = book.avgSecondsPerForwardPage;
          if ((paceSampleCount >= SLOWER_RECOVERY_SAMPLES &&
               sessionAvg >= (stored * SLOWER_RECOVERY_PERCENT + 99) / 100) ||
              (paceSampleCount >= FASTER_RECOVERY_SAMPLES && sessionAvg <= stored * FASTER_RECOVERY_PERCENT / 100)) {
            book.avgSecondsPerForwardPage = sessionAvg;
          }
        }
      }
      book.totalPagesTurned++;
      global.totalPagesTurned++;
      dirty = true;
    }
  }
  // A page reached without a forward turn (back, a jump, a relayout): its next sample is skipped.
  if (!forwardTurn) paceWarmup = true;
  pageProgressBp = progressBp;
  pageChapter = chapter;
  pageShownMs = now == 0 ? 1 : now;
}

bool InkStatsRecorder::timeLeftSeconds(uint32_t& seconds) const {
  seconds = 0;
  uint16_t pace = 0;
  if (!paceSeconds(pace)) return false;
  uint32_t paceEstimate = 0;
  if (pagesLeft > 0.0f) {
    paceEstimate = static_cast<uint32_t>(std::min(pagesLeft * pace + 0.5f, 4294967040.0f));
  }
  // From the reading time so far and the share of the book read.
  uint32_t progressEstimate = 0;
  const int bp = pageProgressBp;
  if (bp > 0 && bp < 10000 && book.totalReadingSeconds >= 120) {
    const float progress = static_cast<float>(bp) / 10000.0f;
    const float estimate = static_cast<float>(book.totalReadingSeconds) * (1.0f - progress) / progress;
    progressEstimate = static_cast<uint32_t>(std::min(estimate + 0.5f, 4294967040.0f));
  }
  if (paceEstimate == 0) {
    seconds = progressEstimate;
  } else if (progressEstimate > 0) {
    const uint32_t floorSeconds = static_cast<uint32_t>(
        std::min<uint64_t>((static_cast<uint64_t>(progressEstimate) * PROGRESS_FLOOR_PERCENT + 99) / 100, UINT32_MAX));
    seconds = std::max(paceEstimate, floorSeconds);
  } else {
    seconds = paceEstimate;
  }
  return seconds > 0;
}

void InkStatsRecorder::commit() {
  std::lock_guard<std::mutex> lock(mutex);
  if (dir.empty()) return;
  if (pageShownMs != 0) {
    addPageTime(millis());
    pageShownMs = 0;
  }
  if (!dirty) return;
  const uint32_t elapsed = sessionSeconds;
  // Under 1 min is not a session; under 10 s is not reading time.
  if (elapsed >= 60) {
    book.sessionCount++;
    global.totalSessions++;
  }
  if (elapsed >= 10) {
    book.totalReadingSeconds = addCapped(book.totalReadingSeconds, elapsed);
    global.totalReadingSeconds = addCapped(global.totalReadingSeconds, elapsed);
    if (hasSessionStart) {
      book.recordReadingSpan(sessionStart, elapsed);
      global.recordReadingSpan(sessionStart, elapsed);
      if (elapsed >= 120 && !book.startDateManual && !book.startDate.isValid()) book.startDate = sessionStart.date;
    }
  }
  // Finishing is written by BookReadingStats::markFinished while the book is open; take it, and
  // the manual dates, from the card so this save does not undo them.
  {
    const BookReadingStats disk = BookReadingStats::load(dir);
    book.isCompleted = disk.isCompleted;
    book.finishedDate = disk.finishedDate;
    book.finishedDateManual = disk.finishedDateManual;
    if (disk.startDateManual) {
      book.startDateManual = true;
      book.startDate = disk.startDate;
    }
  }
  // Without the card's books-read total, saving would write a stale one: skip the global file.
  bool saveGlobal = false;
  if (auto disk = makeUniqueNoThrow<GlobalReadingStats>()) {
    *disk = GlobalReadingStats::load();
    global.completedBooks = disk->completedBooks;
    saveGlobal = true;
  } else {
    LOG_ERR("STATS", "OOM: global stats; not saved this time");
  }
  uint32_t timeLeft = 0;
  book.estimatedTimeLeftSeconds = !book.isCompleted && timeLeftSeconds(timeLeft) ? timeLeft : 0;
  Storage.mkdir(dir.c_str());
  book.save(dir);
  if (saveGlobal) global.save();
  dirty = false;
  sessionSeconds = 0;
  paceSampleSeconds = 0;
  paceSampleCount = 0;
  hasSessionStart = getCurrentLocalReadingStatsDateTime(sessionStart);
}

void InkStatsRecorder::snapshot(BookReadingStats& bookOut, GlobalReadingStats& globalOut) {
  std::lock_guard<std::mutex> lock(mutex);
  bookOut = book;
  globalOut = global;
}
