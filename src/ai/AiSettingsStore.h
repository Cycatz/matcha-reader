#pragma once
#include <ArduinoJson.h>
#include <PersistableStore.h>

#include <string>
#include <vector>

#include "ai/AiProtocol.h"
#include "network/HttpHeaderList.h"

// The Ask AI server and the actions written on the device's web Settings page. Header values can
// hold API keys, so they are obfuscated on disk like the Wi-Fi passwords, never sent back to the
// web page, and the file is on protectedpaths::SENSITIVE_FILES.
class AiSettingsStore : public PersistableStore<AiSettingsStore> {
 public:
  static constexpr size_t MAX_ACTIONS = 12;

  static const char* getFilePath() { return "/.crosspoint/ai.json"; }
  void toJson(JsonDocument& doc) const;
  bool fromJson(JsonVariantConst doc);

  std::string baseUrl;
  HttpHeaderList headers;
  std::vector<ai::Action> actions;  // fromServer is false for every entry

 private:
  AiSettingsStore() = default;
  friend class PersistableStore<AiSettingsStore>;
};

#define AI_SETTINGS AiSettingsStore::getInstance()
