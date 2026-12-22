#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <rex/ui/imgui_dialog.h>

struct ImFont;
struct ImFontAtlas;
struct ImGuiIO;

namespace rex {
class Runtime;
namespace system {
class AchievementManager;
}
namespace ui {
class AchievementIconCache;
class ImmediateDrawer;
}
}

namespace blur {

void AddGameMenuFonts(ImFontAtlas* atlas);
struct MenuLook {
  ImFont* font = nullptr;
  float size = 0.0f;
  ImVec4 bg, accent, accent_dim, text, text_dim;
  float rounding = 0.0f, border = 0.0f;
};
MenuLook GameMenuLook(const ImGuiIO& io);

class GameMenuDialog : public rex::ui::ImGuiDialog {
 public:
  GameMenuDialog(rex::ui::ImGuiDrawer* drawer, std::filesystem::path config_path,
                 std::function<rex::Runtime*()> runtime, std::function<rex::ui::ImmediateDrawer*()> immediate_drawer);
  ~GameMenuDialog() override;

  void Toggle();
  bool WantsFrame() const override { return state_ != State::kClosed || DiagOpenPending(); }
  static bool DiagOpenPending();

  struct Choice {
    std::string label, raw, toml;
  };
  struct Setting {
    std::string label, key, help;
    bool restart = false;
    bool always_in_file = true;
    bool apply_on_close = false;
    std::vector<Choice> choices;
    std::vector<std::string> mirrors;
    int value = 0;
    int running = 0;
    int default_choice = 0;
    std::string custom;
    bool dirty = false;
  };

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  enum class State { kClosed, kOpening, kOpen, kClosing };
  enum Tab { kGeneral, kGraphics, kMenu, kAchievements, kTabCount, kPages = kAchievements, kP1 = kTabCount };

  void Open();
  void BeginClose();
  void LoadValues();
  void Change(Setting& s, int step);
  void Apply(Setting& s);
  void Save();
  bool AnyButtonDown() const;
  int UiLanguage() const;
  void Relabel();
  rex::system::AchievementManager* Achievements() const;
  int RowCount() const;

  void DrawTabs(float width);
  void DrawSettingsRows(std::vector<Setting>& rows, bool controls, int player);
  void DrawAchievements();
  void DrawFooter(float height);
  float FooterHeight(float width) const;
  float FooterKeysHeight() const;

  std::filesystem::path config_path_;
  std::function<rex::Runtime*()> runtime_;
  std::function<rex::ui::ImmediateDrawer*()> immediate_drawer_;
  std::unique_ptr<rex::ui::AchievementIconCache> icons_;

  State state_ = State::kClosed;
  int tab_ = kGeneral;
  int row_[kTabCount] = {};
  bool scroll_to_row_ = false;
  std::vector<Setting> settings_[kPages];
  std::vector<Setting> controls_[4];
  bool loaded_ = false;
  float row_height_ = 0.0f;
  uint32_t draws_since_open_ = 0;
};

using GameMenuRowsHook = void (*)(std::vector<GameMenuDialog::Setting>& settings, int language_row,
                                  const std::string& file);
void SetGameMenuRows(GameMenuRowsHook hook);
const char* GameMenuText(int id);
std::vector<GameMenuDialog::Setting> GameMenuSettingsRows(int language_row, const std::string& file);
std::string GameMenuCurrentRaw(const GameMenuDialog::Setting& s);

}
