#pragma once

#include <string>
#include <vector>

#include "activities/Activity.h"
#include "ai/AiProtocol.h"
#include "components/MarkupTextPages.h"
#include "components/themes/BaseTheme.h"
#include "util/ButtonNavigator.h"

// Ask AI: the action menu in the floating panel over the page, then POST <base>/run with the
// context the reader saved (ai::metaPath and the group files), and the reply shown as the reply
// asks: the panel, full screen, a toast, or a 1-bit image. The menu comes from the device's own
// actions plus the server's cached list, so it opens without the network; only the very first use
// (no cache yet) and "Refresh actions" fetch GET <base>/actions. Wi-Fi, TLS heap gates and the exit
// restart work as in EpubReaderTranslationActivity.
class AiActivity final : public Activity {
 public:
  // resumedAction: the action JSON stashed before a silent restart for a fresh heap ("refresh":
  // true for a menu refresh); empty for a normal start from the reader.
  AiActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string resumedAction = "");

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool preventAutoSleep() override { return state == CONNECTING || state == WIFI_SELECTION || state == WORKING; }

  static std::string pendingPath();

 private:
  enum State { PICKING, CONNECTING, WIFI_SELECTION, WORKING, SHOW_PANEL, SHOW_FULLSCREEN, SHOW_TOAST, SHOW_IMAGE, ERROR };
  enum Goal { GOAL_FETCH_ACTIONS, GOAL_RUN };

  State state = PICKING;
  Goal goal = GOAL_RUN;
  bool resumed = false;
  std::string resumedAction;
  std::vector<ai::Action> actions;
  int selected = 0;
  ai::Action chosen;
  ai::Reply reply;
  std::string errorMessage;
  StrId workingLabel = StrId::STR_AI_ASKING;
  MarkupTextPages textPages;
  int currentPage = 0;
  unsigned long connectStartMs = 0;
  unsigned long toastUntilMs = 0;
  bool restoreBackgroundPending = false;
  bool networkUsed = false;
  ButtonNavigator buttonNavigator;

  void loadActions();
  int rowCount() const { return static_cast<int>(actions.size()) + 1; }  // + "Refresh actions"
  void choose(int row);
  void startNetwork(Goal next);
  bool stashAndRestart();
  bool startQuickConnect();
  void pollQuickConnect();
  void startWifiSelection();
  void onWifiComplete(bool success);
  bool tlsHeapOk();
  bool fetchActions();
  bool runAction();
  bool downloadImage();
  void showReply();
  void fail(std::string message);
  void stepPage(int direction);
  void cancel();
  void drawPicker(const Rect& body);
  void drawStatus(const Rect& body, const char* text);
};
