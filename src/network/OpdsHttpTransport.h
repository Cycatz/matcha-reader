#pragma once
#include <OpdsTransport.h>

#include <string>
#include <vector>

/**
 * Firmware implementation of the SDK OpdsClient's transport: streaming GET and
 * form POST over HttpDownloader (esp_http_client + wolfSSL), and URL joining
 * through UrlUtils. One instance is shared by an OpdsClient.
 *
 * Credentials and the server's custom headers (e.g. a Cloudflare Access service
 * token) go only to the catalog server's own origin: a link or form on another
 * host gets none.
 */
class OpdsHttpTransport final : public freeink::opds::OpdsTransport {
 public:
  // The catalog URL that scopes the custom headers, and the headers themselves
  // (also added to the OAuth token POST, which the SDK sends without them).
  // Call it together with OpdsClient::setServer() and the same URL: a stale
  // origin here withholds the credentials from the new server and lets them
  // go to links that point at the old one.
  void setServer(const std::string& serverUrl, std::vector<freeink::opds::HttpHeader> headers);

  // `auth` for a request to `url`: unchanged on the catalog's origin; for any
  // other host, no Basic or Bearer credentials and no custom headers.
  freeink::opds::HttpAuth authFor(const std::string& url, const freeink::opds::HttpAuth& auth) const;

  freeink::opds::HttpResult get(const std::string& url, const freeink::opds::HttpAuth& auth, const char* accept,
                                const char* acceptLanguage, bool captureErrorBody,
                                const freeink::opds::OpdsDataSink& onChunk) override;

  bool postForm(const std::string& url, const std::string& body, std::string& outResponse, int& outStatus) override;

  std::string resolveUrl(const std::string& base, const std::string& ref) override;

 private:
  std::string serverOrigin;
  std::vector<freeink::opds::HttpHeader> serverHeaders;
};
