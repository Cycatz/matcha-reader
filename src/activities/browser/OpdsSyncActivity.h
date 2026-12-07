#pragma once
#include <OpdsClient.h>

#include <string>
#include <vector>

#include "OpdsServerStore.h"
#include "activities/CatalogActivity.h"
#include "network/OpdsHttpTransport.h"

// Downloads the books OPDS catalogs list that their download folders do not have yet, one catalog
// after another. Each catalog's root feed and its rel="next" pages are walked; sub-catalogs are
// not followed and nothing is deleted. Back stops the whole run; a summary ends it.
class OpdsSyncActivity final : public CatalogActivity {
 public:
  // Catalog: a catalog's Sync row; the browser underneath keeps Wi-Fi.
  // Shortcut, ShortcutInReader: the Sync Catalogs button action. Leaving turns Wi-Fi off and
  // restarts to Home, or back into the open book.
  enum class Origin : uint8_t { Catalog, Shortcut, ShortcutInReader };

  OpdsSyncActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::vector<OpdsServer> catalogs,
                   Origin origin);
  ~OpdsSyncActivity() override { running = false; }

  // One sync at a time: the button action is live on every screen, this one included.
  static bool isRunning() { return running; }
  // The configured catalogs that have their own download folder, in list order.
  static std::vector<OpdsServer> catalogsWithFolder();

  void onEnter() override;
  void onExit() override;

 private:
  struct CatalogResult {
    std::string name;
    std::string summary;  // the counts, or why the catalog could not be read
  };

  static inline bool running = false;
  const std::vector<OpdsServer> catalogs;
  const Origin origin;
  // Index of the catalog being synced; catalogs.size() before and after the run.
  size_t current;
  std::vector<CatalogResult> results;
  bool syncCancelled = false;
  // A feed page held more books than fit in memory, so some were not checked.
  bool syncTruncated = false;

  OpdsHttpTransport opdsTransport;  // must outlive the client
  freeink::opds::OpdsClient opdsClient{opdsTransport};

  // Runs the whole sync; called once Wi-Fi is up, and again on Retry.
  void startBrowse() override;
  // Walks one catalog's pages and queues its missing books on SD. False with the reason in error.
  bool queueMissingBooks(const OpdsServer& server, int& queued, int& skipped, int& failed, StrId& error);
  void downloadQueuedBooks(int queued, int& downloaded, int& skipped, int& failed);
  bool syncCancelRequested();
  const char* title() const;
  static void onClientStatus(void* ctx, freeink::opds::ClientPhase phase);

  // --- CatalogActivity / UiListActivity contract -----------------------------
  int listCount() const override { return 0; }
  void activateIndex(int) override {}
  bool hasSearch() const override { return false; }
  void performSearch(const std::string&) override {}
  void downloadFinished(bool) override {}
  bool handleCustomInput() override;
  void buildScreen(UiScreen& screen) override;
  void drawFooter() override;
};
