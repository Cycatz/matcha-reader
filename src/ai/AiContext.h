#pragma once

#include <cstdint>
#include <functional>
#include <string>

// The context one Ask AI session sends, written to the card by the reader before AiActivity
// starts (the files and fields are in AiProtocol.h and docs/ai-protocol.md). The reader fills
// ReaderFacts; saveContext() gathers the rest (highlights, saved words) and cuts every group to
// the budget.
namespace ai {

// Called with one record at a time; returns false once the group is full, so the caller stops.
using RecordSink = std::function<bool(const std::string& record)>;

// Earlier pages of the chapter that previousPages offers at most.
constexpr int MAX_PREVIOUS_PAGES = 12;

struct ReaderFacts {
  std::string selection;  // empty when Ask AI was opened from the menu
  std::string pageText;
  std::string title;
  std::string author;
  std::string language;
  std::string publisher;
  std::string file;
  std::string chapter;
  int chapterIndex = 0;
  int page = 0;
  int totalPages = 0;
  float progress = 0.0f;  // 0 to 1

  // The reading statistics the Dashboard shows: this book, then all books.
  struct Reading {
    uint32_t bookSeconds = 0;
    uint32_t bookSessions = 0;
    uint32_t bookPagesTurned = 0;
    uint32_t secondsPerPage = 0;
    uint32_t timeLeftSeconds = 0;
    uint32_t totalSeconds = 0;
    uint32_t totalPagesTurned = 0;
    uint32_t totalSessions = 0;
    uint32_t booksFinished = 0;
  } reading;

  // Feed the text of each earlier page of the chapter, nearest first, up to MAX_PREVIOUS_PAGES.
  std::function<void(const RecordSink& add)> previousPages;
  // Feed the chapter titles in book order.
  std::function<void(const RecordSink& add)> tocTitles;
};

// Replaces the saved context with `facts`, the book's highlights (newest first) and the saved
// words of the book's language (newest first).
void saveContext(const ReaderFacts& facts);

}  // namespace ai
