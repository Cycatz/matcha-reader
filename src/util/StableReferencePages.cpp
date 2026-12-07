#include "StableReferencePages.h"

#include <Epub.h>
#include <Logging.h>
#include <Memory.h>
#include <StreamingJsonParser.h>
#include <Txt.h>

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdlib>
#include <cstring>

namespace {
constexpr char MANIFEST_PATH[] = "META-INF/x-locations.json";
constexpr size_t MANIFEST_MAX_BYTES = 64 * 1024;  // CrossInk's limit
constexpr size_t READ_CHUNK = 1024;
constexpr uint32_t DEFAULT_CHARACTERS_PER_PAGE = 1500;

StableReferencePages active;
// Written by the loop task as a book opens, read by the render task and settings screens.
std::atomic<bool> hasPages{false};

bool isSupportedFormat(const char* format, const size_t len) {
  const auto is = [&](const char* name) { return strlen(name) == len && memcmp(format, name, len) == 0; };
  return is("x-locations") || is("crossink-locations");
}

uint32_t toU32(const long long v) { return v < 0 ? 0 : static_cast<uint32_t>(std::min<long long>(v, UINT32_MAX)); }

// The manifest fields stable pages use. Everything else in it is skipped.
struct Header {
  bool formatOk = false;
  bool hasSpine = false;
  uint32_t version = 0;
  uint32_t totalLocations = 0;
  uint32_t totalWords = 0;
  uint32_t totalCharacters = 0;
  uint32_t wordsPerPage = 0;
  uint32_t charactersPerPage = 0;
  uint32_t totalPages = 0;
};

struct SpineEntry {
  bool hasIndex = false;  // without one, the entry's position in the array counts
  long long index = 0;
  uint32_t startLocation = 0;
  uint32_t endLocation = 0;
  uint32_t wordStart = 0;
  uint32_t wordCount = 0;
  uint32_t characterStart = 0;
  uint32_t characterCount = 0;
};

// Streams the manifest through a SAX parser. The header fields may come before or after the
// spine array, so the entry is read twice: once for the header, once for the spine entries.
class ManifestReader final : public Print {
 public:
  enum class Pass : uint8_t { Header, Spine };

  ManifestReader() : parser(callbacks()) {}

  // On the Spine pass, onEntry gets each spine entry. False on a read or syntax error.
  bool run(const Epub& epub, const Pass p, void (*onEntry)(void* ctx, const SpineEntry&) = nullptr,
           void* ctx = nullptr) {
    pass = p;
    entryFn = onEntry;
    entryCtx = ctx;
    parser.reset();
    depth = 0;
    inSpine = false;
    key[0] = '\0';
    return epub.readItemContentsToStream(MANIFEST_PATH, *this, READ_CHUNK) && !parser.hasError() && depth == 0;
  }

  size_t write(uint8_t b) override { return write(&b, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    parser.feed(reinterpret_cast<const char*>(data), len);
    return len;
  }

  Header header;

 private:
  JsonCallbacks callbacks() {
    JsonCallbacks cb{};
    cb.ctx = this;
    cb.onKey = [](void* c, const char* k, size_t len) {
      auto& r = *static_cast<ManifestReader*>(c);
      const size_t n = len < sizeof(r.key) ? len : 0;  // a longer key is none of ours
      memcpy(r.key, k, n);
      r.key[n] = '\0';
    };
    cb.onString = [](void* c, const char* v, size_t len) {
      auto& r = *static_cast<ManifestReader*>(c);
      if (r.pass == Pass::Header && r.depth == 1 && strcmp(r.key, "format") == 0) {
        r.header.formatOk = isSupportedFormat(v, len);
      }
    };
    cb.onNumber = [](void* c, const char* v, size_t) {
      static_cast<ManifestReader*>(c)->onNumber(strtoll(v, nullptr, 10));
    };
    cb.onBool = [](void*, bool) {};
    cb.onNull = [](void*) {};
    cb.onObjectStart = [](void* c) {
      auto& r = *static_cast<ManifestReader*>(c);
      if (++r.depth == 3 && r.inSpine) r.entry = SpineEntry{};
    };
    cb.onObjectEnd = [](void* c) {
      auto& r = *static_cast<ManifestReader*>(c);
      if (r.depth == 3 && r.inSpine && r.pass == Pass::Spine && r.entryFn) r.entryFn(r.entryCtx, r.entry);
      r.depth--;
    };
    cb.onArrayStart = [](void* c) {
      auto& r = *static_cast<ManifestReader*>(c);
      if (++r.depth == 2 && strcmp(r.key, "spine") == 0) {
        r.inSpine = true;
        r.header.hasSpine = true;
      }
    };
    cb.onArrayEnd = [](void* c) {
      auto& r = *static_cast<ManifestReader*>(c);
      if (r.depth == 2) r.inSpine = false;
      r.depth--;
    };
    return cb;
  }

  void onNumber(const long long v) {
    if (pass == Pass::Header && depth == 1) {
      struct Field {
        const char* name;
        uint32_t Header::* field;
      };
      static constexpr Field FIELDS[] = {
          {"version", &Header::version},
          {"totalLocations", &Header::totalLocations},
          {"totalWords", &Header::totalWords},
          {"totalCharacters", &Header::totalCharacters},
          {"wordsPerReferencePage", &Header::wordsPerPage},
          {"charactersPerReferencePage", &Header::charactersPerPage},
          {"totalReferencePages", &Header::totalPages},
      };
      for (const Field& f : FIELDS) {
        if (strcmp(key, f.name) == 0) header.*f.field = toU32(v);
      }
      return;
    }
    if (pass != Pass::Spine || depth != 3 || !inSpine) return;
    if (strcmp(key, "index") == 0) {
      entry.index = v;
      entry.hasIndex = true;
      return;
    }
    struct Field {
      const char* name;
      uint32_t SpineEntry::* field;
    };
    static constexpr Field FIELDS[] = {
        {"startLocation", &SpineEntry::startLocation},   {"endLocation", &SpineEntry::endLocation},
        {"wordStart", &SpineEntry::wordStart},           {"wordCount", &SpineEntry::wordCount},
        {"characterStart", &SpineEntry::characterStart}, {"characterCount", &SpineEntry::characterCount},
    };
    for (const Field& f : FIELDS) {
      if (strcmp(key, f.name) == 0) entry.*f.field = toU32(v);
    }
  }

  StreamingJsonParser parser;
  Pass pass = Pass::Header;
  uint8_t depth = 0;
  bool inSpine = false;  // inside the top-level "spine" array
  char key[32] = "";
  SpineEntry entry;
  void (*entryFn)(void* ctx, const SpineEntry&) = nullptr;
  void* entryCtx = nullptr;
};

}  // namespace

void StableReferencePages::loadForBook(const Epub& epub) {
  clear();
  if (Txt::isTxtOrMd(epub.getPath())) return;  // a TXT book reports its own size for any item
  hasPages.store(active.load(epub), std::memory_order_release);
  if (!hasPages.load(std::memory_order_relaxed)) active.reset();
}

void StableReferencePages::clear() {
  hasPages.store(false, std::memory_order_release);
  active.reset();
}

bool StableReferencePages::lastBookHasPages() { return hasPages.load(std::memory_order_acquire); }

const StableReferencePages& StableReferencePages::current() { return active; }

void StableReferencePages::reset() {
  spine.clear();
  spine.shrink_to_fit();
  totalUnits = unitsPerPage = totalPages = 0;
}

bool StableReferencePages::load(const Epub& epub) {
  const int spineCount = epub.getSpineItemsCount();
  size_t manifestSize = 0;
  if (spineCount <= 0 || !epub.getItemSize(MANIFEST_PATH, &manifestSize)) return false;
  if (manifestSize == 0 || manifestSize > MANIFEST_MAX_BYTES) {
    LOG_ERR("REFP", "Ignoring x-locations manifest of %zu bytes", manifestSize);
    return false;
  }
  // The parser's token buffer (about 2 KB) lives only for this call.
  auto reader = makeUniqueNoThrow<ManifestReader>();
  if (!reader) {
    LOG_ERR("REFP", "OOM: x-locations reader");
    return false;
  }
  if (!reader->run(epub, ManifestReader::Pass::Header)) {
    LOG_ERR("REFP", "Cannot read x-locations manifest");
    return false;
  }
  const Header& h = reader->header;
  if (!h.formatOk || h.version != 1 || h.totalLocations == 0 || !h.hasSpine) {
    LOG_ERR("REFP", "Ignoring unsupported x-locations manifest");
    return false;
  }
  const bool useCharacters = h.totalCharacters > 0 && h.charactersPerPage > 0;
  const uint32_t perPage = useCharacters ? h.charactersPerPage : h.wordsPerPage;

  // One small entry per spine item, kept while this book is the current one.
  spine.assign(static_cast<size_t>(spineCount), {});
  struct Fill {
    StableReferencePages* self;
    int spineCount;
    uint32_t totalLocations;
    bool useCharacters;
    size_t ordinal;
    bool hasValidEntry;
  } fill{this, spineCount, h.totalLocations, useCharacters, 0, false};
  const auto onEntry = [](void* ctx, const SpineEntry& e) {
    auto& f = *static_cast<Fill*>(ctx);
    const long long index = e.hasIndex ? e.index : static_cast<long long>(f.ordinal);
    f.ordinal++;
    if (index < 0 || index >= f.spineCount) return;
    if (e.startLocation == 0 || e.endLocation < e.startLocation || e.endLocation > f.totalLocations) return;
    f.self->spine[static_cast<size_t>(index)] = {f.useCharacters ? e.characterStart : e.wordStart,
                                                 f.useCharacters ? e.characterCount : e.wordCount};
    f.hasValidEntry = true;
  };
  if (!reader->run(epub, ManifestReader::Pass::Spine, onEntry, &fill) || !fill.hasValidEntry) {
    LOG_ERR("REFP", "x-locations manifest has no usable spine entries");
    return false;
  }

  totalUnits = useCharacters ? h.totalCharacters : h.totalWords;
  unitsPerPage = perPage > 0 ? perPage : DEFAULT_CHARACTERS_PER_PAGE;
  totalPages = h.totalPages;
  if (totalPages == 0 && totalUnits > 0) totalPages = (totalUnits + unitsPerPage - 1) / unitsPerPage;
  if (totalUnits == 0) totalPages = 0;
  LOG_INF("REFP", "Loaded %lu reference pages", static_cast<unsigned long>(totalPages));
  return totalPages > 0;
}

bool StableReferencePages::resolve(const int spineIndex, const float spineProgress, uint32_t& currentPage,
                                   uint32_t& pageCount) const {
  currentPage = 0;
  pageCount = 0;
  if (totalPages == 0 || spineIndex < 0 || spineIndex >= static_cast<int>(spine.size())) {
    return false;
  }
  const SpineRange& range = spine[static_cast<size_t>(spineIndex)];
  if (range.count == 0 || range.start >= totalUnits) {
    return false;
  }
  const float progress = std::clamp(spineProgress, 0.0f, 1.0f);
  const uint32_t completed = range.start + static_cast<uint32_t>(static_cast<double>(progress) * range.count);
  currentPage = std::min<uint32_t>(completed / unitsPerPage + 1, totalPages);
  pageCount = totalPages;
  return true;
}
