#pragma once

#include <cstdint>
#include <string>
#include <vector>

class GfxRenderer;

// PanelTextPages with the light markup of an Ask AI reply: a blank line starts a paragraph,
// "# " a heading (bold), "- " a bullet, and **text** is bold. Single line breaks inside a
// paragraph are soft, as in Markdown. Word-wrapped into spans of the caller's string, which must
// stay alive and unchanged between layout() and draw(). A run without spaces, such as Japanese,
// breaks at the widest fitting codepoint.
class MarkupTextPages {
 public:
  void layout(const GfxRenderer& renderer, int fontId, const std::string& text, int width, int height);
  void clear();

  int pageCount() const { return totalPages; }
  void draw(const GfxRenderer& renderer, int fontId, int x, int y, const std::string& text, int page) const;

 private:
  struct Run {
    uint32_t start;
    uint16_t len;
    int16_t x;
    bool bold;
  };
  struct Line {
    uint32_t firstRun;
    uint16_t runCount;
    bool bullet;  // draws the bullet mark before the first run
  };
  std::vector<Run> runs;
  std::vector<Line> lines;
  int linesPerPage = 1;
  int totalPages = 1;
  int bulletIndent = 0;
};
