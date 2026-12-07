#pragma once

#include <cstdint>
#include <string>
#include <vector>

class Epub;

// CrossInk's stable page numbers: fixed reference pages read from META-INF/x-locations.json
// inside the EPUB, so the numbers do not change with font, size or margins. Only books that
// carry the manifest have them. Holds the most recently opened book.
class StableReferencePages {
 public:
  // Checks once per book path whether the book has the manifest, and reads it only when
  // needPages is set (the option is on). Cheap afterwards.
  static const StableReferencePages& forBook(const Epub& epub, bool needPages);
  // True when the most recently opened book carries the manifest.
  static bool lastBookHasPages();

  // spineProgress is 0..1 through the spine item. False when the book has no reference pages.
  bool resolve(int spineIndex, float spineProgress, uint32_t& currentPage, uint32_t& pageCount) const;

 private:
  struct SpineRange {
    uint32_t start = 0;  // words (or characters) before this spine item
    uint32_t count = 0;  // words (or characters) in it
  };
  std::string path;  // book the fields below describe; empty when nothing is known yet
  bool hasManifest = false;
  bool parsed = false;  // the manifest was read (successfully or not usable)
  std::vector<SpineRange> spine;
  uint32_t totalUnits = 0;
  uint32_t unitsPerPage = 0;
  uint32_t totalPages = 0;

  void reset();
  // False on a transient failure (out of memory, read error), so the next draw retries.
  bool load(const Epub& epub);
};
