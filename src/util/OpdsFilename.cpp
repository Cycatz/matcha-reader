#include "OpdsFilename.h"

#include <HiddenItems.h>
#include <strings.h>

#include <string_view>

#include "StringUtils.h"
#include "network/ProtectedPaths.h"

std::string opdsBookFilename(const std::string& author, const std::string& title, OpdsFilenameFormat format) {
  std::string base;
  switch (format) {
    case OpdsFilenameFormat::TitleAuthor:
      base = author.empty() ? title : title + " - " + author;
      break;
    case OpdsFilenameFormat::TitleOnly:
      base = title;
      break;
    case OpdsFilenameFormat::AuthorTitle:
    default:
      base = author.empty() ? title : author + " - " + title;
      break;
  }
  // sanitizeFilename caps at 100 bytes and never returns empty (falls back to
  // "book"); ".epub" is appended after so the extension is never truncated —
  // identical treatment to the previous inline construction.
  return StringUtils::sanitizeFilename(base) + ".epub";
}

bool normalizeOpdsFolder(const std::string& typed, std::string& out) {
  const size_t first = typed.find_first_not_of(" \t");
  const size_t last = typed.find_last_not_of(" \t");
  std::string folder;
  folder.reserve(typed.size() + 1);
  for (size_t pos = first; first != std::string::npos && pos <= last;) {
    size_t end = typed.find('/', pos);
    if (end == std::string::npos || end > last) end = last + 1;
    std::string_view seg(typed.data() + pos, end - pos);
    pos = end + 1;
    if (seg == "..") return false;
    // Keep the name SdFat would open: it skips leading spaces and drops
    // trailing dots and spaces ("." becomes empty).
    while (!seg.empty() && seg.front() == ' ') seg.remove_prefix(1);
    while (!seg.empty() && (seg.back() == '.' || seg.back() == ' ')) seg.remove_suffix(1);
    if (seg.empty()) continue;
    for (const char* hidden : FsHelpers::HIDDEN_ITEMS) {
      if (seg.size() == strlen(hidden) && strncasecmp(seg.data(), hidden, seg.size()) == 0) return false;
    }
    folder += '/';
    folder += seg;
  }
  if (folder.size() > OPDS_FOLDER_MAX_LEN) return false;
  if (!folder.empty() && protectedpaths::isSensitiveOrHoldsOne(folder.c_str())) return false;
  out = std::move(folder);
  return true;
}
