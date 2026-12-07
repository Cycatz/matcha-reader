#pragma once
#include <I18n.h>
#include <OpdsClient.h>
#include <OpdsEntry.h>

#include <string>

#include "OpdsServerStore.h"
#include "network/OpdsHttpTransport.h"

// What the OPDS browser and the catalog sync both do with one catalog.
namespace opds_catalog {

// Points the transport and client at the server, restores its saved tokens and resets the
// per-session auth latches.
void setUpClient(OpdsHttpTransport& transport, freeink::opds::OpdsClient& client, const OpdsServer& server);

// Saves the client's tokens for the server. False (logged) when the SD write failed.
bool persistTokens(const freeink::opds::OpdsClient& client, const OpdsServer& server);

// The message for a feed fetch that did not return Ok. Read right after the fetch.
StrId fetchStatusMessage(freeink::opds::OpdsClient::FetchStatus status);

// SD path for a book: the catalog's own download folder (else the global one) + filename format.
std::string downloadDestination(const OpdsServer& server, const OpdsEntry& book);

// False (file removed) when the download is not a ZIP container.
bool verifyAndRegisterEpub(const std::string& filename);

}  // namespace opds_catalog
