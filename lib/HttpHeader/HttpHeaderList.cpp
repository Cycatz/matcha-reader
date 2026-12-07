#include "HttpHeaderList.h"

#include <ObfuscationUtils.h>

#include <algorithm>

void HttpHeaderList::toStoreJson(JsonArray out) const {
  for (const auto& header : items) {
    JsonObject obj = out.add<JsonObject>();
    obj["name"] = header.name;
    obj["value_obf"] = obfuscation::obfuscateToBase64(header.value);
  }
}

void HttpHeaderList::fromStoreJson(JsonArrayConst in) {
  items.clear();
  if (in.isNull()) return;
  items.reserve(std::min(in.size(), MAX_HEADERS));
  for (JsonObjectConst obj : in) {
    if (items.size() >= MAX_HEADERS) break;
    HttpHeader header;
    header.name = obj["name"] | "";
    header.value = obfuscation::deobfuscateFromBase64(obj["value_obf"] | "");
    if (!header.name.empty()) items.push_back(std::move(header));
  }
}

void HttpHeaderList::toPublicJson(JsonArray out) const {
  for (const auto& header : items) {
    JsonObject obj = out.add<JsonObject>();
    obj["name"] = header.name;
    obj["hasValue"] = !header.value.empty();
  }
}

void HttpHeaderList::fromWebJson(JsonArrayConst in, const HttpHeaderList& previous) {
  items.clear();
  if (in.isNull()) return;
  items.reserve(std::min(in.size(), MAX_HEADERS));
  for (JsonObjectConst obj : in) {
    if (items.size() >= MAX_HEADERS) break;
    HttpHeader header;
    header.name = obj["name"] | "";
    if (header.name.empty()) continue;
    if (obj["value"].is<const char*>()) {
      header.value = obj["value"] | "";
    } else if (obj["keep_from"].is<int>()) {
      const int from = obj["keep_from"].as<int>();
      if (from >= 0 && static_cast<size_t>(from) < previous.items.size()) header.value = previous.items[from].value;
    }
    items.push_back(std::move(header));
  }
}

std::vector<std::pair<std::string, std::string>> HttpHeaderList::toPairs() const {
  std::vector<std::pair<std::string, std::string>> out;
  out.reserve(items.size());
  for (const auto& header : items) out.emplace_back(header.name, header.value);
  return out;
}
