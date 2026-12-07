#pragma once

#include <ArduinoJson.h>
#include <HalStorage.h>

#include <bit>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// The Ask AI wire format (docs/ai-protocol.md): the action list, the POST <base>/run request built
// from the context the reader saved, and the reply. Kept apart from the activity so the reader and
// the web server can share the action schema.
namespace ai {

// Context groups an action asks for. The small fields (book, reading, device) always go; these
// gate the big ones, which share CONTEXT_BUDGET in the order the bits are listed.
enum Group : uint8_t {
  GROUP_SELECTION = 1 << 0,  // selected_text
  GROUP_PAGE = 1 << 1,       // page_text
  GROUP_HIGHLIGHTS = 1 << 2,
  GROUP_VOCAB = 1 << 3,
  GROUP_PREVIOUS = 1 << 4,  // previous_pages
  GROUP_TOC = 1 << 5,       // book.toc
};
constexpr int GROUP_COUNT = 6;
// A group's bit index, which numbers its file and its JSON name.
constexpr int groupIndex(const Group group) { return std::countr_zero(static_cast<unsigned>(group)); }
// What an action gets when it names no groups.
constexpr uint8_t DEFAULT_GROUPS = GROUP_SELECTION | GROUP_PAGE;
// Bytes of big-field text one request carries at most (selected text, page text, highlights,
// vocabulary, previous pages and the table of contents together).
constexpr size_t CONTEXT_BUDGET = 6144;

// The JSON name of a group ("selection", "page", ...), by bit index.
const char* groupName(int index);

struct Action {
  std::string id;      // sent as "action"; the name when the source gave no id
  std::string name;    // the menu label
  std::string prompt;  // sent as "prompt"; may be empty
  uint8_t groups = DEFAULT_GROUPS;
  bool fromServer = false;
};

// Longest prompt kept per action; a longer one is cut on a UTF-8 boundary.
constexpr size_t MAX_PROMPT_BYTES = 1024;

void actionToJson(const Action& action, JsonObject out);
// Appends up to `max` total entries; entries without a name are skipped.
void actionsFromJson(JsonArrayConst in, std::vector<Action>& out, size_t max, bool fromServer);

constexpr const char* ACTIONS_CACHE_PATH = "/.crosspoint/ai_actions.json";
constexpr size_t MAX_SERVER_ACTIONS = 24;
// False when there is no cache yet (first use), so the caller fetches GET <base>/actions.
bool loadCachedActions(std::vector<Action>& out);
// Stores a server's actions as the cache, replacing what was there.
bool saveCachedActions(const std::vector<Action>& actions);

// --- Context the reader saves for one Ask AI session ---
// Small fields as JSON ({"book": {...}, "reading": {...}}); `device` is added at send time.
std::string metaPath();
// One file per big group. selection and page hold plain text; the others hold records
// separated by RECORD_SEPARATOR, nearest or newest first.
std::string groupPath(int index);
constexpr char RECORD_SEPARATOR = '\x1e';
void clearContext();
// Writes `text` for a plain-text group (selection, page), cut to CONTEXT_BUDGET on a UTF-8 boundary.
bool writeGroupText(Group group, const std::string& text);
// Appends records to a group file until CONTEXT_BUDGET bytes are written.
class RecordWriter {
 public:
  explicit RecordWriter(Group group);
  // False once the budget is full (or the file could not be opened): stop gathering.
  bool add(const std::string& record);

 private:
  HalFile file;
  size_t written = 0;
};

// The POST <base>/run body for `action`: the saved context, filtered to its groups and cut to the
// budget, plus the device fields. False when the saved context is missing.
bool buildRunBody(const Action& action, std::string& out);

struct Reply {
  std::string title;
  std::string text;
  std::string display;  // panel, fullscreen, toast or image
  std::string url;
  // The reply's "actions" array, when it has one, for the caller to cache.
  bool hasActions = false;
  std::vector<Action> actions;
};
// False when the body is not a JSON object. Consumes `body`: its buffer is reused for out.text,
// so the reply text never needs a second block of the body's size.
bool parseReply(std::string& body, Reply& out);

// `url` against the server base: absolute URLs stay, "/x" keeps the base's origin, "x" is
// appended to the base path.
std::string resolveUrl(const std::string& base, const std::string& url);

// Cuts `text` to at most `maxBytes` without splitting a UTF-8 sequence.
void cutUtf8(std::string& text, size_t maxBytes);

}  // namespace ai
