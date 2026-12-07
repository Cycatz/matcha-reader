#include "ai/AiContext.h"

#include <ArduinoJson.h>
#include <PersistableStore.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "ClippingStore.h"
#include "ai/AiProtocol.h"
#include "util/SentenceMining.h"

namespace ai {

namespace {
// The tail of the sentence-mining file read for "vocab"; its words fill the budget long before.
constexpr size_t VOCAB_TAIL_BYTES = 8192;

void saveHighlights() {
  RecordWriter writer(GROUP_HIGHLIGHTS);
  std::string text;
  // Newest first: when the budget runs out, the oldest highlights are the ones left out.
  for (size_t i = CLIPPINGS.clippingCount(); i-- > 0;) {
    if (CLIPPINGS.readClippingText(i, text) && !text.empty() && !writer.add(text)) break;
  }
}

void saveVocab(const std::string& language) {
  RecordWriter writer(GROUP_VOCAB);
  for (const auto& word : sentencemining::recentWords(language, VOCAB_TAIL_BYTES)) {
    if (!writer.add(word)) break;
  }
}

void saveMeta(const ReaderFacts& facts) {
  JsonDocument meta;
  JsonObject book = meta["book"].to<JsonObject>();
  book["title"] = facts.title;
  book["author"] = facts.author;
  book["lang"] = facts.language;
  book["publisher"] = facts.publisher;
  book["file"] = facts.file;
  book["chapter"] = facts.chapter;
  book["chapter_index"] = facts.chapterIndex;
  book["page"] = facts.page;
  book["total_pages"] = facts.totalPages;
  book["progress"] = std::round(std::clamp(facts.progress, 0.0f, 1.0f) * 1000.0f) / 1000.0f;

  const auto& r = facts.reading;
  JsonObject reading = meta["reading"].to<JsonObject>();
  reading["book_seconds"] = r.bookSeconds;
  reading["book_sessions"] = r.bookSessions;
  reading["book_pages_turned"] = r.bookPagesTurned;
  reading["seconds_per_page"] = r.secondsPerPage;
  reading["time_left_seconds"] = r.timeLeftSeconds;
  reading["total_seconds"] = r.totalSeconds;
  reading["total_pages_turned"] = r.totalPagesTurned;
  reading["total_sessions"] = r.totalSessions;
  reading["books_finished"] = r.booksFinished;
  PersistableStoreBase::writeDocToFile(metaPath().c_str(), meta);
}
}  // namespace

void saveContext(const ReaderFacts& facts) {
  clearContext();
  if (!facts.selection.empty()) writeGroupText(GROUP_SELECTION, facts.selection);
  if (!facts.pageText.empty()) writeGroupText(GROUP_PAGE, facts.pageText);
  saveHighlights();
  saveVocab(facts.language);
  if (facts.previousPages) {
    RecordWriter writer(GROUP_PREVIOUS);
    facts.previousPages([&writer](const std::string& text) { return writer.add(text); });
  }
  if (facts.tocTitles) {
    RecordWriter writer(GROUP_TOC);
    facts.tocTitles([&writer](const std::string& title) { return writer.add(title); });
  }
  saveMeta(facts);
}

}  // namespace ai
