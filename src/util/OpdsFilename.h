#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// On-disk filename format for books downloaded from an OPDS server. Stored as a
// uint8_t in CrossPointSettings; cast to this enum at the call sites. `Count` is
// the number of selectable formats (used to cycle the setting in the UI).
enum class OpdsFilenameFormat : uint8_t {
  AuthorTitle = 0,  // "Author - Title.epub" (default; matches legacy behaviour)
  TitleAuthor = 1,  // "Title - Author.epub"
  TitleOnly = 2,    // "Title.epub"
  Count = 3,
};

// Composes and sanitizes the on-disk filename (including the ".epub" extension)
// for a downloaded OPDS book, according to `format`. When the author is empty,
// every format collapses to just the sanitized title. Pure: no I/O, no globals.
std::string opdsBookFilename(const std::string& author, const std::string& title, OpdsFilenameFormat format);

// Longest download folder kept: CrossPointSettings::opdsDownloadFolder is char[64].
inline constexpr size_t OPDS_FOLDER_MAX_LEN = 63;
// Longest folder name the keyboard takes: room for the leading '/' normalizing adds.
inline constexpr size_t OPDS_FOLDER_TYPED_MAX_LEN = OPDS_FOLDER_MAX_LEN - 1;

// Normalizes a user-typed OPDS download folder into `out`: trims spaces, one
// leading '/', no empty or "." segments, no trailing '/', and each name as
// SdFat opens it (no leading spaces, no trailing dots or spaces). "" and "/" give ""
// (SD root, or the global folder for a catalog). False, with `out` untouched,
// for a ".." segment, a name over OPDS_FOLDER_MAX_LEN, a system folder
// (HiddenItems) or a path that is or holds a credential store.
bool normalizeOpdsFolder(const std::string& typed, std::string& out);
