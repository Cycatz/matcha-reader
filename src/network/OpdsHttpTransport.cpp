#include "OpdsHttpTransport.h"

#include <ResumableFetch.h>

#include "network/HttpDownloader.h"
#include "util/UrlUtils.h"

namespace fo = freeink::opds;

void OpdsHttpTransport::setServer(const std::string& serverUrl, std::vector<fo::HttpHeader> headers) {
  serverOrigin = freeink::fetchOrigin(serverUrl);
  serverHeaders = std::move(headers);
}

namespace {
bool sameOrigin(const std::string& origin, const std::string& url) {
  return !origin.empty() && freeink::fetchOrigin(url) == origin;
}
}  // namespace

fo::HttpAuth OpdsHttpTransport::authFor(const std::string& url, const fo::HttpAuth& auth) const {
  if (sameOrigin(serverOrigin, url)) return auth;
  return {};
}

fo::HttpResult OpdsHttpTransport::get(const std::string& url, const fo::HttpAuth& auth, const char* accept,
                                      const char* acceptLanguage, const bool captureErrorBody,
                                      const fo::OpdsDataSink& onChunk) {
  int status = 0;
  const fo::HttpAuth scoped = authFor(url, auth);
  HttpDownloader::FetchOptions options;
  options.username = scoped.username;
  options.password = scoped.password;
  options.bearer = scoped.bearer;
  options.headers = scoped.headers;
  if (accept) options.accept = accept;
  if (acceptLanguage) options.acceptLanguage = acceptLanguage;
  options.captureErrorBody = captureErrorBody;
  options.statusOut = &status;
  const bool ok = HttpDownloader::fetchUrl(url, onChunk, options);
  return fo::HttpResult{ok, status};
}

bool OpdsHttpTransport::postForm(const std::string& url, const std::string& body, std::string& outResponse,
                                 int& outStatus) {
  return HttpDownloader::postForm(url, body, outResponse, &outStatus,
                                  sameOrigin(serverOrigin, url) ? serverHeaders : std::vector<fo::HttpHeader>{});
}

std::string OpdsHttpTransport::resolveUrl(const std::string& base, const std::string& ref) {
  return UrlUtils::buildUrl(base, ref);
}
