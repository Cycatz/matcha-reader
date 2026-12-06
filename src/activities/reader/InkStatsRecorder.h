#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "BookReadingStats.h"
#include "GlobalReadingStats.h"

// CrossInk's reading stats (the Dashboard theme shows them): per book in stats_v5.bin under
// BookReadingStats::dirForBook(), all books in /.crosspoint/global_stats.bin. Same files and rules
// as CrossInk 1.4, so stats it wrote carry over. Matcha's Insights keep their own records.
//
// The render task reports each page that reaches the panel with the book state read there; the
// loop task commits, so it never reads the book itself.
class InkStatsRecorder {
 public:
  // Loop task, when the book opens. An empty dir keeps no stats.
  void start(const std::string& statsDir);
  // Loop task, when a page turn is accepted: the page's time ends at the key press.
  void noteTurnPressed();
  // Render task, once per page that reaches the panel. progressBp is -1 without text progress;
  // pagesLeft is 0 when unknown.
  void onPageShown(bool forwardTurn, int progressBp, int chapter, float pagesLeft);
  // Loop task, on exit and before sleep. Saves the session so far, then stops the page timer until
  // the next page is shown, so time spent after it (a Wi-Fi wait before sleep) is not counted.
  void commit();
  // A copy of the book and all-books stats as they stand now (Ask AI's "reading" fields).
  void snapshot(BookReadingStats& bookOut, GlobalReadingStats& globalOut);

 private:
  bool paceSeconds(uint16_t& seconds) const;
  bool timeLeftSeconds(uint32_t& seconds) const;
  void addPageTime(uint32_t endMs);

  std::mutex mutex;
  std::string dir;  // empty: no stats
  BookReadingStats book;
  GlobalReadingStats global;
  ReadingStatsDateTime sessionStart;
  bool hasSessionStart = false;
  bool paceWarmup = true;
  bool dirty = false;                 // something to save since the last commit
  uint32_t pageShownMs = 0;           // 0: no page on screen being timed
  std::atomic<uint32_t> turnAtMs{0};  // when the turn that left the page was pressed; 0: none
  int pageProgressBp = -1;
  int pageChapter = -1;
  float pagesLeft = 0.0f;  // at the last page shown
  uint32_t sessionSeconds = 0;
  uint32_t paceSampleSeconds = 0;
  uint16_t paceSampleCount = 0;
};
