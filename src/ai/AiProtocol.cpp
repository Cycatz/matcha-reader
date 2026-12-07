#include "ai/AiProtocol.h"

#include <HalClock.h>
#include <HalPowerManager.h>
#include <I18n.h>
#include <Logging.h>
#include <PersistableStore.h>
#include <SdSystemDir.h>

#include <cstdio>
#include <cstring>
#include <ctime>

#include "CrossPointSettings.h"

namespace ai {

namespace {
constexpr const char* GROUP_NAMES[GROUP_COUNT] = {"selection", "page", "highlights", "vocab", "previous_pages", "toc"};

uint8_t groupsFromJson(JsonVariantConst context) {
  if (!context.is<JsonArrayConst>()) return DEFAULT_GROUPS;
  uint8_t groups = 0;
  for (JsonVariantConst entry : context.as<JsonArrayConst>()) {
    const char* name = entry | "";
    for (int i = 0; i < GROUP_COUNT; i++) {
      if (strcmp(name, GROUP_NAMES[i]) == 0) groups |= static_cast<uint8_t>(1 << i);
    }
  }
  return groups;
}

bool readWhole(const std::string& path, std::string& out) {
  out.clear();
  HalFile file;
  if (!Storage.exists(path.c_str()) || !Storage.openFileForRead("AI", path, file)) return false;
  const size_t size = file.size();
  // The writers cap every group at the budget; anything larger is not ours.
  if (size > CONTEXT_BUDGET + 64) return false;
  out.resize(size);
  if (size > 0 && file.read(&out[0], size) != static_cast<int>(size)) {
    out.clear();
    return false;
  }
  return true;
}

// The JSON key a group's text goes under; the table of contents goes inside "book".
const char* groupKey(const int index) {
  switch (index) {
    case 0:
      return "selected_text";
    case 1:
      return "page_text";
    case 2:
      return "highlights";
    case 3:
      return "vocab";
    case 4:
      return "previous_pages";
    default:
      return "toc";
  }
}

void addDeviceFields(JsonObject device) {
  struct tm local {};
  if (halClock.hasTime() && halClock.localTime(local)) {
    char stamp[24];
    snprintf(stamp, sizeof(stamp), "%04d-%02d-%02dT%02d:%02d:%02d", local.tm_year + 1900, local.tm_mon + 1,
             local.tm_mday, local.tm_hour, local.tm_min, local.tm_sec);
    device["time"] = stamp;
  } else {
    device["time"] = nullptr;
  }
  device["battery"] = powerManager.getBatteryPercentage();
  device["ui_lang"] = LANGUAGE_CODES[static_cast<int>(I18n::getInstance().getLanguage())];
  device["font"] = SETTINGS.sdFontFamilyName[0] != '\0' ? SETTINGS.sdFontFamilyName : tr(STR_NOTO_SERIF);
  device["font_size"] = SETTINGS.fontPointSize;
  device["firmware"] = CROSSPOINT_VERSION;
}
}  // namespace

const char* groupName(const int index) { return index >= 0 && index < GROUP_COUNT ? GROUP_NAMES[index] : ""; }

void cutUtf8(std::string& text, const size_t maxBytes) {
  if (text.size() <= maxBytes) return;
  size_t end = maxBytes;
  while (end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) end--;
  text.resize(end);
}

void actionToJson(const Action& action, JsonObject out) {
  if (action.id != action.name) out["id"] = action.id;
  out["name"] = action.name;
  out["prompt"] = action.prompt;
  JsonArray context = out["context"].to<JsonArray>();
  for (int i = 0; i < GROUP_COUNT; i++) {
    if (action.groups & (1 << i)) context.add(GROUP_NAMES[i]);
  }
}

void actionsFromJson(JsonArrayConst in, std::vector<Action>& out, const size_t max, const bool fromServer) {
  if (in.isNull()) return;
  out.reserve(out.size() + std::min(in.size(), max));
  for (JsonObjectConst obj : in) {
    if (out.size() >= max) break;
    Action action;
    action.name = obj["name"] | "";
    if (action.name.empty()) continue;
    action.id = obj["id"] | action.name.c_str();
    action.prompt = obj["prompt"] | "";
    cutUtf8(action.prompt, MAX_PROMPT_BYTES);
    action.groups = groupsFromJson(obj["context"]);
    action.fromServer = fromServer;
    out.push_back(std::move(action));
  }
}

bool loadCachedActions(std::vector<Action>& out) {
  JsonDocument doc;
  if (!PersistableStoreBase::readDocFromFile(ACTIONS_CACHE_PATH, doc)) return false;
  actionsFromJson(doc["actions"].as<JsonArrayConst>(), out, out.size() + MAX_SERVER_ACTIONS, true);
  return true;
}

bool saveCachedActions(const std::vector<Action>& actions) {
  JsonDocument doc;
  JsonArray arr = doc["actions"].to<JsonArray>();
  for (const auto& action : actions) actionToJson(action, arr.add<JsonObject>());
  const bool ok = PersistableStoreBase::writeDocToFile(ACTIONS_CACHE_PATH, doc);
  LOG_DBG("AI", "Action cache %s (%u actions)", ok ? "saved" : "NOT saved", static_cast<unsigned>(actions.size()));
  return ok;
}

std::string metaPath() { return sdsystem::path("ai_meta.json"); }

std::string groupPath(const int index) {
  char leaf[16];
  snprintf(leaf, sizeof(leaf), "ai_ctx%d.txt", index);
  return sdsystem::path(leaf);
}

void clearContext() {
  Storage.remove(metaPath().c_str());
  for (int i = 0; i < GROUP_COUNT; i++) Storage.remove(groupPath(i).c_str());
}

bool writeGroupText(const Group group, const std::string& text) {
  HalFile file;
  if (!Storage.openFileForWrite("AI", groupPath(groupIndex(group)), file)) return false;
  const size_t len = std::min(text.size(), CONTEXT_BUDGET);
  size_t end = len;
  while (end < text.size() && end > 0 && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) end--;
  return file.write(text.data(), end) == end;
}

RecordWriter::RecordWriter(const Group group) { Storage.openFileForWrite("AI", groupPath(groupIndex(group)), file); }

bool RecordWriter::add(const std::string& record) {
  if (!file || written >= CONTEXT_BUDGET || record.empty()) return file && written < CONTEXT_BUDGET;
  size_t len = std::min(record.size(), CONTEXT_BUDGET - written - (written > 0 ? 1 : 0));
  while (len < record.size() && len > 0 && (static_cast<uint8_t>(record[len]) & 0xC0) == 0x80) len--;
  if (len == 0) {
    written = CONTEXT_BUDGET;
    return false;
  }
  if (written > 0) {
    file.write(static_cast<uint8_t>(RECORD_SEPARATOR));
    written++;
  }
  file.write(record.data(), len);
  written += len;
  return written < CONTEXT_BUDGET;
}

bool buildRunBody(const Action& action, std::string& out) {
  JsonDocument doc;
  {
    JsonDocument meta;
    if (!PersistableStoreBase::readDocFromFile(metaPath().c_str(), meta)) {
      LOG_ERR("AI", "No saved context to send");
      return false;
    }
    doc["action"] = action.id;
    doc["prompt"] = action.prompt;
    doc["book"] = meta["book"];
    doc["reading"] = meta["reading"];
  }

  size_t remaining = CONTEXT_BUDGET;
  JsonArray truncated = doc["truncated"].to<JsonArray>();
  std::string data;
  for (int i = 0; i < GROUP_COUNT; i++) {
    if (!(action.groups & (1 << i)) || !readWhole(groupPath(i), data)) continue;
    if (i <= 1) {
      // A plain-text group: cut to what is left.
      if (data.size() > remaining) {
        cutUtf8(data, remaining);
        truncated.add(groupKey(i));
      }
      remaining -= data.size();
      doc[groupKey(i)] = data;
      continue;
    }
    JsonArray records = i == 5 ? doc["book"]["toc"].to<JsonArray>() : doc[groupKey(i)].to<JsonArray>();
    size_t start = 0;
    while (start < data.size()) {
      size_t end = data.find(RECORD_SEPARATOR, start);
      if (end == std::string::npos) end = data.size();
      std::string record = data.substr(start, end - start);
      start = end + 1;
      if (record.size() > remaining) {
        // Only a first record is cut to fit; later ones are left out whole.
        if (records.size() == 0 && remaining > 0) {
          cutUtf8(record, remaining);
          remaining -= record.size();
          records.add(record);
        }
        truncated.add(groupKey(i));
        break;
      }
      remaining -= record.size();
      records.add(record);
    }
  }
  if (truncated.size() == 0) doc.remove("truncated");
  addDeviceFields(doc["device"].to<JsonObject>());

  out.clear();
  serializeJson(doc, out);
  LOG_DBG("AI", "Request for \"%s\": %u bytes, %u of %u context bytes used", action.id.c_str(),
          static_cast<unsigned>(out.size()), static_cast<unsigned>(CONTEXT_BUDGET - remaining),
          static_cast<unsigned>(CONTEXT_BUDGET));
  return true;
}

bool parseReply(std::string& body, Reply& out) {
  JsonDocument doc;
  const DeserializationError err = deserializeJson(doc, body);
  if (err || !doc.is<JsonObjectConst>()) {
    LOG_ERR("AI", "Reply is not a JSON object: %s", err.c_str());
    return false;
  }
  out.title = doc["title"] | "";
  out.display = doc["display"] | "panel";
  out.url = doc["url"] | "";
  out.actions.clear();
  out.hasActions = doc["actions"].is<JsonArrayConst>();
  if (out.hasActions) actionsFromJson(doc["actions"].as<JsonArrayConst>(), out.actions, MAX_SERVER_ACTIONS, true);
  // The text is never longer than the body, so it fits in the body's buffer without a new block.
  body.assign(doc["text"] | "");
  out.text = std::move(body);
  body = std::string();
  return true;
}

std::string resolveUrl(const std::string& base, const std::string& url) {
  if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) return url;
  if (!url.empty() && url[0] == '/') {
    const size_t scheme = base.find("://");
    const size_t pathStart = scheme == std::string::npos ? std::string::npos : base.find('/', scheme + 3);
    return (pathStart == std::string::npos ? base : base.substr(0, pathStart)) + url;
  }
  std::string out = base;
  if (out.empty() || out.back() != '/') out += '/';
  return out + url;
}

}  // namespace ai
