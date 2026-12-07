#include "MarkupTextPages.h"

#include <GfxRenderer.h>

#include <algorithm>
#include <cstring>

namespace {
// Longest span measured or drawn at once; wrapped runs stay far below it. Fits Run::len.
constexpr size_t MAX_RUN_BYTES = 191;
static_assert(MAX_RUN_BYTES <= UINT8_MAX, "Run::len is 8-bit");

int measure(const GfxRenderer& renderer, const int fontId, const char* text, size_t len, const bool bold) {
  char buf[MAX_RUN_BYTES + 1];
  len = std::min(len, MAX_RUN_BYTES);
  memcpy(buf, text, len);
  buf[len] = '\0';
  return renderer.getTextAdvanceX(fontId, buf, bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
}

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\r'; }
}  // namespace

void MarkupTextPages::clear() {
  runs.clear();
  lines.clear();
  linesPerPage = 1;
  totalPages = 1;
}

void MarkupTextPages::layout(const GfxRenderer& renderer, const int fontId, const std::string& text, const int width,
                             const int height) {
  clear();
  // About one run per word and its space; a short reserve would grow the vector mid-layout.
  runs.reserve(text.size() / 5 + 8);
  lines.reserve(text.size() / 32 + 8);
  // Regular and bold: merge every codepoint into the SD font's advance table up front.
  renderer.ensureSdCardFontReady(fontId, text.c_str(), 0x03);

  const int spaceWidth = renderer.getSpaceWidth(fontId, EpdFontFamily::REGULAR);
  const int lineHeight = renderer.getLineHeight(fontId);
  linesPerPage = std::max(1, height / lineHeight);
  bulletIndent = std::max(12, lineHeight * 3 / 4);

  const char* s = text.c_str();
  const uint32_t n = static_cast<uint32_t>(std::min(text.size(), MAX_TEXT_BYTES));

  int curX = 0;
  int indent = 0;
  const auto newLine = [&](const int lineIndent, const bool bullet) {
    lines.push_back({static_cast<uint16_t>(runs.size()), 0, bullet});
    indent = lineIndent;
    curX = lineIndent;
  };
  const auto addRun = [&](const uint32_t start, const uint32_t len, const int x, const int w, const bool bold) {
    runs.push_back({static_cast<uint16_t>(start), static_cast<int16_t>(x), static_cast<uint8_t>(len), bold});
    lines.back().runCount++;
    curX = x + w;
  };
  const auto placeToken = [&](uint32_t start, uint32_t len, const bool bold, const bool spaced) {
    int w = measure(renderer, fontId, s + start, len, bold);
    const bool hasRuns = lines.back().runCount > 0;
    const int x = curX + (hasRuns && spaced ? spaceWidth : 0);
    if (x + w <= width) {
      addRun(start, len, x, w, bold);
      return;
    }
    if (hasRuns) newLine(indent, false);
    // An unbreakable token wider than the line: split it at the widest fitting UTF-8 boundary.
    while (w > width - indent && len > 1) {
      uint32_t lastFit = 0;
      for (uint32_t f = 1; f <= len; f++) {
        if (f == len || (s[start + f] & 0xC0) != 0x80) {
          if (measure(renderer, fontId, s + start, f, bold) > width - indent) break;
          lastFit = f;
        }
      }
      if (lastFit == 0) {
        lastFit = 1;
        while (lastFit < len && (s[start + lastFit] & 0xC0) == 0x80) lastFit++;
      }
      if (lastFit >= len) break;
      addRun(start, lastFit, indent, 0, bold);
      newLine(indent, false);
      start += lastFit;
      len -= lastFit;
      w = measure(renderer, fontId, s + start, len, bold);
    }
    addRun(start, len, curX, w, bold);
  };
  // Words of [a, b) onto the open line; "**" toggles bold and is not drawn.
  const auto addWords = [&](uint32_t i, const uint32_t b, bool& bold, const bool forceBold, bool spaced) {
    while (i < b) {
      if (isSpace(s[i])) {
        spaced = true;
        i++;
        continue;
      }
      if (s[i] == '*' && i + 1 < b && s[i + 1] == '*') {
        bold = !bold;
        i += 2;
        continue;
      }
      const uint32_t start = i;
      while (i < b && !isSpace(s[i]) && !(s[i] == '*' && i + 1 < b && s[i + 1] == '*') && i - start < MAX_RUN_BYTES) {
        i++;
      }
      while (i - start > 1 && i < b && (s[i] & 0xC0) == 0x80) i--;
      placeToken(start, i - start, bold || forceBold, spaced);
      spaced = false;
    }
  };

  bool inParagraph = false;
  bool bold = false;
  uint32_t pos = 0;
  while (pos < n) {
    uint32_t end = pos;
    while (end < n && s[end] != '\n') end++;
    const uint32_t next = end + 1;
    uint32_t a = pos;
    while (a < end && isSpace(s[a])) a++;
    pos = next;

    if (a == end) {
      // Blank line: ends the paragraph and leaves one empty line, never at the top.
      if (!lines.empty() && (lines.back().runCount > 0 || lines.back().bullet)) {
        lines.push_back({static_cast<uint16_t>(runs.size()), 0, false});
      }
      inParagraph = false;
      bold = false;
      continue;
    }

    uint32_t hashes = a;
    while (hashes < end && s[hashes] == '#') hashes++;
    const bool heading = hashes > a && hashes < end && s[hashes] == ' ';
    const bool bullet = !heading && s[a] == '-' && a + 1 < end && s[a + 1] == ' ';
    if (heading || bullet) {
      newLine(bullet ? bulletIndent : 0, bullet);
      bool blockBold = false;
      addWords(heading ? hashes + 1 : a + 2, end, blockBold, heading, false);
      inParagraph = false;
      continue;
    }
    if (!inParagraph) {
      newLine(0, false);
      inParagraph = true;
      bold = false;
      addWords(a, end, bold, false, false);
    } else {
      addWords(a, end, bold, false, true);  // a soft break reads as a space
    }
  }

  while (!lines.empty() && lines.back().runCount == 0 && !lines.back().bullet) lines.pop_back();
  totalPages = std::max(1, (static_cast<int>(lines.size()) + linesPerPage - 1) / linesPerPage);
}

void MarkupTextPages::draw(const GfxRenderer& renderer, const int fontId, const int x, const int y,
                           const std::string& text, const int page) const {
  const int lineHeight = renderer.getLineHeight(fontId);
  const int firstLine = page * linesPerPage;
  const int lastLine = std::min(firstLine + linesPerPage, static_cast<int>(lines.size()));
  char buf[MAX_RUN_BYTES + 1];
  for (int i = firstLine; i < lastLine; i++) {
    const Line& line = lines[i];
    const int lineY = y + (i - firstLine) * lineHeight;
    if (line.bullet) {
      const int dot = std::max(4, lineHeight / 6);
      renderer.fillRect(x + (bulletIndent - dot) / 2 - dot / 2, lineY + (lineHeight - dot) / 2, dot, dot, true);
    }
    for (uint32_t r = line.firstRun; r < line.firstRun + line.runCount && r < runs.size(); r++) {
      const Run& run = runs[r];
      if (run.start + run.len > text.size()) return;  // stale layout; never read past the string
      const size_t len = std::min(static_cast<size_t>(run.len), MAX_RUN_BYTES);
      memcpy(buf, text.c_str() + run.start, len);
      buf[len] = '\0';
      renderer.drawText(fontId, x + run.x, lineY, buf, true, run.bold ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR);
    }
  }
}
