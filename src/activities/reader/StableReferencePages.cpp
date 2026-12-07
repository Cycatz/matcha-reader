#include "StableReferencePages.h"

#include <ArduinoJson.h>
#include <Epub.h>
#include <Logging.h>
#include <Txt.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace {
constexpr char MANIFEST_PATH[] = "META-INF/x-locations.json";
constexpr size_t MANIFEST_MAX_BYTES = 64 * 1024;
constexpr uint32_t DEFAULT_CHARACTERS_PER_PAGE = 1500;

StableReferencePages current;

bool isSupportedFormat(const char* format) {
  return std::strcmp(format, "x-locations") == 0 || std::strcmp(format, "crossink-locations") == 0;
}

void buildFilter(JsonDocument& filter) {
  JsonObject root = filter.to<JsonObject>();
  root["format"] = true;
  root["version"] = true;
  root["totalLocations"] = true;
  root["totalWords"] = true;
  root["totalCharacters"] = true;
  root["wordsPerReferencePage"] = true;
  root["charactersPerReferencePage"] = true;
  root["totalReferencePages"] = true;
  JsonObject spineEntry = root["spine"].to<JsonArray>().add<JsonObject>();
  spineEntry["index"] = true;
  spineEntry["startLocation"] = true;
  spineEntry["endLocation"] = true;
  spineEntry["wordStart"] = true;
  spineEntry["wordCount"] = true;
  spineEntry["characterStart"] = true;
  spineEntry["characterCount"] = true;
}
}  // namespace

const StableReferencePages& StableReferencePages::forBook(const Epub& epub, const bool needPages) {
  if (current.path != epub.getPath()) {
    current.reset();
    size_t size = 0;
    // A TXT or Markdown book reports its own size for any item.
    current.hasManifest = !Txt::isTxtOrMd(epub.getPath()) && epub.getItemSize(MANIFEST_PATH, &size);
    current.path = epub.getPath();
  }
  if (needPages && current.hasManifest && !current.parsed) {
    current.parsed = current.load(epub);
  }
  return current;
}

bool StableReferencePages::lastBookHasPages() { return current.hasManifest; }

void StableReferencePages::reset() {
  path.clear();
  hasManifest = false;
  parsed = false;
  spine.clear();
  spine.shrink_to_fit();
  totalUnits = unitsPerPage = totalPages = 0;
}

bool StableReferencePages::load(const Epub& epub) {
  const int spineCount = epub.getSpineItemsCount();
  size_t manifestSize = 0;
  if (spineCount <= 0 || !epub.getItemSize(MANIFEST_PATH, &manifestSize)) {
    return true;
  }
  if (manifestSize == 0 || manifestSize > MANIFEST_MAX_BYTES) {
    LOG_ERR("REFP", "Ignoring x-locations manifest of %zu bytes", manifestSize);
    return true;
  }
  // Transient: freed right after parsing; the filter keeps the document to the fields above.
  size_t bytesRead = 0;
  uint8_t* data = epub.readItemContentsToBytes(MANIFEST_PATH, &bytesRead, true);
  if (!data) {
    LOG_ERR("REFP", "Failed to read x-locations manifest");
    return false;
  }
  JsonDocument filter;
  buildFilter(filter);
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, reinterpret_cast<const char*>(data), bytesRead,
                                                   DeserializationOption::Filter(filter.as<JsonVariantConst>()));
  free(data);
  if (err == DeserializationError::NoMemory) {
    LOG_ERR("REFP", "x-locations parse out of memory");
    return false;
  }
  if (err) {
    LOG_ERR("REFP", "x-locations parse error: %s", err.c_str());
    return true;
  }
  const char* format = doc["format"] | "";
  const uint32_t totalLocations = doc["totalLocations"] | 0;
  JsonArrayConst entries = doc["spine"];
  if (!isSupportedFormat(format) || (doc["version"] | 0) != 1 || totalLocations == 0 || entries.isNull()) {
    LOG_ERR("REFP", "Ignoring unsupported x-locations manifest");
    return true;
  }
  const uint32_t totalWords = doc["totalWords"] | 0;
  const uint32_t totalCharacters = doc["totalCharacters"] | 0;
  const uint32_t charactersPerPage = doc["charactersPerReferencePage"] | 0;
  const bool useCharacters = totalCharacters > 0 && charactersPerPage > 0;
  const uint32_t perPage = useCharacters ? charactersPerPage : (doc["wordsPerReferencePage"] | 0);

  // One small entry per spine item, kept while this book is the current one.
  spine.assign(static_cast<size_t>(spineCount), {});
  bool hasValidEntry = false;
  size_t ordinal = 0;
  for (JsonObjectConst item : entries) {
    const int index = item["index"] | static_cast<int>(ordinal);
    ordinal++;
    if (index < 0 || index >= spineCount) continue;
    const uint32_t startLocation = item["startLocation"] | 0;
    const uint32_t endLocation = item["endLocation"] | 0;
    if (startLocation == 0 && endLocation == 0) continue;
    if (startLocation == 0 || endLocation < startLocation || endLocation > totalLocations) continue;
    spine[static_cast<size_t>(index)] = {useCharacters ? (item["characterStart"] | 0u) : (item["wordStart"] | 0u),
                                         useCharacters ? (item["characterCount"] | 0u) : (item["wordCount"] | 0u)};
    hasValidEntry = true;
  }
  if (!hasValidEntry) {
    spine.clear();
    spine.shrink_to_fit();
    return true;
  }

  totalUnits = useCharacters ? totalCharacters : totalWords;
  unitsPerPage = perPage > 0 ? perPage : DEFAULT_CHARACTERS_PER_PAGE;
  totalPages = doc["totalReferencePages"] | 0;
  if (totalPages == 0 && totalUnits > 0) {
    totalPages = (totalUnits + unitsPerPage - 1) / unitsPerPage;
  }
  if (totalUnits == 0) totalPages = 0;
  LOG_INF("REFP", "Loaded %lu reference pages", static_cast<unsigned long>(totalPages));
  return true;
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
