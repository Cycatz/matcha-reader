#pragma once

#include <cstdint>
#include <vector>

class Epub;

// CrossInk's stable page numbers: fixed reference pages read from META-INF/x-locations.json
// inside the EPUB, so the numbers do not change with font, size or margins. Only books that
// carry the manifest have them. Holds the book opened last.
class StableReferencePages {
 public:
  // Reads the manifest as the book opens: one attempt per open, streamed through a JSON SAX
  // parser so the manifest is never held whole. A manifest that is missing, over 64 KB, cannot
  // be parsed or is not usable leaves the book without stable pages.
  static void loadForBook(const Epub& epub);
  // A book without a manifest (TXT, XTC, ...) is opening.
  static void clear();
  // True when the book opened last has stable pages. Customise Status Bar offers the option
  // only then, and the status bar counts the item only then.
  static bool lastBookHasPages();
  static const StableReferencePages& current();

  // spineProgress is 0..1 through the spine item. False when the book has no reference pages.
  bool resolve(int spineIndex, float spineProgress, uint32_t& currentPage, uint32_t& pageCount) const;

 private:
  struct SpineRange {
    uint32_t start = 0;  // words (or characters) before this spine item
    uint32_t count = 0;  // words (or characters) in it
  };
  std::vector<SpineRange> spine;
  uint32_t totalUnits = 0;
  uint32_t unitsPerPage = 0;
  uint32_t totalPages = 0;

  void reset();
  bool load(const Epub& epub);
};
