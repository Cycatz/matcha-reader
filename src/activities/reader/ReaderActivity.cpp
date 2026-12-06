#include "ReaderActivity.h"

#include <FontCacheManager.h>
#include <FsHelpers.h>
#include <HalStorage.h>
#include <MangaPanel.h>
#include <Memory.h>

#include <algorithm>
#include <cstdio>
#include <limits>

#include "BookStats.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "EpubReaderActivity.h"
#include "MangaReaderActivity.h"
#include "ReaderUtils.h"
#include "RecentBooksStore.h"
#include "SdCardFontSystem.h"
#include "XtcReaderActivity.h"
#include "activities/util/BmpViewerActivity.h"
#include "components/SyncedPositionPrompt.h"
#include "util/BookProgress.h"
#include "util/PluginEvents.h"
#include "util/RemoteProgress.h"

ReaderActivity::ReaderActivity(const char* name, GfxRenderer& renderer, MappedInputManager& mappedInput,
                               std::string bookPath, const bool allowFastInitialRefresh)
    : Activity(name, renderer, mappedInput), bookPath(std::move(bookPath)), pagesUntilFullRefresh(0) {
  if (allowFastInitialRefresh) {
    const int refreshFrequency = SETTINGS.getRefreshFrequency();
    pagesUntilFullRefresh = refreshFrequency > 1 ? refreshFrequency : 2;
  }
}

std::unique_ptr<Activity> ReaderActivity::create(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                                 std::string path, bool allowFastInitialRefresh) {
  if (manga::MangaBook::isMangaFolder(path)) {
    return makeUniqueNoThrow<MangaReaderActivity>(renderer, mappedInput, std::move(path));
  }

  if (FsHelpers::hasImageExtension(path)) {
    return makeUniqueNoThrow<BmpViewerActivity>(renderer, mappedInput, std::move(path));
  }

  if (FsHelpers::hasXtcExtension(path)) {
    return makeUniqueNoThrow<XtcReaderActivity>(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
  }

  // EPUB, and TXT/Markdown too: those are converted to HTML and read through the EPUB pipeline.
  return makeUniqueNoThrow<EpubReaderActivity>(renderer, mappedInput, std::move(path), allowFastInitialRefresh);
}

void ReaderActivity::notePageTurn(const bool forward, const bool succeeded) {
  sessionReporter.noteTurn(forward, succeeded);
  paceForwardPending.store(forward && succeeded, std::memory_order_release);
  // CrossInk times a page up to the key press, not to the next page's render.
  if (succeeded) inkTurnAtMs.store(millis() | 1, std::memory_order_release);
}

// The one place every reader here reports a page reaching the panel -- horizontal and vertical
// EPUB pages, XTC pages, the end-of-book screen -- so the reading session is fed from this point
// rather than from each render path.
void ReaderActivity::markPageRendered() {
  pageRendered.store(true, std::memory_order_release);
  const int progressBp = getProgressBasisPoints();
  sessionReporter.pageRendered(progressBp);
  // A forward page counts toward the reading speed when it was on screen between 2 s and 30 min,
  // the reading session's own bounds: shorter is skimming, longer is the reader away.
  const uint32_t now = millis();
  const bool forwardTurn = paceForwardPending.exchange(false, std::memory_order_acq_rel);
  if (!hasTextProgress()) {
    recordInkPage(forwardTurn, -1);
    paceHasAnchor = false;
    return;
  }
  recordInkPage(forwardTurn, progressBp);
  if (forwardTurn && paceHasAnchor) {
    const uint32_t seconds = (now - paceAnchorMs) / 1000;
    if (seconds >= 2 && seconds <= 1800) readingPace.addPage(seconds, progressBp - paceAnchorBp);
  }
  paceAnchorMs = now;
  paceAnchorBp = progressBp;
  paceHasAnchor = true;
}

void ReaderActivity::onEnter() {
  Activity::onEnter();

  // Heap ledger for field crash reports: free vs largest block distinguishes a
  // leak (free falls) from fragmentation (free stable, largest collapses).
  LOG_INF("MEM", "reader enter: free=%u max_block=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  if (!Storage.exists(bookPath.c_str())) {
    LOG_ERR("READER", "File does not exist: %s", bookPath.c_str());
    finish();
    return;
  }

  // Clear remembered book after opening it
  if (!APP_STATE.openEpubPath.empty()) {
    APP_STATE.openEpubPath.clear();
    APP_STATE.saveToFile();
  }

  sdFontSystem.ensureLoaded(renderer);
  if (!loadBook()) {
    if (!handleLoadFailure()) finish();
    return;
  }

  readingSessionStartMs = millis();
  enterPercent = loadOwnBookProgress(bookPath);
  onReaderEnter();
  startInkStats();
  BookStats::recordOpen(bookPath.c_str());
  requestUpdate();
}

// The book is only remembered once a page has actually reached the panel. Recording it in
// onEnter() meant a book that cannot be rendered was reopened on every wake (upstream #3724).
void ReaderActivity::rememberBookOnceRendered() {
  if (bookRemembered || !pageRendered.load(std::memory_order_acquire)) return;
  bookRemembered = true;
  APP_STATE.openEpubPath = bookPath;
  APP_STATE.saveToFile();
  RECENT_BOOKS.addBook(bookPath, getBookTitle(), getBookAuthor(), getBookThumbBmpPath());
  const pluginevents::Var openVars[] = {{"book", bookPath.c_str()}};
  pluginevents::emit(pluginevents::Event::ReaderOpen, openVars, 1);
}

void ReaderActivity::onExit() {
  Activity::onExit();
  ReaderUtils::flushReadingStats(readingSessionStartMs, true, hasBook() ? bookPath.c_str() : nullptr,
                                 hasBook() ? getBookLanguage() : nullptr);
  // The book's CJK companion policy ends with the book: Home asks again, at the UI size, if a
  // title on screen needs one. Cleared before onReaderExit(), whose font restore would otherwise
  // reload the companion at the reader size only for it to be dropped here.
  {
    RenderLock lock;
    sdFontSystem.setCjkFallbackNeeded(renderer, CjkScript::None);
  }
  // Before onReaderExit(): it releases the book (and may move a finished one), after which
  // neither the session's document id nor the exit percentage can be computed.
  flushReaderSession();
  const ScreenshotInfo exitInfo = hasBook() ? getScreenshotInfo() : ScreenshotInfo{};
  const bool hadBook = hasBook();
  onReaderExit();
  // Read from the saved progress, as on entry, so a book opened without moving compares equal.
  if (hadBook) remoteProgress::readHere(bookPath, enterPercent, loadOwnBookProgress(bookPath));

  // Keep rebuildable font buffers from pinning the heap between reading sessions.
  if (auto* fontCache = renderer.getFontCacheManager()) {
    fontCache->releaseAllFontMemory();
  }

  LOG_INF("MEM", "reader exit: free=%u max_block=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());

  // The session was flushed above, so its final progress is durable before a subscriber can act
  // on the exit notification. A book that never opened has no exit to report.
  if (hadBook && pluginevents::anySubscriber(pluginevents::Event::ReaderExit)) {
    char percent[8];
    char endPercent[8];
    snprintf(percent, sizeof(percent), "%d", exitInfo.progressPercent);
    snprintf(endPercent, sizeof(endPercent), "%d", exitInfo.endProgressPercent);
    const pluginevents::Var vars[] = {{"book", bookPath.c_str()}, {"percent", percent}, {"end_percent", endPercent}};
    pluginevents::emit(pluginevents::Event::ReaderExit, vars, 3);
  }

  renderer.setOrientation(GfxRenderer::Orientation::Portrait);
  APP_STATE.readerActivityLoadCount = 0;
  APP_STATE.saveToFile();
  endOfBookOptions.reset();
  endOfBookOptionsReady.store(false, std::memory_order_release);
}

void ReaderActivity::prepareForSleep() { flushReaderSession(); }

void ReaderActivity::flushReaderSession() {
  commitInkStats();
  sessionReporter.flush(bookPath, bookPath);
  const std::string pacePath = paceFilePath();
  if (!pacePath.empty()) readingPace.save(pacePath);
}

void ReaderActivity::loop() {
  if (handleLoadFailureInput()) return;
  if (!hasBook()) {
    finish();
    return;
  }
  // The end-of-book screen is not reading: what came before it is recorded, its own time is not.
  ReaderUtils::flushReadingStats(readingSessionStartMs, isAtEndOfBook(), bookPath.c_str(), getBookLanguage(),
                                 isAtEndOfBook());
  // Here rather than in each format's readerLoop(): every reader routes through this, and the
  // write it defers (APP_STATE + Recent Books) belongs on the loop task, not the render task.
  rememberBookOnceRendered();
  // Once per open, after the first page is up; enterPercent is this reader's own saved progress.
  if (!syncedPositionOffered && pageRendered.load(std::memory_order_acquire) && !isAtEndOfBook()) {
    syncedPositionOffered = true;
    if (SyncedPositionPrompt::offer(*this, renderer, mappedInput, bookPath, syncedPositionPercent(), [this] {
          if (writeSyncedPosition()) activityManager.goToReader(bookPath);  // reopens there
        })) {
      return;
    }
  }
  readerLoop();
}

void ReaderActivity::clearEndOfBookOptionsIfNeeded() {
  if (isAtEndOfBook() || !endOfBookOptionsReady.load(std::memory_order_acquire)) return;
  RenderLock lock{RenderLock::Try{}};
  if (!lock.held()) return;
  endOfBookOptionsReady.store(false, std::memory_order_release);
  endOfBookOptions.reset();
}

bool ReaderActivity::handleBackNavigation() {
  return ReaderUtils::handleBackNavigation(mappedInput, activityManager, bookPath.c_str(),
                                           {this, [](void* ctx) { static_cast<ReaderActivity*>(ctx)->onGoHome(); }});
}

bool ReaderActivity::endOfBookMenuActive() const {
  return isAtEndOfBook() && endOfBookOptionsReady.load(std::memory_order_acquire) && endOfBookOptions->menuActive();
}

bool ReaderActivity::handleEndOfBookMenu(const bool suppressConfirmRelease) {
  if (!endOfBookMenuActive() || suppressConfirmRelease) return false;

  std::string openPath;
  switch (endOfBookOptions->handleMenuInput(mappedInput, &openPath)) {
    case EndOfBookOptions::Action::OpenBook:
      activityManager.goToReader(openPath);
      return true;
    case EndOfBookOptions::Action::GoHome:
      onGoHome();
      return true;
    case EndOfBookOptions::Action::LastPage:
      onReturnFromEndOfBook();
      requestUpdate();
      return true;
    case EndOfBookOptions::Action::Redraw:
      requestUpdate();
      return true;
    case EndOfBookOptions::Action::None:
      return false;
  }
  return false;
}

bool ReaderActivity::handleEndOfBookPageTurn(const bool prevTriggered, const bool nextTriggered) {
  if (!isAtEndOfBook()) return false;
  if (endOfBookMenuActive()) return true;
  if (nextTriggered) {
    onGoHome();
  } else if (prevTriggered) {
    onReturnFromEndOfBook();
    requestUpdate();
  }
  return true;
}

bool ReaderActivity::renderEndOfBook(const char* logTag) {
  if (!isAtEndOfBook()) return false;
  if (!endOfBookOptions) {
    endOfBookOptions = makeUniqueNoThrow<EndOfBookOptions>(renderer);
    if (!endOfBookOptions) LOG_ERR(logTag, "OOM: EndOfBookOptions");
  }
  // A selection move repaints the button row on the frame already in the buffer.
  if (endOfBookOptions && endOfBookOptions->repaintSelection(renderer)) {
    renderer.displayBuffer();
    return true;
  }
  renderer.clearScreen();
  if (endOfBookOptions) {
    // Only the first render loads: the cover check reads the SD card, and every redraw comes here.
    if (!endOfBookOptions->menuActive()) {
      // The stamp counts the read up to this screen, so its last minutes go in first.
      ReaderUtils::flushReadingStats(readingSessionStartMs, true, bookPath.c_str(), getBookLanguage(), true);
      endOfBookOptions->loadOnce(bookPath, getBookTitle(), getBookLanguage(),
                                 prepareEndOfBookCover(EndOfBookOptions::COVER_HEIGHT));
    }
    // Release-publish AFTER loadOnce() so the main task's acquire load can't
    // observe an object whose names/selector are still being populated.
    endOfBookOptionsReady.store(true, std::memory_order_release);
    endOfBookOptions->render(renderer, mappedInput);
  }
  renderer.displayBuffer();
  // Credits the last page's dwell and brings the session's progress to the end of the book.
  markPageRendered();
  return true;
}

bool ReaderActivity::handleForcedRefresh() {
  {
    RenderLock lock(*this);
    pagesUntilFullRefresh = 1;
    forcedRefreshPending = true;
  }
  requestUpdate();
  return true;
}

// CrossInk's reading stats, with its thresholds (EpubReaderActivity in CrossInk 1.4): a page shown 2 s
// or more counts as turned; its time counts as reading up to the idle limit; forward pages of 2 s up to
// that limit feed the pace, except the first after an open, a jump or a back turn.
namespace {
constexpr uint32_t INK_MIN_PAGE_MS = 2000;
constexpr uint32_t INK_MIN_PACE_SECONDS = 2;
constexpr uint32_t INK_IDLE_SECONDS = 5 * 60;  // CrossInk's default idle threshold
constexpr uint16_t INK_MIN_STORED_PACE_SAMPLES = 3;
constexpr uint16_t INK_MIN_SESSION_PACE_SAMPLES = 10;
constexpr uint16_t INK_SLOWER_RECOVERY_SAMPLES = 10;
constexpr uint32_t INK_SLOWER_RECOVERY_PERCENT = 110;
constexpr uint16_t INK_FASTER_RECOVERY_SAMPLES = 15;
constexpr uint32_t INK_FASTER_RECOVERY_PERCENT = 90;
constexpr uint32_t INK_PROGRESS_FLOOR_PERCENT = 90;

uint32_t addCapped(const uint32_t a, const uint32_t b) {
  return a > std::numeric_limits<uint32_t>::max() - b ? std::numeric_limits<uint32_t>::max() : a + b;
}
}  // namespace

void ReaderActivity::startInkStats() {
  std::lock_guard<std::mutex> lock(inkStatsMutex);
  inkStatsDir = statsDirPath();
  if (inkStatsDir.empty()) return;
  inkBook = BookReadingStats::load(inkStatsDir);
  inkGlobal = GlobalReadingStats::load();
  inkHasSessionStart = getCurrentLocalReadingStatsDateTime(inkSessionStart);
  inkPaceWarmup = true;
  inkPageShownMs = 0;
  inkPageProgressBp = -1;
  inkSessionSeconds = 0;
  inkPaceSampleSeconds = 0;
  inkPaceSampleCount = 0;
}

bool ReaderActivity::inkPaceSeconds(uint16_t& seconds) const {
  if (inkPaceSampleCount >= INK_MIN_SESSION_PACE_SAMPLES && inkPaceSampleSeconds > 0) {
    const uint32_t avg = (inkPaceSampleSeconds + inkPaceSampleCount / 2) / inkPaceSampleCount;
    seconds = static_cast<uint16_t>(std::min<uint32_t>(avg, UINT16_MAX));
    return seconds > 0;
  }
  if (inkBook.avgSecondsPerForwardPage > 0 && inkBook.paceSampleCount >= INK_MIN_STORED_PACE_SAMPLES) {
    seconds = inkBook.avgSecondsPerForwardPage;
    return true;
  }
  seconds = 0;
  return false;
}

// Render task, once per page that reaches the panel.
void ReaderActivity::recordInkPage(const bool forwardTurn, const int progressBp) {
  std::lock_guard<std::mutex> lock(inkStatsMutex);
  if (inkStatsDir.empty()) return;
  const uint32_t now = millis();
  const uint32_t turnAt = inkTurnAtMs.exchange(0, std::memory_order_acq_rel);
  const int chapter = statsChapterIndex();
  // The same page drawn again (a menu closed, a refresh, a status update): it is still being read.
  if (!forwardTurn && turnAt == 0 && inkPageShownMs != 0 && progressBp == inkPageProgressBp &&
      chapter == inkPageChapter) {
    return;
  }
  const bool leftChapter = chapter != inkPageChapter;
  if (inkPageShownMs != 0) {
    const uint32_t end = turnAt != 0 && turnAt - inkPageShownMs <= now - inkPageShownMs ? turnAt : now;
    const uint32_t elapsedMs = end - inkPageShownMs;
    const uint32_t seconds = elapsedMs / 1000;
    if (seconds > 0 && seconds <= INK_IDLE_SECONDS) inkSessionSeconds = addCapped(inkSessionSeconds, seconds);
    if (forwardTurn && elapsedMs >= INK_MIN_PAGE_MS) {
      if (leftChapter) {
        // No sample; the warmup still waits for the next one.
      } else if (inkPaceWarmup) {
        inkPaceWarmup = false;
      } else if (seconds >= INK_MIN_PACE_SECONDS && seconds <= INK_IDLE_SECONDS) {
        if (inkPaceSampleCount < UINT16_MAX) {
          inkPaceSampleSeconds = addCapped(inkPaceSampleSeconds, seconds);
          inkPaceSampleCount++;
        }
        inkBook.recordForwardPageRead(seconds);
        // A session pace well off the stored one replaces it, as in CrossInk.
        uint16_t sessionAvg = 0;
        if (inkBook.avgSecondsPerForwardPage > 0 && inkPaceSampleCount >= INK_MIN_SESSION_PACE_SAMPLES &&
            inkPaceSeconds(sessionAvg)) {
          const uint32_t stored = inkBook.avgSecondsPerForwardPage;
          if ((inkPaceSampleCount >= INK_SLOWER_RECOVERY_SAMPLES &&
               sessionAvg >= (stored * INK_SLOWER_RECOVERY_PERCENT + 99) / 100) ||
              (inkPaceSampleCount >= INK_FASTER_RECOVERY_SAMPLES &&
               sessionAvg <= stored * INK_FASTER_RECOVERY_PERCENT / 100)) {
            inkBook.avgSecondsPerForwardPage = sessionAvg;
          }
        }
      }
      inkBook.totalPagesTurned++;
      inkGlobal.totalPagesTurned++;
    }
  }
  // A page reached without a forward turn (back, a jump, a relayout): its next sample is skipped.
  if (!forwardTurn) inkPaceWarmup = true;
  inkPageProgressBp = progressBp;
  inkPageChapter = chapter;
  inkPageShownMs = now == 0 ? 1 : now;
}

bool ReaderActivity::inkTimeLeftSeconds(const float pages, const int bp, uint32_t& seconds) const {
  seconds = 0;
  uint16_t pace = 0;
  if (!inkPaceSeconds(pace)) return false;
  uint32_t paceEstimate = 0;
  if (pages > 0.0f) {
    paceEstimate = static_cast<uint32_t>(std::min(pages * pace + 0.5f, 4294967040.0f));
  }
  // From the reading time so far and the share of the book read.
  uint32_t progressEstimate = 0;
  if (bp > 0 && bp < 10000 && inkBook.totalReadingSeconds >= 120) {
    const float progress = static_cast<float>(bp) / 10000.0f;
    const float estimate = static_cast<float>(inkBook.totalReadingSeconds) * (1.0f - progress) / progress;
    progressEstimate = static_cast<uint32_t>(std::min(estimate + 0.5f, 4294967040.0f));
  }
  if (paceEstimate == 0) {
    seconds = progressEstimate;
  } else if (progressEstimate > 0) {
    const uint32_t floorSeconds = static_cast<uint32_t>(std::min<uint64_t>(
        (static_cast<uint64_t>(progressEstimate) * INK_PROGRESS_FLOOR_PERCENT + 99) / 100, UINT32_MAX));
    seconds = std::max(paceEstimate, floorSeconds);
  } else {
    seconds = paceEstimate;
  }
  return seconds > 0;
}

// Loop task: on exit, before sleep and before a sync. Commits the session so far, as CrossInk does on
// exit; a later call starts from zero, so nothing is counted twice.
void ReaderActivity::commitInkStats() {
  if (!hasBook()) return;
  // Read before the stats lock: the render task takes that lock while it may hold the book.
  const bool atEnd = isAtEndOfBook();
  const int bp = hasTextProgress() ? getProgressBasisPoints() : -1;
  float pagesLeft = 0.0f;
  if (!remainingBookPages(pagesLeft)) pagesLeft = 0.0f;
  std::lock_guard<std::mutex> lock(inkStatsMutex);
  if (inkStatsDir.empty()) return;
  if (inkPageShownMs != 0) {
    const uint32_t seconds = (millis() - inkPageShownMs) / 1000;
    if (seconds > 0 && seconds <= INK_IDLE_SECONDS) inkSessionSeconds = addCapped(inkSessionSeconds, seconds);
    inkPageShownMs = millis() | 1;
  }
  const uint32_t elapsed = inkSessionSeconds;
  // Under 1 min is not a session; under 10 s is not reading time.
  if (elapsed >= 60) {
    inkBook.sessionCount++;
    inkGlobal.totalSessions++;
  }
  if (elapsed >= 10) {
    inkBook.totalReadingSeconds = addCapped(inkBook.totalReadingSeconds, elapsed);
    inkGlobal.totalReadingSeconds = addCapped(inkGlobal.totalReadingSeconds, elapsed);
    if (inkHasSessionStart) {
      inkBook.recordReadingSpan(inkSessionStart, elapsed);
      inkGlobal.recordReadingSpan(inkSessionStart, elapsed);
      if (elapsed >= 120 && !inkBook.startDateManual && !inkBook.startDate.isValid()) {
        inkBook.startDate = inkSessionStart.date;
      }
    }
  }
  // Matcha finishes a book by reaching its end; CrossInk asks there. Either way it counts once.
  if (atEnd && !inkBook.isCompleted) {
    inkBook.isCompleted = true;
    ReadingStatsDateTime now;
    if (!inkBook.finishedDateManual && getCurrentLocalReadingStatsDateTime(now)) inkBook.finishedDate = now.date;
    inkGlobal.completedBooks++;
  }
  uint32_t timeLeft = 0;
  inkBook.estimatedTimeLeftSeconds = !inkBook.isCompleted && inkTimeLeftSeconds(pagesLeft, bp, timeLeft) ? timeLeft : 0;
  Storage.mkdir(inkStatsDir.c_str());
  inkBook.save(inkStatsDir);
  inkGlobal.save();
  inkSessionSeconds = 0;
  inkPaceSampleSeconds = 0;
  inkPaceSampleCount = 0;
  inkHasSessionStart = getCurrentLocalReadingStatsDateTime(inkSessionStart);
}

void ReaderActivity::readingStatsSnapshot(BookReadingStats& book, GlobalReadingStats& global) {
  std::lock_guard<std::mutex> lock(inkStatsMutex);
  book = inkBook;
  global = inkGlobal;
}
