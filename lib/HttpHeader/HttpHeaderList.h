#pragma once

#include <ArduinoJson.h>
#include <HttpHeader.h>

#include <string>
#include <utility>
#include <vector>

// Any number of name/value request headers whose values may be secrets (an API key, a Cloudflare
// Access client secret). One model for every store that keeps such headers:
//   - on disk, values are obfuscated with the device key (toStoreJson/fromStoreJson), and the
//     store's file belongs on protectedpaths::SENSITIVE_FILES;
//   - towards the web page, values are write-only: toPublicJson gives names and hasValue only, and
//     fromWebJson keeps a stored value when the page omits "value" and names the stored row.
// Wire shape for the web: [{"name": "...", "value": "..."}] or [{"name": "...", "keep_from": 0}].
struct HttpHeaderList {
  static constexpr size_t MAX_HEADERS = 8;
  std::vector<HttpHeader> items;

  void toStoreJson(JsonArray out) const;
  void fromStoreJson(JsonArrayConst in);
  void toPublicJson(JsonArray out) const;
  // Replaces items with `in`. An entry without "value" keeps the value of previous.items[keep_from]
  // (the row it was loaded from, so a renamed header keeps its value and duplicate names never
  // share one); without keep_from its value is empty. An entry with an empty name is dropped.
  void fromWebJson(JsonArrayConst in, const HttpHeaderList& previous);
  // For HttpDownloader / SecureHttpClient callers.
  std::vector<std::pair<std::string, std::string>> toPairs() const;
};
