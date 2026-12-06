#include "AiSettingsStore.h"

#include <Logging.h>

#include <algorithm>

void AiSettingsStore::toJson(JsonDocument& doc) const {
  doc["base_url"] = baseUrl;
  headers.toStoreJson(doc["headers"].to<JsonArray>());
  JsonArray actionArr = doc["actions"].to<JsonArray>();
  for (const auto& action : actions) ai::actionToJson(action, actionArr.add<JsonObject>());
}

bool AiSettingsStore::fromJson(JsonVariantConst doc) {
  baseUrl = doc["base_url"] | "";
  headers.fromStoreJson(doc["headers"].as<JsonArrayConst>());
  actions.clear();
  ai::actionsFromJson(doc["actions"].as<JsonArrayConst>(), actions, MAX_ACTIONS, /*fromServer=*/false);
  LOG_DBG("AI", "Loaded AI settings: %zu headers, %zu actions", headers.items.size(), actions.size());
  return true;
}
