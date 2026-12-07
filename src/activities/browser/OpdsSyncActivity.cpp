#include "OpdsSyncActivity.h"

#include <FontCacheManager.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Logging.h>
#include <OpdsFeedParser.h>
#include <Serialization.h>
#include <WiFi.h>

#include "MappedInputManager.h"
#include "OpdsCatalogCommon.h"
#include "SilentRestart.h"
#include "components/CatalogScreens.h"
#include "components/UITheme.h"
#include "util/UrlUtils.h"

namespace {
// The books a sync still has to download, so heap stays flat however long the catalog is.
constexpr const char* SYNC_QUEUE_PATH = "/.crosspoint/opds_sync.bin";
// Guards against a feed whose next links never end.
constexpr int MAX_SYNC_PAGES = 100;
}  // namespace

OpdsSyncActivity::OpdsSyncActivity(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                   std::vector<OpdsServer> catalogs, const Origin origin)
    : CatalogActivity("OpdsSync", renderer, mappedInput),
      catalogs(std::move(catalogs)),
      origin(origin),
      current(this->catalogs.size()) {
  running = true;
}

std::vector<OpdsServer> OpdsSyncActivity::catalogsWithFolder() {
  std::vector<OpdsServer> withFolder;
  withFolder.reserve(OPDS_STORE.getCount());
  for (const auto& server : OPDS_STORE.getServers()) {
    if (!server.downloadFolder.empty()) withFolder.push_back(server);
  }
  return withFolder;
}

void OpdsSyncActivity::onEnter() {
  CatalogActivity::onEnter();
  opdsClient.onStatus(&OpdsSyncActivity::onClientStatus, this);
  if (catalogs.empty()) {
    state = State::DONE;
    requestUpdate();
    return;
  }
  state = State::CHECK_WIFI;
  statusMessage = tr(STR_CHECKING_WIFI);
  checkAndConnectWifi();
}

void OpdsSyncActivity::onExit() {
  resumeGlyphSlab();
  Activity::onExit();
  // The browser underneath owns Wi-Fi; with no catalog to sync, Wi-Fi never started.
  if (origin == Origin::Catalog || catalogs.empty()) return;
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(false);
    delay(30);
  }
  // Also when Wi-Fi did not start: on boards that restart after Wi-Fi, this replaced Home or the book.
  if (origin == Origin::ShortcutInReader) {
    silentRestartToReader();
  } else {
    silentRestart();
  }
}

void OpdsSyncActivity::startBrowse() {
  results.clear();
  results.reserve(catalogs.size());
  syncCancelled = syncTruncated = cancelDownload = false;
  if (auto* fcm = renderer.getFontCacheManager()) fcm->releaseAllFontMemory();
  int read = 0;
  StrId error = StrId::STR_FETCH_FEED_FAILED;
  for (current = 0; current < catalogs.size() && !syncCancelled; ++current) {
    const OpdsServer& server = catalogs[current];
    opds_catalog::setUpClient(opdsTransport, opdsClient, server);
    int queued = 0, downloaded = 0, skipped = 0, failed = 0;
    const bool walked = queueMissingBooks(server, queued, skipped, failed, error);
    if (walked && !syncCancelled) downloadQueuedBooks(queued, downloaded, skipped, failed);
    Storage.remove(SYNC_QUEUE_PATH);
    // Stopped before this catalog had anything to report.
    if (syncCancelled && queued + skipped + failed == 0) break;
    char summary[96];
    if (walked) {
      ++read;
      LOG_INF("OPDS", "Sync %s: %d downloaded, %d skipped, %d failed", server.name.c_str(), downloaded, skipped,
              failed);
      snprintf(summary, sizeof(summary), tr(STR_OPDS_SYNC_SUMMARY), downloaded, skipped, failed);
    } else {
      snprintf(summary, sizeof(summary), "%s", I18N.get(error));
    }
    results.push_back({server.name, summary});
  }
  current = catalogs.size();
  resumeGlyphSlab();
  // Nothing could be read: the error screen offers Retry.
  if (read == 0 && !syncCancelled) {
    fail(error);
    return;
  }
  state = State::DONE;
  requestUpdate();
}

// Back (or a Home gesture) between transfers; during one, downloadFile() pumps input itself.
bool OpdsSyncActivity::syncCancelRequested() {
  mappedInput.update(true);
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) || mappedInput.wasHomeGesture()) cancelDownload = true;
  // Only the Cancel button is live.
  if (state == State::DOWNLOADING) routeTouch(mappedInput);
  if (cancelDownload) syncCancelled = true;
  return cancelDownload;
}

bool OpdsSyncActivity::queueMissingBooks(const OpdsServer& server, int& queued, int& skipped, int& failed,
                                         StrId& error) {
  HalFile queue;
  if (!Storage.openFileForWrite("OPDS", SYNC_QUEUE_PATH, queue)) {
    error = StrId::STR_DOWNLOAD_FAILED;
    return false;
  }
  std::string pageUrl = UrlUtils::buildUrl(server.url, {});
  for (int page = 0; page < MAX_SYNC_PAGES && !pageUrl.empty(); ++page) {
    if (syncCancelRequested()) return true;
    char status[64];
    snprintf(status, sizeof(status), tr(STR_OPDS_SYNC_CHECKING), queued + skipped + failed);
    statusMessage = status;
    state = State::LOADING;
    requestUpdate(true);

    std::vector<OpdsEntry> pageEntries;
    std::string nextUrl;
    {
      OpdsFeedParser parser;
      const auto fetched = opdsClient.fetchFeed(pageUrl, parser);
      if (opdsClient.tokensDirty()) opds_catalog::persistTokens(opdsClient, server);
      if (fetched != freeink::opds::OpdsClient::FetchStatus::Ok) {
        error = opds_catalog::fetchStatusMessage(fetched);
        return false;
      }
      if (parser.truncated()) {
        LOG_ERR("OPDS", "Sync: feed page truncated to fit memory");
        syncTruncated = true;
      }
      pageEntries = parser.takeEntries();
      if (!parser.getNextPageUrl().empty()) nextUrl = UrlUtils::buildUrl(pageUrl, parser.getNextPageUrl());
    }
    for (const auto& book : pageEntries) {
      if (book.type != OpdsEntryType::BOOK) continue;
      // Purchases and LCP loans need the details page and a passphrase.
      if (book.purchase || book.lcpLicense || book.href.empty()) {
        ++failed;
        continue;
      }
      const std::string dest = opds_catalog::downloadDestination(server, book);
      if (Storage.exists(dest.c_str())) {
        ++skipped;
        continue;
      }
      const uint8_t indirect = book.indirect ? 1 : 0;
      if (!serialization::tryWriteString(queue, dest) ||
          !serialization::tryWriteString(queue, UrlUtils::buildUrl(pageUrl, book.href)) ||
          !serialization::tryWriteString(queue, book.title) || !serialization::tryWritePod(queue, indirect)) {
        error = StrId::STR_DOWNLOAD_FAILED;
        return false;
      }
      ++queued;
    }
    pageUrl = nextUrl == pageUrl ? std::string() : std::move(nextUrl);
  }
  return true;
}

void OpdsSyncActivity::downloadQueuedBooks(const int queued, int& downloaded, int& skipped, int& failed) {
  HalFile queue;
  if (queued > 0 && !Storage.openFileForRead("OPDS", SYNC_QUEUE_PATH, queue)) {
    failed += queued;
    return;
  }
  std::string dest, url, title;
  for (int n = 1; n <= queued; ++n) {
    uint8_t indirect = 0;
    if (!serialization::readString(queue, dest) || !serialization::readString(queue, url) ||
        !serialization::readString(queue, title) || !serialization::readPod(queue, indirect)) {
      failed += queued - n + 1;
      return;
    }
    if (syncCancelRequested()) return;
    // Two feed entries can map to one file name.
    if (Storage.exists(dest.c_str())) {
      ++skipped;
      continue;
    }
    char counter[24];
    snprintf(counter, sizeof(counter), "(%d/%d) ", n, queued);
    beginDownload(counter + title);
    if (indirect) {
      std::string resolved;
      bool resolvedEpub = false;
      if (!opdsClient.resolveIndirect(url, resolved, resolvedEpub)) {
        ++failed;
        continue;
      }
      url = std::move(resolved);
    }
    const freeink::opds::HttpAuth auth = opdsTransport.authFor(url, opdsClient.downloadAuth());
    std::vector<HttpDownloader::Header> headers = auth.headers;
    if (!auth.bearer.empty()) headers.push_back({"Authorization", "Bearer " + auth.bearer});
    const auto result = downloadFile(url, dest, auth.username, auth.password, headers);
    if (result == HttpDownloader::ABORTED) {
      syncCancelled = true;
      return;
    }
    if (result == HttpDownloader::OK && opds_catalog::verifyAndRegisterEpub(dest)) {
      ++downloaded;
    } else {
      LOG_ERR("OPDS", "Sync: %s failed (%d)", dest.c_str(), static_cast<int>(result));
      ++failed;
    }
  }
}

void OpdsSyncActivity::onClientStatus(void* ctx, const freeink::opds::ClientPhase phase) {
  if (phase != freeink::opds::ClientPhase::SigningIn) return;
  auto* self = static_cast<OpdsSyncActivity*>(ctx);
  self->statusMessage = tr(STR_OPDS_SIGNING_IN);
  self->requestUpdate(true);
}

const char* OpdsSyncActivity::title() const {
  // A catalog's own Sync row keeps its name; the button action names the catalog being synced.
  const size_t shown = origin == Origin::Catalog ? 0 : current;
  if (shown >= catalogs.size()) return tr(STR_SYNC_CATALOGS);
  return catalogs[shown].name.empty() ? tr(STR_OPDS_BROWSER) : catalogs[shown].name.c_str();
}

bool OpdsSyncActivity::handleCustomInput() {
  if (state != State::DONE) return CatalogActivity::handleCustomInput();
  int x = 0, y = 0;
  if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
      mappedInput.wasReleased(MappedInputManager::Button::Confirm) || mappedInput.wasScreenTapped(x, y)) {
    finish();
  }
  return true;
}

void OpdsSyncActivity::buildScreen(UiScreen& screen) {
  screenHeader(screen, title());
  if (buildStatusScreen(screen, /*boldError=*/false, /*showDownloadTotal=*/true)) return;
  if (catalogs.empty()) {
    catalogCenteredBlock(screen, {{tr(STR_OPDS_SYNC_NO_FOLDERS), true}});
    return;
  }
  // Heading, a name and a count line per catalog, and the truncation note. The store holds 8 catalogs.
  constexpr int MAX_LINES = 2 + 2 * 8;
  CatalogLine lines[MAX_LINES];
  int count = 0;
  lines[count++] = {syncCancelled ? tr(STR_OPDS_SYNC_CANCELLED) : tr(STR_OPDS_SYNC_DONE), true};
  for (const auto& result : results) {
    if (count + 3 > MAX_LINES) break;
    // The header already names a single catalog.
    if (origin != Origin::Catalog) lines[count++] = {result.name.c_str(), true};
    lines[count++] = {result.summary.c_str()};
  }
  if (syncTruncated) lines[count++] = {tr(STR_OPDS_SYNC_TRUNCATED)};
  catalogCenteredBlock(screen, lines, count);
}

void OpdsSyncActivity::drawFooter() {
  MappedInputManager::Labels labels;
  switch (state) {
    case State::DOWNLOADING:
      labels = mappedInput.mapLabels(tr(STR_CANCEL), "", "", "");
      break;
    case State::ERROR:
      labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_RETRY), "", "");
      break;
    case State::DONE:
      labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_OK_BUTTON), "", "");
      break;
    default:
      labels = mappedInput.mapLabels(tr(STR_BACK), "", "", "");
      break;
  }
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
}
