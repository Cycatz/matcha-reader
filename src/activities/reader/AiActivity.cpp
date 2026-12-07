#include "AiActivity.h"

#include <ArduinoJson.h>
#include <Bitmap.h>
#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <ResumableFetch.h>
#include <SdSystemDir.h>
#include <SecureHttpClient.h>
#include <WiFi.h>

#include "CrossPointSettings.h"
#include "MappedInputManager.h"
#include "PanelTouch.h"
#include "SilentRestart.h"
#include "WifiCredentialStore.h"
#include "activities/network/WifiSelectionActivity.h"
#include "ai/AiSettingsStore.h"
#include "components/DictionaryPanel.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/HttpDownloader.h"

namespace {
// Same floors as EpubReaderTranslationActivity, which measured them on the device.
constexpr uint32_t MIN_FREE_FOR_TLS = 35000;
constexpr uint32_t MIN_HEAP_FOR_TLS = 20000;
constexpr uint32_t WIFI_STACK_RESERVE = 36000;
constexpr uint32_t MIN_HEAP_FOR_WIFI_INIT = 70000;
constexpr unsigned long QUICK_CONNECT_TIMEOUT_MS = 12000;
constexpr unsigned long TOAST_MS = 3000;
// The reply's text is read beside the book, so it gets the UI face with its CJK fallback.
constexpr int TEXT_FONT_ID = UI_12_FONT_ID;
// A reply larger than this is refused while it is read. 8 KB is about ten panel pages; it bounds
// the body buffer, the parsed document and the text's layout, which are all sized by it.
constexpr size_t MAX_REPLY_BYTES = 8192;
// Left free beside the reply buffer while the TLS session is still open.
constexpr uint32_t REPLY_HEAP_RESERVE = 4096;

std::string backgroundPath() { return sdsystem::path("ai_bg.bin"); }
std::string imagePath() { return sdsystem::path("ai_image.bmp"); }

bool saveBackground(const GfxRenderer& renderer) {
  HalFile file;
  if (!Storage.openFileForWrite("AI", backgroundPath().c_str(), file)) return false;
  const size_t size = renderer.getBufferSize();
  return file.write(renderer.getFrameBuffer(), size) == size;
}

bool restoreBackground(const GfxRenderer& renderer) {
  HalFile file;
  if (!Storage.openFileForRead("AI", backgroundPath().c_str(), file)) {
    renderer.clearScreen();
    return false;
  }
  const size_t size = renderer.getBufferSize();
  if (file.size() != size || file.read(renderer.getFrameBuffer(), size) != static_cast<int>(size)) {
    renderer.clearScreen();
    return false;
  }
  return true;
}

std::string endpoint(const char* leaf) { return ai::resolveUrl(AI_SETTINGS.baseUrl, leaf); }

void logHeap(const char* where) {
  LOG_DBG("AI", "%s: free heap %u, max alloc %u", where, static_cast<unsigned>(ESP.getFreeHeap()),
          static_cast<unsigned>(ESP.getMaxAllocHeap()));
}

void setupClient(freeink::SecureHttpClient& http, const uint32_t timeoutMs) {
  http.setInsecure();
  http.setTimeout(timeoutMs);
  http.setUserAgent(HttpDownloader::USER_AGENT);
}

enum class ReplyRead { Ok, HttpStatus, TooLarge, NoMemory };

// Sends the request and keeps a 200 reply's body in `out`, reserved once and never past
// MAX_REPLY_BYTES. Any other status keeps no body: an error page (a CDN's can be large) is not
// needed. A body over the cap, or one the heap has no block for, stops the read.
ReplyRead readReply(freeink::SecureHttpClient& http, const char* method, const std::string& payload, std::string& out,
                    int& code) {
  out.clear();
  ReplyRead result = ReplyRead::Ok;
  bool reserved = false;
  code = http.sendRequest(method, payload.empty() ? nullptr : reinterpret_cast<const uint8_t*>(payload.data()),
                          payload.size(), [&](const uint8_t* data, const size_t len) {
                            if (http.getStatus() != 200) return false;
                            if (!reserved) {
                              if (http.hasContentLength() && http.getContentLength() > MAX_REPLY_BYTES) {
                                result = ReplyRead::TooLarge;
                                return false;
                              }
                              const size_t want = http.hasContentLength() ? http.getContentLength() : MAX_REPLY_BYTES;
                              // -fno-exceptions: a failed reserve() aborts, so check the block first.
                              if (ESP.getMaxAllocHeap() < want + REPLY_HEAP_RESERVE) {
                                result = ReplyRead::NoMemory;
                                return false;
                              }
                              out.reserve(want);
                              reserved = true;
                            }
                            if (out.size() + len > out.capacity() || out.size() + len > MAX_REPLY_BYTES) {
                              result = ReplyRead::TooLarge;
                              return false;
                            }
                            out.append(reinterpret_cast<const char*>(data), len);
                            return true;
                          });
  if (result != ReplyRead::Ok) return result;
  if (code != 200 || !http.responseComplete()) return ReplyRead::HttpStatus;
  return ReplyRead::Ok;
}

std::string httpError(const int code) {
  std::string msg = tr(STR_AI_FAILED);
  if (code != 0) {
    char buf[16];
    snprintf(buf, sizeof(buf), " (%d)", code);
    msg += buf;
  }
  return msg;
}

std::string readError(const ReplyRead read, const int code) {
  switch (read) {
    case ReplyRead::Ok:
      return "";
    case ReplyRead::HttpStatus:
      return httpError(code);
    case ReplyRead::TooLarge:
      LOG_ERR("AI", "Reply larger than %u bytes", static_cast<unsigned>(MAX_REPLY_BYTES));
      return tr(STR_AI_BAD_REPLY);
    case ReplyRead::NoMemory:
      LOG_ERR("AI", "No heap block for the reply");
      return tr(STR_AI_LOW_MEMORY);
  }
  return tr(STR_AI_FAILED);
}
}  // namespace

std::string AiActivity::pendingPath() { return sdsystem::path("ai_pending.json"); }

AiActivity::AiActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string resumedAction)
    : Activity("AskAi", renderer, mappedInput),
      resumed(!resumedAction.empty()),
      resumedAction(std::move(resumedAction)) {}

void AiActivity::loadActions() {
  actions.clear();
  actions = AI_SETTINGS.actions;
  if (!ai::loadCachedActions(actions) && !AI_SETTINGS.baseUrl.empty()) {
    // First use: no cached list yet, so this one time the menu waits for the server's.
    startNetwork(GOAL_FETCH_ACTIONS);
    return;
  }
  selected = 0;
  state = PICKING;
}

void AiActivity::onEnter() {
  Activity::onEnter();
  {
    RenderLock lock(*this);
    if (resumed) {
      restoreBackgroundPending = true;  // a restarted activity starts on a blank framebuffer
    } else {
      saveBackground(renderer);
    }
    AI_SETTINGS.loadFromFile();
  }
  if (AI_SETTINGS.baseUrl.empty()) {
    fail(tr(STR_AI_NO_SERVER));
    return;
  }
  if (resumed) {
    JsonDocument doc;
    if (deserializeJson(doc, resumedAction) || doc["refresh"] | false) {
      startNetwork(GOAL_FETCH_ACTIONS);
      return;
    }
    std::vector<ai::Action> one;
    JsonDocument wrap;
    wrap.add(doc.as<JsonObjectConst>());
    ai::actionsFromJson(wrap.as<JsonArrayConst>(), one, 1, doc["server"] | false);
    if (one.empty()) {
      fail(tr(STR_AI_FAILED));
      return;
    }
    chosen = std::move(one.front());
    startNetwork(GOAL_RUN);
    return;
  }
  loadActions();
  requestUpdate();
}

bool AiActivity::stashAndRestart() {
  JsonDocument doc;
  if (goal == GOAL_FETCH_ACTIONS) {
    doc["refresh"] = true;
  } else {
    ai::actionToJson(chosen, doc.to<JsonObject>());
    doc["id"] = chosen.id;
    doc["server"] = chosen.fromServer;
  }
  if (!PersistableStoreBase::writeDocToFile(pendingPath().c_str(), doc)) return false;
  LOG_DBG("AI", "Stashed the request; restarting for a fresh heap");
  silentRestartToAi();  // does not return
  return true;
}

void AiActivity::startNetwork(const Goal next) {
  goal = next;
  workingLabel = next == GOAL_FETCH_ACTIONS ? StrId::STR_AI_LOADING_ACTIONS : StrId::STR_AI_ASKING;
  if (WiFi.getMode() != WIFI_MODE_NULL && WiFi.status() == WL_CONNECTED) {
    onWifiComplete(true);
    return;
  }
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  LOG_DBG("AI", "Starting Wi-Fi (free heap: %u, max alloc: %u)", static_cast<unsigned>(freeHeap),
          static_cast<unsigned>(maxAlloc));
  if (freeHeap < MIN_HEAP_FOR_WIFI_INIT || maxAlloc < MIN_HEAP_FOR_TLS + WIFI_STACK_RESERVE) {
    if (!resumed && stashAndRestart()) return;
    fail(tr(STR_AI_LOW_MEMORY));
    return;
  }
  networkUsed = true;
  WiFi.mode(WIFI_STA);
  if (!startQuickConnect()) startWifiSelection();
}

bool AiActivity::startQuickConnect() {
  {
    RenderLock lock(*this);
    WIFI_STORE.loadFromFile();
  }
  const std::string lastSsid = WIFI_STORE.getLastConnectedSsid();
  if (lastSsid.empty()) return false;
  const auto cred = WIFI_STORE.findCredential(lastSsid);
  if (!cred) return false;
  if (cred->password.empty()) {
    WiFi.begin(cred->ssid.c_str());
  } else {
    WiFi.begin(cred->ssid.c_str(), cred->password.c_str());
  }
  connectStartMs = millis();
  state = CONNECTING;
  requestUpdate();
  return true;
}

void AiActivity::pollQuickConnect() {
  const wl_status_t status = WiFi.status();
  if (status == WL_CONNECTED) {
    if (!SETTINGS.clockHasBeenSynced || !HalClock::systemTimeValid() || !halClock.isAvailable()) {
      if (halClock.syncFromNTP() && !SETTINGS.clockHasBeenSynced) {
        SETTINGS.clockHasBeenSynced = 1;
        SETTINGS.saveToFile();
      }
    }
    onWifiComplete(true);
    return;
  }
  if (status == WL_CONNECT_FAILED || status == WL_NO_SSID_AVAIL ||
      millis() - connectStartMs > QUICK_CONNECT_TIMEOUT_MS) {
    WiFi.disconnect(false);
    startWifiSelection();
  }
}

void AiActivity::startWifiSelection() {
  state = WIFI_SELECTION;
  startActivityForResult(std::make_unique<WifiSelectionActivity>(renderer, mappedInput),
                         [this](const ActivityResult& result) {
                           restoreBackgroundPending = true;  // the list drew over the page
                           onWifiComplete(!result.isCancelled);
                         });
}

bool AiActivity::tlsHeapOk() {
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  const uint32_t freeHeap = ESP.getFreeHeap();
  if (maxAlloc >= MIN_HEAP_FOR_TLS && freeHeap >= MIN_FREE_FOR_TLS) return true;
  LOG_ERR("AI", "Insufficient heap for TLS: free %u, largest block %u", static_cast<unsigned>(freeHeap),
          static_cast<unsigned>(maxAlloc));
  if (!resumed && stashAndRestart()) return false;
  errorMessage = tr(STR_AI_LOW_MEMORY);
  return false;
}

void AiActivity::onWifiComplete(const bool success) {
  if (!success) {
    fail(tr(STR_AI_WIFI_FAILED));
    return;
  }
  {
    RenderLock lock(*this);
    state = WORKING;
    // The menu is not drawn again until a fetch reloads it; free it for the TLS handshake.
    actions.clear();
    actions.shrink_to_fit();
  }
  requestUpdateAndWait();

  if (goal == GOAL_FETCH_ACTIONS) {
    if (!fetchActions()) {
      fail(errorMessage);
      return;
    }
    RenderLock lock(*this);
    actions = AI_SETTINGS.actions;
    ai::loadCachedActions(actions);
    selected = 0;
    state = PICKING;
    requestUpdate();
    return;
  }
  if (!runAction() || (reply.display == "image" && !downloadImage())) {
    fail(errorMessage);
    return;
  }
  showReply();
}

bool AiActivity::fetchActions() {
  if (!tlsHeapOk()) return false;
  freeink::SecureHttpClient http;
  setupClient(http, 30000);
  if (!http.begin(endpoint("actions"))) {
    errorMessage = tr(STR_AI_FAILED);
    return false;
  }
  for (const auto& header : AI_SETTINGS.headers.items) http.addHeader(header.name, header.value);
  std::string body;
  int code = 0;
  const ReplyRead read = readReply(http, "GET", "", body, code);
  http.end();
  LOG_DBG("AI", "GET actions: HTTP %d (%u bytes)", code, static_cast<unsigned>(body.size()));
  if (read != ReplyRead::Ok) {
    errorMessage = readError(read, code);
    return false;
  }
  std::vector<ai::Action> serverActions;
  {
    JsonDocument doc;
    if (deserializeJson(doc, body) || !doc["actions"].is<JsonArrayConst>()) {
      errorMessage = tr(STR_AI_BAD_REPLY);
      return false;
    }
    body = std::string();
    ai::actionsFromJson(doc["actions"].as<JsonArrayConst>(), serverActions, ai::MAX_SERVER_ACTIONS, true);
  }
  RenderLock lock(*this);
  return ai::saveCachedActions(serverActions);
}

bool AiActivity::runAction() {
  std::string body;
  {
    RenderLock lock(*this);
    if (!ai::buildRunBody(chosen, body)) {
      errorMessage = tr(STR_AI_FAILED);
      return false;
    }
  }
  if (!tlsHeapOk()) return false;
  logHeap("Run: TLS heap ok");
  freeink::SecureHttpClient http;
  setupClient(http, 60000);  // a model can think for a while
  if (!http.begin(endpoint("run"))) {
    errorMessage = tr(STR_AI_FAILED);
    return false;
  }
  http.addHeader("Content-Type", "application/json");
  for (const auto& header : AI_SETTINGS.headers.items) http.addHeader(header.name, header.value);
  std::string response;
  int code = 0;
  const ReplyRead read = readReply(http, "POST", body, response, code);
  http.end();
  body = std::string();
  LOG_DBG("AI", "POST run: HTTP %d (%u bytes, capacity %u)", code, static_cast<unsigned>(response.size()),
          static_cast<unsigned>(response.capacity()));
  logHeap("Run: body read");
  if (read != ReplyRead::Ok) {
    errorMessage = readError(read, code);
    return false;
  }
  RenderLock lock(*this);
  if (!ai::parseReply(response, reply)) {
    errorMessage = tr(STR_AI_BAD_REPLY);
    return false;
  }
  logHeap("Run: reply parsed");
  if (reply.hasActions) {
    ai::saveCachedActions(reply.actions);
    reply.actions.clear();
    reply.actions.shrink_to_fit();
  }
  return true;
}

bool AiActivity::downloadImage() {
  if (reply.url.empty()) {
    errorMessage = tr(STR_AI_IMAGE_FAILED);
    return false;
  }
  if (!tlsHeapOk()) return false;
  // The headers can hold an API key: they go only to the AI server's own origin, never to an
  // image on another host.
  const std::string url = ai::resolveUrl(AI_SETTINGS.baseUrl, reply.url);
  const std::string origin = freeink::fetchOrigin(AI_SETTINGS.baseUrl);
  const bool sameOrigin = !origin.empty() && freeink::fetchOrigin(url) == origin;
  const auto result = HttpDownloader::downloadToFile(
      url, imagePath(), nullptr, nullptr, "", "",
      sameOrigin ? AI_SETTINGS.headers.toPairs() : std::vector<HttpDownloader::Header>{});
  if (result != HttpDownloader::OK) {
    LOG_ERR("AI", "Image download failed (%d)", static_cast<int>(result));
    errorMessage = tr(STR_AI_IMAGE_FAILED);
    return false;
  }
  return true;
}

void AiActivity::showReply() {
  RenderLock lock(*this);
  currentPage = 0;
  if (reply.display == "fullscreen") {
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int side = metrics.contentSidePadding;
    const int top = metrics.topPadding + renderer.getLineHeight(TEXT_FONT_ID) * 2;
    logHeap("Layout: before");
    textPages.layout(renderer, TEXT_FONT_ID, reply.text, renderer.getScreenWidth() - 2 * side,
                     renderer.getScreenHeight() - top - metrics.buttonHintsHeight - metrics.topPadding);
    logHeap("Layout: after");
    state = SHOW_FULLSCREEN;
  } else if (reply.display == "toast") {
    toastUntilMs = millis() + TOAST_MS;
    state = SHOW_TOAST;
  } else if (reply.display == "image") {
    state = SHOW_IMAGE;
  } else {
    const auto body = DictionaryPanel::compute(renderer).body;
    logHeap("Layout: before");
    textPages.layout(renderer, TEXT_FONT_ID, reply.text, body.width, body.height);
    logHeap("Layout: after");
    state = SHOW_PANEL;
  }
  requestUpdate();
}

void AiActivity::fail(std::string message) {
  {
    RenderLock lock(*this);
    errorMessage = std::move(message);
    state = ERROR;
  }
  requestUpdate();
}

void AiActivity::choose(const int row) {
  if (row >= static_cast<int>(actions.size())) {
    startNetwork(GOAL_FETCH_ACTIONS);
    return;
  }
  chosen = actions[row];
  startNetwork(GOAL_RUN);
}

void AiActivity::cancel() {
  ActivityResult result;
  result.isCancelled = true;
  setResult(std::move(result));
  finish();
}

void AiActivity::stepPage(const int direction) {
  const int next = currentPage + direction;
  if (next < 0 || next >= textPages.pageCount()) return;
  currentPage = next;
  requestUpdate();
}

void AiActivity::onExit() {
  Activity::onExit();
  Storage.remove(backgroundPath().c_str());
  Storage.remove(imagePath().c_str());
  ai::clearContext();
  if (networkUsed || WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
    silentRestartToReader();
  }
}

void AiActivity::loop() {
  if (state == SHOW_TOAST) {
    if (millis() >= toastUntilMs || mappedInput.wasAnyReleased()) cancel();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    cancel();
    return;
  }
  if (state == CONNECTING) {
    pollQuickConnect();
    return;
  }
  if (state == SHOW_IMAGE) return;

  if (state == PICKING) {
    int tx = 0;
    int ty = 0;
    if (mappedInput.wasScreenTapped(tx, ty)) {
      const auto layout = DictionaryPanel::compute(renderer);
      const Rect& box = layout.box;
      if (tx < box.x || tx >= box.x + box.width || ty < box.y || ty >= box.y + box.height) {
        cancel();
        return;
      }
      const int rowHeight = renderer.getLineHeight(TEXT_FONT_ID) + 8;
      const int visible = std::max(1, layout.body.height / rowHeight);
      const int first = std::max(0, std::min(selected - visible / 2, rowCount() - visible));
      const int row = first + (ty - layout.body.y) / rowHeight;
      if (ty >= layout.body.y && row >= 0 && row < rowCount()) choose(row);
      return;
    }
    if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
      choose(selected);
      return;
    }
    buttonNavigator.onNext([this] {
      selected = (selected + 1) % rowCount();
      requestUpdate();
    });
    buttonNavigator.onPrevious([this] {
      selected = (selected + rowCount() - 1) % rowCount();
      requestUpdate();
    });
    return;
  }

  if (state != SHOW_PANEL && state != SHOW_FULLSCREEN) return;
  if (state == SHOW_PANEL) {
    switch (PanelTouch::read(renderer, mappedInput, false, false)) {
      case PanelTouch::Action::Close:
        cancel();
        return;
      case PanelTouch::Action::Next:
      case PanelTouch::Action::ScrollDown:
        stepPage(1);
        return;
      case PanelTouch::Action::Previous:
      case PanelTouch::Action::ScrollUp:
        stepPage(-1);
        return;
      default:
        break;
    }
  }
  buttonNavigator.onNext([this] { stepPage(1); });
  buttonNavigator.onPrevious([this] { stepPage(-1); });
}

void AiActivity::drawPicker(const Rect& body) {
  const int lineHeight = renderer.getLineHeight(TEXT_FONT_ID);
  const int rowHeight = lineHeight + 8;
  const int visible = std::max(1, body.height / rowHeight);
  const int first = std::max(0, std::min(selected - visible / 2, rowCount() - visible));
  for (int i = 0; i < visible && first + i < rowCount(); i++) {
    const int row = first + i;
    const int y = body.y + i * rowHeight;
    const bool isSelected = row == selected;
    if (isSelected) renderer.fillRect(body.x - 4, y, body.width + 8, rowHeight, true);
    const char* label = row < static_cast<int>(actions.size()) ? actions[row].name.c_str() : tr(STR_AI_REFRESH_ACTIONS);
    const std::string text = renderer.truncatedText(TEXT_FONT_ID, label, body.width);
    renderer.drawText(TEXT_FONT_ID, body.x, y + 4, text.c_str(), !isSelected,
                      row < static_cast<int>(actions.size()) ? EpdFontFamily::REGULAR : EpdFontFamily::BOLD);
  }
}

void AiActivity::drawStatus(const Rect& body, const char* text) {
  const auto lines = renderer.wrappedText(TEXT_FONT_ID, text, body.width, 6);
  int y = body.y;
  for (const auto& line : lines) {
    renderer.drawText(TEXT_FONT_ID, body.x, y, line.c_str(), true);
    y += renderer.getLineHeight(TEXT_FONT_ID);
  }
}

void AiActivity::render(RenderLock&&) {
  if (state == SHOW_IMAGE) {
    renderer.clearScreen();
    HalFile file;
    if (Storage.openFileForRead("AI", imagePath(), file)) {
      Bitmap bitmap(file, true);
      if (bitmap.parseHeaders() == BmpReaderError::Ok) {
        renderer.drawBitmap(bitmap, 0, 0, renderer.getScreenWidth(), renderer.getScreenHeight());
      }
    }
    renderer.displayBuffer(HalDisplay::FULL_REFRESH);
    return;
  }

  if (restoreBackgroundPending || state == SHOW_TOAST) {
    restoreBackgroundPending = false;
    restoreBackground(renderer);
  }

  if (state == SHOW_TOAST) {
    const std::string& message = reply.text.empty() ? reply.title : reply.text;
    const std::string fitted = renderer.truncatedText(UI_12_FONT_ID, message.c_str(), renderer.getScreenWidth() - 80);
    GUI.drawPopup(renderer, fitted.c_str());
    renderer.displayBuffer();
    return;
  }

  const bool paged = state == SHOW_PANEL || state == SHOW_FULLSCREEN;
  char counter[16] = "";
  if (paged && textPages.pageCount() > 1) {
    snprintf(counter, sizeof(counter), "%d/%d", currentPage + 1, textPages.pageCount());
  }

  if (state == SHOW_FULLSCREEN) {
    renderer.clearScreen();
    const auto& metrics = UITheme::getInstance().getMetrics();
    const int side = metrics.contentSidePadding;
    const int lineHeight = renderer.getLineHeight(TEXT_FONT_ID);
    const std::string title = renderer.truncatedText(TEXT_FONT_ID, reply.title.c_str(),
                                                     renderer.getScreenWidth() - 2 * side - 60, EpdFontFamily::BOLD);
    renderer.drawText(TEXT_FONT_ID, side, metrics.topPadding, title.c_str(), true, EpdFontFamily::BOLD);
    if (counter[0] != '\0') {
      renderer.drawText(TEXT_FONT_ID, renderer.getScreenWidth() - side - renderer.getTextWidth(TEXT_FONT_ID, counter),
                        metrics.topPadding, counter, true);
    }
    const int top = metrics.topPadding + lineHeight * 2;
    renderer.drawLine(side, top - lineHeight / 2, renderer.getScreenWidth() - side, top - lineHeight / 2, true);
    auto scope = renderer.getFontCacheManager()->createPrewarmScope();
    textPages.draw(renderer, TEXT_FONT_ID, side, top, reply.text, currentPage);
    scope.endScanAndPrewarm();
    textPages.draw(renderer, TEXT_FONT_ID, side, top, reply.text, currentPage);
  } else {
    const char* heading = state == SHOW_PANEL && !reply.title.empty() ? reply.title.c_str() : tr(STR_ASK_AI);
    const auto layout = DictionaryPanel::draw(renderer, heading, "", counter);
    if (state == SHOW_PANEL) {
      auto scope = renderer.getFontCacheManager()->createPrewarmScope();
      textPages.draw(renderer, TEXT_FONT_ID, layout.body.x, layout.body.y, reply.text, currentPage);
      scope.endScanAndPrewarm();
      textPages.draw(renderer, TEXT_FONT_ID, layout.body.x, layout.body.y, reply.text, currentPage);
    } else if (state == PICKING) {
      drawPicker(layout.body);
    } else {
      const char* status = state == CONNECTING ? tr(STR_CONNECTING_SAVED_WIFI)
                           : state == ERROR    ? errorMessage.c_str()
                                               : I18n::getInstance().get(workingLabel);
      drawStatus(layout.body, status);
    }
    DictionaryPanel::clearButtonHints(renderer);
  }

  const bool picking = state == PICKING;
  const char* prev = picking ? tr(STR_DIR_UP) : paged && currentPage > 0 ? "<" : "";
  const char* next = picking ? tr(STR_DIR_DOWN) : paged && currentPage + 1 < textPages.pageCount() ? ">" : "";
  const auto labels = mappedInput.mapLabels(tr(STR_BACK), picking ? tr(STR_SELECT) : "", prev, next);
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}
