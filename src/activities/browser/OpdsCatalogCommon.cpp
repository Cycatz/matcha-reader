#include "OpdsCatalogCommon.h"

#include <HalStorage.h>
#include <LibraryBuilder.h>
#include <Logging.h>

#include "CrossPointSettings.h"
#include "OpdsTokenStore.h"
#include "network/HttpDownloader.h"
#include "util/BookCacheUtils.h"
#include "util/OpdsFeedError.h"
#include "util/OpdsFilename.h"

namespace opds_catalog {
namespace {

// Accept-Language from the reader's UI language, so servers that localize the
// catalog (e.g. Lirtuel) return it translated. Primary subtag plus an English
// fallback; derived from the exposed LANGUAGE_CODES table (e.g. "FR" -> "fr").
std::string uiAcceptLanguage() {
  const char* code = LANGUAGE_CODES[static_cast<int>(SETTINGS.language)];
  std::string lang;
  for (const char* p = code; *p && *p != '_'; ++p) {
    lang += (*p >= 'A' && *p <= 'Z') ? static_cast<char>(*p + 32) : *p;
  }
  if (lang.empty() || lang == "en") return "en";
  return lang + ",en;q=0.8";
}

// Token-store key: URL plus username, so two accounts on the same server
// keep separate tokens. \x1f (unit separator) can't appear in either field.
std::string tokenKey(const OpdsServer& server) { return server.url + '\x1f' + server.username; }

// Tells a dead server from a catalog that wants a password; both are a bare
// "failed" to the fetch itself. Read right after a failed fetch.
StrId feedFailureMessage() {
  switch (classifyFeedFailure(HttpDownloader::lastStatus(), HttpDownloader::lastAnswerRedirected())) {
    case OpdsFeedError::Unreachable:
      return StrId::STR_FEED_UNREACHABLE;
    case OpdsFeedError::Unauthorized:
      return StrId::STR_FEED_UNAUTHORIZED;
    case OpdsFeedError::Redirected:
      return StrId::STR_FEED_REDIRECTED;
    case OpdsFeedError::ServerError:
      return StrId::STR_FEED_SERVER_ERROR;
    case OpdsFeedError::Other:
      break;
  }
  return StrId::STR_FETCH_FEED_FAILED;
}

}  // namespace

void setUpClient(OpdsHttpTransport& transport, freeink::opds::OpdsClient& client, const OpdsServer& server) {
  // Keep these two setServer calls paired, with the same URL: the transport scopes the
  // credentials and headers the client hands it to that URL's origin.
  transport.setServer(server.url, server.activeCustomHeaders());
  client.setServer(server.url, server.username, server.password, server.activeCustomHeaders());
  const OpdsTokens t = OPDS_TOKENS.get(tokenKey(server));
  client.setTokens(t.accessToken, t.refreshToken, t.refreshUrl);
  client.resetAuthState();
  client.setAcceptLanguage(uiAcceptLanguage());
}

bool persistTokens(const freeink::opds::OpdsClient& client, const OpdsServer& server) {
  OpdsTokens tokens;
  tokens.accessToken = client.accessToken();
  tokens.refreshToken = client.refreshToken();
  tokens.refreshUrl = client.refreshUrl();
  const bool persisted = OPDS_TOKENS.put(tokenKey(server), tokens);
  if (!persisted) {
    // Best-effort cache: on failure the reader just re-authenticates next session.
    LOG_ERR("OPDS", "Failed to persist OPDS tokens for %s", server.url.c_str());
  }
  return persisted;
}

StrId fetchStatusMessage(const freeink::opds::OpdsClient::FetchStatus status) {
  switch (status) {
    case freeink::opds::OpdsClient::FetchStatus::CredentialsMissing:
      return StrId::STR_SET_CREDENTIALS_FIRST;
    case freeink::opds::OpdsClient::FetchStatus::AuthFailed:
      return StrId::STR_OPDS_AUTH_FAILED;
    case freeink::opds::OpdsClient::FetchStatus::ParseFailed:
      return StrId::STR_PARSE_FEED_FAILED;
    default:
      return feedFailureMessage();
  }
}

std::string downloadDestination(const OpdsServer& server, const OpdsEntry& book) {
  // Normalized again here: the global folder can also be set over /api/settings,
  // which stores it as sent. A refused folder downloads to SD root.
  const char* configured = server.downloadFolder.empty() ? SETTINGS.opdsDownloadFolder : server.downloadFolder.c_str();
  std::string normalized;
  if (!normalizeOpdsFolder(configured, normalized)) {
    LOG_ERR("OPDS", "Download folder not allowed: %s, using SD root", configured);
  }
  const char* folder = normalized.c_str();  // "" => SD root
  bool haveFolder = folder[0] != '\0';
  if (haveFolder && !Storage.exists(folder) && !Storage.mkdir(folder)) {
    // exists()-guard first: mkdir's return-on-existing is unconfirmed, and every
    // existing caller checks exists() before mkdir. On real failure, fall back
    // to SD root so the download is never lost.
    LOG_ERR("OPDS", "mkdir failed for %s, using SD root", folder);
    haveFolder = false;
  }
  // Titles are unbounded (a fixed char[] would truncate). Cold path (a
  // multi-second download follows), so one reserve'd owning string is right.
  std::string filename;
  filename.reserve(96);
  if (haveFolder) filename += folder;
  filename += '/';
  filename += opdsBookFilename(book.author, book.title, static_cast<OpdsFilenameFormat>(SETTINGS.opdsFilenameFormat));
  return filename;
}

// A purchase link (or any misbehaving endpoint) can answer 200 with an HTML
// page; a real EPUB is a ZIP container. Check the magic before accepting the
// file, then register it with the caches.
bool verifyAndRegisterEpub(const std::string& filename) {
  uint8_t magic[4] = {0};
  {
    HalFile check;
    if (Storage.openFileForRead("OPDS", filename.c_str(), check)) {
      check.read(magic, sizeof(magic));
    }
    if (check.isOpen()) check.close();  // close before any remove() on the same path
  }
  if (!(magic[0] == 'P' && magic[1] == 'K' && magic[2] == 3 && magic[3] == 4)) {
    LOG_ERR("OPDS", "Downloaded file is not an EPUB (magic %02x%02x%02x%02x)", magic[0], magic[1], magic[2], magic[3]);
    Storage.remove(filename.c_str());
    return false;
  }
  clearBookCache(filename);
  library::markLibraryIndexDirty();
  return true;
}

}  // namespace opds_catalog
