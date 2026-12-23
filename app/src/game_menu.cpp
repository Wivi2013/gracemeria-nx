#include "game_menu.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <system_error>

#include <imgui.h>

#include <rex/cvar.h>
#include <rex/logging.h>
#include <rex/platform.h>
#include <rex/runtime.h>
#include <rex/string.h>
#include <rex/system/achievement_manager.h>
#include <rex/system/kernel_state.h>
#include <rex/ui/imgui_drawer.h>
#include <rex/ui/immediate_drawer.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/overlay/achievement_icon_cache.h>

#include "game_menu_fonts.h"
#include "renut_engine/gpu/banjo_renut_tuning.h"
#include "game_menu_text.h"
#if BANJO_RENUT_RENDERER
namespace renut::gpu {
std::string OverlayDiag();
}
#endif

#include <rex/system/flags.h>
#include <rex/system/util/xdbf_utils.h>

#if REX_PLATFORM_SWITCH
#include <rex/input/switch/switch_input_driver.h>

extern "C" {
struct BlurPlFontData {
  uint32_t type, offset, size;
  void* address;
};
uint32_t plInitialize(int service_type);
uint32_t plGetSharedFontByType(BlurPlFontData* font, int shared_font_type);
int RexSwitchApplyFourCoreMode(int on);
}
#endif

REXCVAR_DEFINE_STRING(menu_color, "Green", "UI",
                      "The game menu's colour: Green, Yellow, Red, Blue, Purple, Pink, Orange, White or Rainbow");
REXCVAR_DEFINE_STRING(menu_style, "Cockpit", "UI",
                      "The game menu's style: Cockpit (the default), FlightHUD, BriefingMap, Hangar, MissileLock or "
                      "Classic (menu_color and menu_font apply). The menu changes it at once");
REXCVAR_DEFINE_BOOL(menu_shared_fonts, true, "UI",
                    "The game menu takes the console's shared fonts (System, and the CJK / Cyrillic glyphs merged into "
                    "the others). false: its own fonts only (an emulator without the system archives)");
REXCVAR_DEFINE_STRING(menu_font, "System", "UI",
                      "The game menu's font: System (the console's own), Pixel (the debug overlay's ProggyTiny), "
                      "Roboto, Karla or Cousine. The menu changes it at once (the ImGui drawer's RequestFontRebuild)");
REXCVAR_DEFINE_INT32(menu_background_opacity, 80, "UI",
                     "The game menu's black background, in percent opaque: 0 (the game shows through) to 100; 80 by "
                     "default (the user's choice; the menu's first look was 97). The menu changes it at once");

void BlurSetFrameCapLive(int fps);
int BlurFrameCapNow();

namespace blur {

static GameMenuRowsHook g_game_rows = nullptr;
void SetGameMenuRows(GameMenuRowsHook hook) { g_game_rows = hook; }

namespace {

ImFont* g_font_small = nullptr;
ImFont* g_font_large = nullptr;
ImFont* g_font_small_text = nullptr;
ImFont* g_font_large_text = nullptr;

ImFont* InAtlas(const ImGuiIO& io, ImFont* font) {
  return font && io.Fonts && io.Fonts->Fonts.contains(font) ? font : nullptr;
}
ImFont* MenuFont(const ImGuiIO& io) { return InAtlas(io, io.DisplaySize.y > 900.0f ? g_font_large : g_font_small); }
float g_size_main[2] = {22.0f, 33.0f};
float g_size_text[2] = {18.0f, 27.0f};
bool g_cjk_sizes_once = false;
float MenuFontSize(const ImGuiIO& io) { return g_size_main[io.DisplaySize.y > 900.0f ? 1 : 0]; }

ImFont* g_text_font = nullptr;
float g_text_size = 0.0f;
void PickTextFont(const ImGuiIO& io) {
  ImFont* own = InAtlas(io, io.DisplaySize.y > 900.0f ? g_font_large_text : g_font_small_text);
  g_text_font = own ? own : ImGui::GetFont();
  g_text_size = own ? g_size_text[io.DisplaySize.y > 900.0f ? 1 : 0] : ImGui::GetFontSize() * 0.8f;
}
ImVec2 TextSize(const char* text, float wrap = 0.0f) {
  return g_text_font->CalcTextSizeA(g_text_size, FLT_MAX, wrap, text);
}

int g_lang = 0;

const char* Tr(int id) {
  const char* s = kMenuTextTable[g_lang][id];
  return s ? s : kMenuTextTable[0][id];
}
std::string TrS(int id, const char* a) {
  char b[640];
  std::snprintf(b, sizeof(b), Tr(id), a);
  return b;
}
std::string TrD(int id, int a) {
  char b[640];
  std::snprintf(b, sizeof(b), Tr(id), a);
  return b;
}
std::string TrSD(int id, const char* a, int d) {
  char b[640];
  std::snprintf(b, sizeof(b), Tr(id), a, d);
  return b;
}
std::string TrDD(int id, int a, int d) {
  char b[640];
  std::snprintf(b, sizeof(b), Tr(id), a, d);
  return b;
}

int RowOfXLanguage(uint32_t x) {
  static const int kRows[] = {0, 0, 8, 2, 1, 4, 3, 9, 11, 7, 10, 5, 6};
  return x < std::size(kRows) ? kRows[x] : 0;
}

std::string ButtonName(const std::string& raw) {
  if (raw == "PLUS") return "+";
  if (raw == "MINUS") return "-";
  if (raw == "LSTICK") return Tr(C_LSTICK);
  if (raw == "RSTICK") return Tr(C_RSTICK);
  if (raw == "UP") return Tr(C_DPAD_UP);
  if (raw == "DOWN") return Tr(C_DPAD_DOWN);
  if (raw == "LEFT") return Tr(C_DPAD_LEFT);
  if (raw == "RIGHT") return Tr(C_DPAD_RIGHT);
  if (raw == "NONE") return Tr(C_NONE);
  return raw;
}

ImVec4 kBlack(0.012f, 0.020f, 0.014f, 0.97f);
ImVec4 kText(0.880f, 1.000f, 0.900f, 1.00f);
ImVec4 kTextDim(0.500f, 0.660f, 0.540f, 1.00f);
const ImVec4 kWarn(1.000f, 0.720f, 0.180f, 1.00f);

ImVec4 kAccent(0.200f, 0.930f, 0.420f, 1.00f);
ImVec4 kAccentDim(0.090f, 0.420f, 0.190f, 1.00f);
ImVec4 kAccentDark(0.050f, 0.230f, 0.105f, 1.00f);
ImVec4 kPanel(0.030f, 0.060f, 0.038f, 1.00f);
ImVec4 kPending(0.780f, 0.960f, 0.350f, 1.00f);
bool g_rainbow = false;
float g_rainbow_hue = 0.0f;

ImVec4 Hue(float h, float s = 0.72f, float v = 0.97f) {
  ImVec4 c(0, 0, 0, 1);
  ImGui::ColorConvertHSVtoRGB(h - std::floor(h), s, v, c.x, c.y, c.z);
  return c;
}

enum class Sel { kBand, kOutline, kLamp, kDiamonds };
enum class Decor { kNone, kHud, kMap, kHangar, kCockpit, kLock };
struct MenuStyle {
  const char* raw;
  Decor decor;
  Sel sel;
  ImVec4 bg, accent, dim, dark, text, text_dim;
  float rounding, border;
  ImVec2 pad;
  float font_scale;
};
ImVec4 Rgb(int hex, float a = 1.0f) {
  return ImVec4(float((hex >> 16) & 255) / 255.0f, float((hex >> 8) & 255) / 255.0f, float(hex & 255) / 255.0f, a);
}
const MenuStyle& CurrentStyle() {
  static const MenuStyle kStyles[] = {
      {"Classic", Decor::kNone, Sel::kBand, {}, {}, {}, {}, {}, {}, 10.0f, 2.0f, ImVec2(22.0f, 12.0f), 1.0f},
      {"FlightHUD", Decor::kHud, Sel::kOutline, Rgb(0x06100C, 0.97f), Rgb(0x7CF2A0), Rgb(0x2C6E48), Rgb(0x0F2A1C),
       Rgb(0xD9FFE6), Rgb(0x6FBF8C), 0.0f, 0.0f, ImVec2(30.0f, 16.0f), 1.12f},
      {"BriefingMap", Decor::kMap, Sel::kBand, Rgb(0x0B1A2E, 0.97f), Rgb(0xF2A93B), Rgb(0x2F5D8F), Rgb(0x3A2B12),
       Rgb(0xDCE7F5), Rgb(0x8FA7C4), 0.0f, 1.5f, ImVec2(22.0f, 12.0f), 1.10f},
      {"Hangar", Decor::kHangar, Sel::kLamp, Rgb(0x2A2E33, 0.97f), Rgb(0xE8C21A), Rgb(0x5A6068), Rgb(0x3D434A),
       Rgb(0xE8E6E1), Rgb(0xA9AEB4), 3.0f, 1.5f, ImVec2(22.0f, 20.0f), 1.0f},
      {"Cockpit", Decor::kCockpit, Sel::kOutline, Rgb(0x1A1C1E, 0.98f), Rgb(0xFFB547), Rgb(0x8A5A1C), Rgb(0x3A2608),
       Rgb(0xFFC870), Rgb(0xB98A3E), 8.0f, 0.0f, ImVec2(36.0f, 26.0f), 0.96f},
      {"MissileLock", Decor::kLock, Sel::kDiamonds, Rgb(0x15181D, 0.97f), Rgb(0xFF5A5A), Rgb(0x5A2A2E), Rgb(0x3A1C1F),
       Rgb(0xE9ECEF), Rgb(0x9AA2AB), 0.0f, 1.5f, ImVec2(26.0f, 12.0f), 1.0f},
  };
  const std::string& name = REXCVAR_GET(menu_style);
  for (const MenuStyle& st : kStyles)
    if (st.decor != Decor::kNone && rex::string::compare_case(name.c_str(), st.raw) == 0)
      return st;
  return kStyles[4];
}
bool StyleIs(Decor d) { return CurrentStyle().decor == d; }

void SetTheme(const std::string& name, double time) {
  const MenuStyle& st = CurrentStyle();
  if (st.decor != Decor::kNone) {
    g_rainbow = false;
    kBlack = st.bg;
    kText = st.text;
    kTextDim = st.text_dim;
    kAccent = st.accent;
    kAccentDim = st.dim;
    kAccentDark = st.dark;
    kPanel = ImVec4(st.bg.x * 1.4f, st.bg.y * 1.4f, st.bg.z * 1.4f, 1.0f);
    kPending = ImVec4(st.accent.x * 0.5f + 0.5f, st.accent.y * 0.5f + 0.5f, st.accent.z * 0.5f + 0.5f, 1.0f);
    return;
  }
  kBlack = ImVec4(0.012f, 0.020f, 0.014f, 0.97f);
  kText = ImVec4(0.880f, 1.000f, 0.900f, 1.00f);
  kTextDim = ImVec4(0.500f, 0.660f, 0.540f, 1.00f);
  struct Named {
    const char* name;
    float r, g, b;
  };
  static const Named kNamed[] = {
      {"Yellow", 0.98f, 0.86f, 0.20f}, {"Red", 0.96f, 0.27f, 0.25f},    {"Blue", 0.27f, 0.56f, 1.00f},
      {"Purple", 0.67f, 0.42f, 1.00f}, {"Pink", 1.00f, 0.44f, 0.76f},   {"Orange", 1.00f, 0.58f, 0.17f},
      {"White", 0.93f, 0.93f, 0.93f},
  };
  g_rainbow = rex::string::compare_case(name.c_str(), "Rainbow") == 0;
  ImVec4 a(0.200f, 0.930f, 0.420f, 1.0f);
  bool green = !g_rainbow;
  if (g_rainbow) {
    g_rainbow_hue = float(std::fmod(time / 12.0, 1.0));
    a = Hue(g_rainbow_hue);
  } else {
    for (const Named& n : kNamed)
      if (rex::string::compare_case(name.c_str(), n.name) == 0) {
        a = ImVec4(n.r, n.g, n.b, 1.0f);
        green = false;
      }
  }
  if (green) {
    kAccent = ImVec4(0.200f, 0.930f, 0.420f, 1.00f);
    kAccentDim = ImVec4(0.090f, 0.420f, 0.190f, 1.00f);
    kAccentDark = ImVec4(0.050f, 0.230f, 0.105f, 1.00f);
    kPanel = ImVec4(0.030f, 0.060f, 0.038f, 1.00f);
    kPending = ImVec4(0.780f, 0.960f, 0.350f, 1.00f);
    return;
  }
  auto scale = [&](float f, float base) { return ImVec4(a.x * f + base, a.y * f + base, a.z * f + base, 1.0f); };
  kAccent = a;
  kAccentDim = scale(0.45f, 0.0f);
  kAccentDark = scale(0.24f, 0.0f);
  kPanel = scale(0.06f, 0.015f);
  kPending = ImVec4(a.x * 0.5f + 0.5f, a.y * 0.5f + 0.5f, a.z * 0.5f + 0.38f, 1.0f);
}

ImU32 U32(const ImVec4& c, float alpha = 1.0f) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }

void DrawStyleDecor(ImDrawList* dl, ImVec2 a, ImVec2 b, float font, float alpha) {
  const MenuStyle& st = CurrentStyle();
  const float w = b.x - a.x, h = b.y - a.y;
  switch (st.decor) {
    case Decor::kHud: {
      const ImU32 c = U32(kAccent), t = U32(kAccentDim, 0.9f);
      const float L = font * 1.3f, th = 2.5f, i = 6.0f;
      const ImVec2 c0(a.x + i, a.y + i), c1(b.x - i, a.y + i), c2(a.x + i, b.y - i), c3(b.x - i, b.y - i);
      dl->AddLine(c0, ImVec2(c0.x + L, c0.y), c, th), dl->AddLine(c0, ImVec2(c0.x, c0.y + L), c, th);
      dl->AddLine(c1, ImVec2(c1.x - L, c1.y), c, th), dl->AddLine(c1, ImVec2(c1.x, c1.y + L), c, th);
      dl->AddLine(c2, ImVec2(c2.x + L, c2.y), c, th), dl->AddLine(c2, ImVec2(c2.x, c2.y - L), c, th);
      dl->AddLine(c3, ImVec2(c3.x - L, c3.y), c, th), dl->AddLine(c3, ImVec2(c3.x, c3.y - L), c, th);
      int k = 0;
      for (float y = a.y + L + 14.0f; y < b.y - L - 10.0f; y += 14.0f, ++k) {
        const float len = (k % 5 == 0) ? 12.0f : 6.0f;
        dl->AddLine(ImVec2(a.x + i + 4.0f, y), ImVec2(a.x + i + 4.0f + len, y), t, 1.5f);
        dl->AddLine(ImVec2(b.x - i - 4.0f, y), ImVec2(b.x - i - 4.0f - len, y), t, 1.5f);
      }
      break;
    }
    case Decor::kMap: {
      const ImU32 g = U32(kAccentDim, 0.30f * alpha), cl = U32(kAccentDim, 0.55f * alpha);
      const float cell = std::max(24.0f, font * 1.45f);
      for (float x = a.x + cell; x < b.x; x += cell)
        dl->AddLine(ImVec2(x, a.y + 1.0f), ImVec2(x, b.y - 1.0f), g, 1.0f);
      for (float y = a.y + cell; y < b.y; y += cell)
        dl->AddLine(ImVec2(a.x + 1.0f, y), ImVec2(b.x - 1.0f, y), g, 1.0f);
      for (int k = 0; k < 4; ++k) {
        const float o = float(k) * h * 0.07f;
        dl->AddBezierCubic(ImVec2(a.x + w * 0.45f, b.y - h * 0.05f - o * 0.3f), ImVec2(a.x + w * 0.62f, b.y - h * 0.55f - o),
                           ImVec2(a.x + w * 0.80f, b.y - h * 0.20f - o), ImVec2(b.x - 2.0f, b.y - h * 0.60f - o), cl, 1.5f);
      }
      const ImVec2 tg(a.x + w * 0.78f, b.y - h * 0.42f);
      const float r = font * 0.9f;
      dl->AddCircle(tg, r, U32(kAccent, 0.45f * alpha), 32, 1.5f);
      dl->AddLine(ImVec2(tg.x - r * 1.5f, tg.y), ImVec2(tg.x + r * 1.5f, tg.y), U32(kAccent, 0.35f * alpha), 1.0f);
      dl->AddLine(ImVec2(tg.x, tg.y - r * 1.5f), ImVec2(tg.x, tg.y + r * 1.5f), U32(kAccent, 0.35f * alpha), 1.0f);
      break;
    }
    case Decor::kHangar: {
      const float band = 9.0f, step = 18.0f;
      const ImU32 y = U32(kAccent), k = U32(ImVec4(0.105f, 0.114f, 0.125f, 1.0f));
      for (int edge = 0; edge < 2; ++edge) {
        const float y0 = edge ? b.y - band - 1.0f : a.y + 1.0f, y1 = y0 + band;
        dl->PushClipRect(ImVec2(a.x + 4.0f, y0), ImVec2(b.x - 4.0f, y1), true);
        dl->AddRectFilled(ImVec2(a.x, y0), ImVec2(b.x, y1), k);
        for (float x = a.x - band; x < b.x + band; x += step)
          dl->AddQuadFilled(ImVec2(x, y1), ImVec2(x + band, y0), ImVec2(x + band + step * 0.5f, y0),
                            ImVec2(x + step * 0.5f, y1), y);
        dl->PopClipRect();
      }
      const ImU32 rv = U32(kAccentDim);
      for (const ImVec2 p : {ImVec2(a.x + 9.0f, a.y + band + 9.0f), ImVec2(b.x - 9.0f, a.y + band + 9.0f),
                             ImVec2(a.x + 9.0f, b.y - band - 9.0f), ImVec2(b.x - 9.0f, b.y - band - 9.0f)})
        dl->AddCircleFilled(p, 3.0f, rv, 12);
      break;
    }
    case Decor::kCockpit: {
      const float inset = 14.0f;
      const ImVec2 sa(a.x + inset, a.y + inset), sb(b.x - inset, b.y - inset);
      dl->AddRectFilled(sa, sb, U32(Rgb(0x120B02, 0.98f * alpha)), 6.0f);
      dl->AddRect(sa, sb, U32(Rgb(0x3A3D40)), 6.0f, 0, 3.0f);
      for (float y = sa.y + 3.0f; y < sb.y - 3.0f; y += 3.0f)
        dl->AddLine(ImVec2(sa.x + 4.0f, y), ImVec2(sb.x - 4.0f, y), U32(kAccent, 0.035f), 1.0f);
      const ImU32 key = U32(Rgb(0x3A3D40)), keyl = U32(Rgb(0x55595E));
      for (int k = 0; k < 5; ++k) {
        const float y = sa.y + (sb.y - sa.y) * (0.14f + 0.18f * float(k));
        for (const float x : {a.x + 3.0f, b.x - 11.0f}) {
          dl->AddRectFilled(ImVec2(x, y - 12.0f), ImVec2(x + 8.0f, y + 12.0f), key, 2.0f);
          dl->AddRect(ImVec2(x, y - 12.0f), ImVec2(x + 8.0f, y + 12.0f), keyl, 2.0f);
        }
      }
      break;
    }
    case Decor::kLock: {
      dl->AddRectFilled(ImVec2(a.x, a.y), ImVec2(b.x, a.y + 4.0f), U32(kAccent));
      const ImU32 c = U32(kAccent, 0.7f);
      const float L = font * 0.9f, i = 8.0f;
      for (const ImVec2 p : {ImVec2(a.x + i, a.y + i + 4.0f), ImVec2(b.x - i, a.y + i + 4.0f), ImVec2(a.x + i, b.y - i),
                             ImVec2(b.x - i, b.y - i)}) {
        const float sx = p.x < (a.x + b.x) * 0.5f ? 1.0f : -1.0f, sy = p.y < (a.y + b.y) * 0.5f ? 1.0f : -1.0f;
        dl->AddLine(p, ImVec2(p.x + L * sx, p.y), c, 2.0f);
        dl->AddLine(p, ImVec2(p.x, p.y + L * sy), c, 2.0f);
      }
      break;
    }
    case Decor::kNone:
      break;
  }
}

ImVec4 BackgroundBlack() {
  const int percent = std::clamp(int(REXCVAR_GET(menu_background_opacity)), 0, 100);
  return ImVec4(kBlack.x, kBlack.y, kBlack.z, float(percent) / 100.0f);
}

struct FileEdit {
  std::string key;
  bool remove = false;
  std::string toml;
};

std::string Trim(const std::string& s) {
  size_t a = s.find_first_not_of(" \t");
  size_t b = s.find_last_not_of(" \t\r");
  return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

bool LineIsKey(const std::string& line, const std::string& key) {
  const std::string t = Trim(line);
  if (t.size() <= key.size() || t.compare(0, key.size(), key) != 0)
    return false;
  size_t i = key.size();
  while (i < t.size() && (t[i] == ' ' || t[i] == '\t'))
    ++i;
  return i < t.size() && t[i] == '=';
}

bool IsTableLine(const std::string& line, std::string* name) {
  const std::string t = Trim(line);
  if (t.size() < 3 || t.front() != '[' || t.back() != ']')
    return false;
  if (name)
    *name = t.substr(1, t.size() - 2);
  return true;
}

bool UpdateConfigFile(const std::filesystem::path& path, const std::vector<FileEdit>& edits) {
  std::string text;
  {
    std::ifstream in(path, std::ios::binary);
    if (in)
      text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const bool crlf = text.find("\r\n") != std::string::npos;
  std::vector<std::string> lines;
  {
    size_t start = 0;
    while (start < text.size()) {
      size_t end = text.find('\n', start);
      if (end == std::string::npos)
        end = text.size();
      std::string line = text.substr(start, end - start);
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      lines.push_back(std::move(line));
      start = end + 1;
    }
  }
  for (const FileEdit& e : edits) {
    std::string table, sub = e.key;
    if (e.key.rfind("input_p", 0) == 0 && e.key.size() > 9 && e.key[8] == '_') {
      const std::string want = e.key.substr(0, 8);
      for (const std::string& l : lines) {
        std::string name;
        if (IsTableLine(l, &name) && name == want) {
          table = want;
          sub = e.key.substr(9);
          break;
        }
      }
    }
    size_t begin = 0, end = lines.size();
    if (table.empty()) {
      for (size_t i = 0; i < lines.size(); ++i)
        if (IsTableLine(lines[i], nullptr)) {
          end = i;
          break;
        }
    } else {
      for (size_t i = 0; i < lines.size(); ++i) {
        std::string name;
        if (IsTableLine(lines[i], &name) && name == table) {
          begin = i + 1;
          end = lines.size();
          for (size_t j = begin; j < lines.size(); ++j)
            if (IsTableLine(lines[j], nullptr)) {
              end = j;
              break;
            }
          break;
        }
      }
    }
    bool found = false;
    for (size_t i = begin; i < end; ++i) {
      if (!LineIsKey(lines[i], sub))
        continue;
      found = true;
      if (e.remove)
        lines.erase(lines.begin() + long(i));
      else
        lines[i] = sub + " = " + e.toml;
      break;
    }
    if (!found && !e.remove) {
      size_t at = end;
      while (at > begin && Trim(lines[at - 1]).empty())
        --at;
      lines.insert(lines.begin() + long(at), sub + " = " + e.toml);
    }
  }
  std::string out;
  for (const std::string& l : lines) {
    out += l;
    out += crlf ? "\r\n" : "\n";
  }
  std::filesystem::path temporary = path;
  temporary += ".tmp";
  {
    std::ofstream o(temporary, std::ios::binary | std::ios::trunc);
    if (!o)
      return false;
    o.write(out.data(), std::streamsize(out.size()));
    if (!o.good())
      return false;
  }
  std::error_code ec;
  std::filesystem::remove(path, ec);
  std::filesystem::rename(temporary, path, ec);
  return !ec;
}

using Setting = GameMenuDialog::Setting;
using Choice = GameMenuDialog::Choice;

Choice C(std::string label, std::string raw, std::string toml) { return {std::move(label), std::move(raw), std::move(toml)}; }
Choice Q(std::string label, std::string raw) {
  std::string toml = "\"" + raw + "\"";
  return {std::move(label), std::move(raw), std::move(toml)};
}
std::vector<Choice> OnOff() { return {C("On", "true", "true"), C("Off", "false", "false")}; }

struct ModeText {
  const char *handheld, *docked;
};
inline const ModeText kModeText[blur::kMenuLanguages] = {
    {"handheld", "TV"},          {"portable", "TV"},        {"Handheld", "TV"},        {"portatile", "TV"},
    {"portátil", "TV"},          {"przenośny", "TV"},       {"портативный", "ТВ"},     {"portátil", "TV"},
    {"携帯モード", "TVモード"}, {"휴대 모드", "TV 모드"}, {"掌机模式", "电视模式"}, {"掌機模式", "TV模式"},
};

struct ThrottleText {
  const char *label, *help;
};
inline const ThrottleText kThrottleText[blur::kMenuLanguages] = {
    {"Right stick throttle",
     "Push the right stick right to accelerate: all the way is full throttle, halfway is half. The right stick no "
     "longer moves the camera; ZR still accelerates fully."},
    {"Accélérateur au stick droit",
     "Poussez le stick droit vers la droite pour accélérer : à fond, plein gaz ; à mi-course, la moitié. Le stick droit "
     "ne déplace plus la caméra ; ZR accélère toujours à fond."},
    {"Gas mit dem rechten Stick",
     "Rechten Stick nach rechts drücken, um Gas zu geben: ganz ausgelenkt ist Vollgas, halb ist halbes Gas. Der rechte "
     "Stick bewegt die Kamera nicht mehr; ZR gibt weiterhin Vollgas."},
    {"Acceleratore sulla levetta destra",
     "Spingi la levetta destra verso destra per accelerare: fino in fondo è il massimo, a metà è metà. La levetta destra "
     "non muove più la telecamera; ZR accelera ancora al massimo."},
    {"Acelerador en el stick derecho",
     "Empuja el stick derecho hacia la derecha para acelerar: a fondo es aceleración máxima; a medias, la mitad. El "
     "stick derecho ya no mueve la cámara; ZR sigue acelerando al máximo."},
    {"Gaz na prawej gałce",
     "Przechyl prawą gałkę w prawo, aby przyspieszać: do końca to pełny gaz, do połowy – połowa. Prawa gałka nie porusza "
     "już kamerą; ZR nadal daje pełny gaz."},
    {"Газ правым стиком",
     "Отклоните правый стик вправо для газа: до упора — полный газ, наполовину — половина. Правый стик больше не "
     "управляет камерой; ZR по-прежнему даёт полный газ."},
    {"Acelerador no analógico direito",
     "Empurre o analógico direito para a direita para acelerar: até ao fim é aceleração máxima, a meio é metade. O "
     "analógico direito deixa de mover a câmara; ZR continua a acelerar ao máximo."},
    {"右スティックでアクセル",
     "右スティックを右に倒すとアクセル：最後まで倒すと全開、半分で半分。右スティックでカメラは動かなくなります。ZRは引き続き全開です。"},
    {"오른쪽 스틱 가속",
     "오른쪽 스틱을 오른쪽으로 밀면 가속: 끝까지 밀면 최대, 절반이면 절반. 오른쪽 스틱으로 카메라를 움직일 수 없게 됩니다. ZR은 계속 "
     "최대 가속입니다."},
    {"右摇杆油门", "向右推右摇杆加速：推到底为全油门，推一半为一半油门。右摇杆不再控制镜头；ZR 仍为全油门。"},
    {"右搖桿油門", "向右推右搖桿加速：推到底為全油門，推一半為一半油門。右搖桿不再控制鏡頭；ZR 仍為全油門。"},
};

void SplitRow(std::vector<Setting>& s, const std::string& key, bool per_mode, const ModeText& mode) {
  if (!per_mode || !rex::cvar::GetFlagInfo(key + "_handheld") || !rex::cvar::GetFlagInfo(key + "_docked"))
    return;
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i].key != key)
      continue;
    Setting h = s[i], d = s[i];
    h.key = key + "_handheld";
    d.key = key + "_docked";
    h.label = s[i].label + " (" + mode.handheld + ")";
    d.label = s[i].label + " (" + mode.docked + ")";
    s[i] = std::move(h);
    s.insert(s.begin() + long(i) + 1, std::move(d));
    return;
  }
}

std::vector<Setting> MakeSettings(const std::string& file) {
  std::vector<Setting> s;
  auto add = [&](int label, std::string key, bool restart, std::vector<Choice> choices, int def, std::string help,
                 bool always_in_file = true) {
    if (!rex::cvar::GetFlagInfo(key))
      return;
    Setting x;
    x.label = Tr(label);
    x.key = std::move(key);
    x.restart = restart;
    x.choices = std::move(choices);
    x.default_choice = def;
    x.help = std::move(help);
    x.always_in_file = always_in_file;
    s.push_back(std::move(x));
  };
  auto mirror = [&](const char* key, const char* other) {
    if (!s.empty() && s.back().key == key && rex::cvar::GetFlagInfo(other))
      s.back().mirrors.push_back(other);
  };
  auto on_off = [] { return std::vector<Choice>{C(Tr(C_ON), "true", "true"), C(Tr(C_OFF), "false", "false")}; };
  std::vector<Choice> languages = {Q(Tr(C_SYSTEM), "System")};
  for (int i = 0; i < kMenuLanguages; ++i)
    languages.push_back(Q(kMenuLanguageNames[i], kMenuLanguageKeys[i]));
  add(T_LANGUAGE, "language", true, languages, 0, Tr(H_LANGUAGE));
  add(T_REGION, "game_region", true, {Q("USA", "USA"), Q("Japan", "Japan")}, 0, Tr(H_REGION));
  {
    std::vector<Choice> caps{Q("Game", "Game")};
    for (int fps = 30; fps <= 60; fps += 5)
      caps.push_back(Q(std::to_string(fps) + " fps", std::to_string(fps)));
    caps.push_back(Q(Tr(C_OFF), "Off"));
    add(T_FRAMERATE, "frame_cap", false, std::move(caps), 1, Tr(H_FRAMERATE));
  }
  add(T_GLOBAL_RES, "banjo_renut_render_height_handheld", false,
      {C("960x540", "540", "540"), C("1024x576", "576", "576"), C("1088x612", "612", "612"),
       C("1152x648", "648", "648"), C("1216x684", "684", "684"), C("1280x720", "720", "720")},
      5, Tr(H_GLOBAL_RES));
  mirror("banjo_renut_render_height_handheld", "banjo_renut_render_height_docked");
  const auto lines = [](const char *key) { return std::atoi(rex::cvar::GetFlagByName(key).c_str()); };
  (void)lines;
  add(T_GLOBAL_DYN, "banjo_renut_dynamic_resolution_handheld", false, on_off(), 1, Tr(H_GLOBAL_DYN));
  mirror("banjo_renut_dynamic_resolution_handheld", "banjo_renut_dynamic_resolution_docked");
  {
    std::vector<Choice> steps;
    for (int b = -5; b <= 3; ++b)
      steps.push_back(C(b > 0 ? "+" + std::to_string(b) : std::to_string(b), std::to_string(b), std::to_string(b)));
    add(T_BRIGHTNESS, "ssasr_brightness", false, std::move(steps), 5, Tr(H_BRIGHTNESS));
  }
  add(T_RUMBLE, "input_rumble", false, on_off(), 0, Tr(H_RUMBLE), false);
  {
    std::vector<Choice> pct;
    for (int v = 5; v <= 100; v += 5)
      pct.push_back(C(std::to_string(v) + " %", std::to_string(v), std::to_string(v)));
    add(T_RUMBLE_INTENSITY, "input_rumble_intensity", false, std::move(pct), 4, Tr(H_RUMBLE_INTENSITY));
  }
  if (rex::cvar::GetFlagInfo("renut_aa_handheld") && rex::cvar::GetFlagInfo("renut_aa_docked")) {
    const auto aa = [] { return std::vector<Choice>{Q(Tr(C_OFF), "Off"), Q("SMAA", "SMAA"), Q("FXAA", "FXAA")}; };
    add(T_GLOBAL_AA, "renut_aa_handheld", false, aa(), 1, Tr(H_GLOBAL_AA));
    mirror("renut_aa_handheld", "renut_aa_docked");
    add(T_UPSCALE, "banjo_renut_upscale_filter", false,
        {C("Nearest", "3", "3"), C("Bilinear", "0", "0"), C("FSR Full", "2", "2"), C("FSR Lite", "5", "5")}, 1,
        Tr(H_UPSCALE));
  } else {
    add(T_SMAA, "banjo_renut_smaa", false, on_off(), 0, Tr(H_SMAA));
  }
#if defined(KATAMARI_BUILTIN_CONFIG)
  constexpr int kMsaaDefault = 2;
#else
  constexpr int kMsaaDefault = 0;
#endif
  add(T_MSAA, "msaa_level", false, {C(Tr(C_OFF), "1", "1"), C("2x", "2", "2"), C("4x", "4", "4")}, kMsaaDefault,
      Tr(H_MSAA));
  {
    const ModeText& mode = kModeText[g_lang >= 0 && g_lang < kMenuLanguages ? g_lang : 0];
    SplitRow(s, "banjo_renut_smaa", banjo::renut_gpu::SmaaPerMode(), mode);
    if (banjo::renut_gpu::MsaaPerMode() && rex::cvar::GetFlagInfo("msaa_level_handheld") &&
        rex::cvar::GetFlagInfo("msaa_level_docked"))
      for (Setting& x : s)
        if (x.key == "msaa_level") {
          x.key = "msaa_level_handheld";
          x.mirrors = {"msaa_level_docked"};
        }
  }
  add(T_XBOXLAYOUT, "input_xbox_layout", false, on_off(), 0, Tr(H_XBOXLAYOUT));
  add(T_MENUBUTTONS, "input_menu_combo", false,
      {Q("A+B+X+Y+L+R", "A+B+X+Y+L+R"), Q("L+R+(-)", "L+R+MINUS"), Q("L+R+(+)", "L+R+PLUS"),
       Q("ZL+ZR+(-)", "ZL+ZR+MINUS"), Q(Tr(C_STICKS), "LSTICK+RSTICK")},
      0, TrS(H_MENUBUTTONS, file.c_str()));
  add(T_MENUSTYLE, "menu_style", false,
      {Q(Tr(C_STYLE_HUD), "FlightHUD"), Q(Tr(C_STYLE_MAP), "BriefingMap"), Q(Tr(C_STYLE_HANGAR), "Hangar"),
       Q(Tr(C_STYLE_COCKPIT), "Cockpit"), Q(Tr(C_STYLE_LOCK), "MissileLock")},
      3, Tr(H_MENUSTYLE));
  for (Setting& x : s)
    if (x.key == "banjo_renut_render_height_handheld" || x.key == "banjo_renut_render_height_docked" ||
        x.key == "banjo_renut_dynamic_resolution_handheld" || x.key == "banjo_renut_dynamic_resolution_docked" ||
        x.key == "msaa_level" || x.key == "msaa_level_handheld" || x.key == "msaa_level_docked")
      x.apply_on_close = true;
  {
    std::vector<Choice> opacity;
    for (int p = 0; p <= 100; p += 10)
      opacity.push_back(C(std::to_string(p) + " %", std::to_string(p), std::to_string(p)));
    add(T_MENUOPACITY, "menu_background_opacity", false, std::move(opacity), 8, Tr(H_MENUOPACITY));
  }
  add(T_FPS_COUNTER, "banjo_show_fps", false, on_off(), 1, Tr(H_FPS_COUNTER));
  if (g_game_rows)
    g_game_rows(s, g_lang, file);
  return s;
}

struct XboxButton {
  const char* label;
  int label_id;
  const char* suffix;
  const char* by_letter;
  const char* by_position;
};
const XboxButton kXboxButtons[] = {
    {"A", -1, "a", "A", "B"},
    {"B", -1, "b", "B", "A"},
    {"X", -1, "x", "X", "Y"},
    {"Y", -1, "y", "Y", "X"},
    {"LB", -1, "lb", "L", "L"},
    {"RB", -1, "rb", "R", "R"},
    {"LT", -1, "lt", "ZL", "ZL"},
    {"RT", -1, "rt", "ZR", "ZR"},
    {nullptr, X_START, "start", "PLUS", "PLUS"},
    {nullptr, X_BACK, "back", "MINUS", "MINUS"},
    {nullptr, X_LS, "ls", "LSTICK", "LSTICK"},
    {nullptr, X_RS, "rs", "RSTICK", "RSTICK"},
    {nullptr, C_DPAD_UP, "up", "UP", "UP"},
    {nullptr, C_DPAD_DOWN, "down", "DOWN", "DOWN"},
    {nullptr, C_DPAD_LEFT, "left", "LEFT", "LEFT"},
    {nullptr, C_DPAD_RIGHT, "right", "RIGHT", "RIGHT"},
};
constexpr const char* kResetKey = "#reset";

const char* XboxButtonName(const XboxButton& b) { return b.label ? b.label : Tr(b.label_id); }

std::vector<Setting> MakeControls(int player) {
  std::vector<Choice> buttons = {Q(Tr(C_DEFAULT), "")};
  for (const char* raw : {"A", "B", "X", "Y", "L", "R", "ZL", "ZR", "PLUS", "MINUS", "LSTICK", "RSTICK", "UP", "DOWN",
                          "LEFT", "RIGHT", "SL", "SR", "NONE"})
    buttons.push_back(Q(ButtonName(raw), raw));
  std::vector<Setting> s;
  for (const XboxButton& b : kXboxButtons) {
    Setting x;
    x.label = std::string("Xbox ") + XboxButtonName(b);
    x.key = "input_p" + std::to_string(player + 1) + "_" + b.suffix;
    x.restart = false;
    x.always_in_file = false;
    x.choices = buttons;
    x.default_choice = 0;
    x.help = TrSD(H_CONTROL, XboxButtonName(b), player + 1);
    s.push_back(std::move(x));
  }
  Setting reset;
  reset.label = Tr(R_RESET);
  reset.key = kResetKey;
  reset.choices = {C(Tr(R_PRESS), "", "")};
  reset.help = TrD(H_RESET, player + 1);
  s.push_back(std::move(reset));
  return s;
}

int FindChoice(const Setting& s, const std::string& raw) {
  for (size_t i = 0; i < s.choices.size(); ++i)
    if (rex::string::compare_case(s.choices[i].raw.c_str(), raw.c_str()) == 0)
      return int(i);
  return -1;
}

std::string CurrentRaw(const Setting& s) {
  if (s.key == "frame_cap") {
    const int fps = BlurFrameCapNow();
    return fps <= 0 ? "Off" : std::to_string(fps);
  }
  return rex::cvar::GetFlagByName(s.key);
}

const ImGuiKey kGamepadKeys[] = {
    ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceUp,   ImGuiKey_GamepadFaceLeft,
    ImGuiKey_GamepadDpadUp,   ImGuiKey_GamepadDpadDown,  ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    ImGuiKey_GamepadL1,       ImGuiKey_GamepadR1,        ImGuiKey_GamepadL2,       ImGuiKey_GamepadR2,
    ImGuiKey_GamepadStart,    ImGuiKey_GamepadBack,      ImGuiKey_GamepadL3,       ImGuiKey_GamepadR3,
    ImGuiKey_Escape,          ImGuiKey_F8,               ImGuiKey_Enter,
};

bool Pressed(ImGuiKey a, ImGuiKey b = ImGuiKey_None, ImGuiKey c = ImGuiKey_None, bool repeat = true) {
  return ImGui::IsKeyPressed(a, repeat) || (b != ImGuiKey_None && ImGui::IsKeyPressed(b, repeat)) ||
         (c != ImGuiKey_None && ImGui::IsKeyPressed(c, repeat));
}

std::string TabName(int i) {
  if (i == 0) return Tr(T_TAB_GENERAL);
  if (i == 1) return Tr(T_TAB_GRAPHICS);
  if (i == 2) return Tr(T_TAB_MENU);
  if (i == 3) return Tr(T_TAB_ACHIEVEMENTS);
  return TrD(T_TAB_CONTROLS, i - 3);
}

constexpr int kMenuPages = 3;
int PageOf(const std::string& key) {
  static const char* const kGraphics[] = {"banjo_renut_render_height_handheld", "banjo_renut_dynamic_resolution_handheld",
                                          "ssasr_brightness", "renut_aa_handheld", "banjo_renut_upscale_filter",
                                          "banjo_renut_smaa", "banjo_renut_smaa_handheld", "banjo_renut_smaa_docked",
                                          "msaa_level", "msaa_level_handheld", "msaa_level_docked"};
  static const char* const kMenu[] = {"menu_style", "menu_background_opacity", "input_menu_combo", "banjo_show_fps"};
  for (const char* k : kGraphics)
    if (key == k) return 1;
  for (const char* k : kMenu)
    if (key == k) return 2;
  return 0;
}
void SplitPages(std::vector<Setting> all, std::vector<Setting>* pages) {
  for (int p = 0; p < kMenuPages; ++p)
    pages[p].clear();
  for (Setting& x : all)
    pages[PageOf(x.key)].push_back(std::move(x));
}

}

const char* GameMenuText(int id) { return Tr(id); }
std::vector<GameMenuDialog::Setting> GameMenuSettingsRows(int language_row, const std::string& file) {
  const int saved = g_lang;
  g_lang = language_row >= 0 && language_row < kMenuLanguages ? language_row : 0;
  std::vector<GameMenuDialog::Setting> rows = MakeSettings(file);
  g_lang = saved;
  return rows;
}
std::string GameMenuCurrentRaw(const GameMenuDialog::Setting& s) { return CurrentRaw(s); }

void AddGameMenuFonts(ImFontAtlas* atlas) {
  if (!atlas)
    return;
  static ImVector<ImWchar> s_ranges;
  {
    static const ImWchar kBase[] = {0x0020, 0x017F, 0x0400, 0x045F, 0x2010, 0x2027, 0x2190, 0x2193, 0x25B2, 0x25C0,
                                    0x3000, 0x303F, 0xFF01, 0xFF5E, 0};
    ImFontGlyphRangesBuilder builder;
    builder.AddRanges(kBase);
    const int lang = RowOfXLanguage(rex::system::EffectiveLanguage());
    for (int i = 0; i < kMenuTextCount; ++i)
      if (kMenuTextTable[lang][i])
        builder.AddText(kMenuTextTable[lang][i]);
    for (const char* n : kMenuLanguageNames)
      builder.AddText(n);
    if (lang == 8)
      builder.AddRanges(atlas->GetGlyphRangesJapanese());
    if (lang == 10 || lang == 11)
      builder.AddRanges(atlas->GetGlyphRangesChineseSimplifiedCommon());
    s_ranges.clear();
    builder.BuildRanges(&s_ranges);
    g_cjk_sizes_once = lang >= 8;
  }
  const ImWchar* kRanges = s_ranges.Data;
  const std::string& name = REXCVAR_GET(menu_font);
  auto is = [&](const char* n) { return rex::string::compare_case(name.c_str(), n) == 0; };
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  config.OversampleH = 2;
  config.OversampleV = 1;
  const void* data = nullptr;
  int size = 0;
  float sizes[4] = {22.0f, 33.0f, 18.0f, 27.0f};
  struct StyleFont {
    Decor decor;
    const unsigned char* data;
    int size;
  };
  static const StyleFont kStyleFonts[] = {
      {Decor::kHud, kMenuFontRajdhani, int(sizeof(kMenuFontRajdhani))},
      {Decor::kMap, kMenuFontSairaCondensed, int(sizeof(kMenuFontSairaCondensed))},
      {Decor::kHangar, kMenuFontOxanium, int(sizeof(kMenuFontOxanium))},
      {Decor::kCockpit, kMenuFontB612, int(sizeof(kMenuFontB612))},
      {Decor::kLock, kMenuFontExo2, int(sizeof(kMenuFontExo2))},
  };
  const MenuStyle& style = CurrentStyle();
  for (const StyleFont& sf : kStyleFonts)
    if (sf.decor == style.decor) {
      data = sf.data, size = sf.size;
      for (float& px : sizes)
        px = std::round(px * style.font_scale);
    }
  if (data) {
  } else if (is("Pixel")) {
    data = kMenuFontProggyTiny;
    size = int(sizeof(kMenuFontProggyTiny));
    config.OversampleH = 1;
    config.PixelSnapH = true;
    sizes[0] = 20.0f, sizes[1] = 30.0f, sizes[2] = 20.0f, sizes[3] = 30.0f;
  } else if (is("Roboto")) {
    data = kMenuFontRoboto, size = int(sizeof(kMenuFontRoboto));
  } else if (is("Karla")) {
    data = kMenuFontKarla, size = int(sizeof(kMenuFontKarla));
  } else if (is("Cousine")) {
    data = kMenuFontCousine, size = int(sizeof(kMenuFontCousine));
    sizes[0] = 20.0f, sizes[1] = 30.0f, sizes[2] = 17.0f, sizes[3] = 25.0f;
  }
#if REX_PLATFORM_SWITCH
  const bool shared_fonts = REXCVAR_GET(menu_shared_fonts);
  if (shared_fonts)
    plInitialize(0 );
  if (!data && shared_fonts) {
    BlurPlFontData font{};
    if (plGetSharedFontByType(&font, 0 ) == 0 && font.address && font.size) {
      data = font.address;
      size = int(font.size);
    }
  }
#endif
  if (!data) {
    data = kMenuFontRoboto;
    size = int(sizeof(kMenuFontRoboto));
  }
  void* bytes = const_cast<void*>(data);
  g_size_main[0] = sizes[0], g_size_main[1] = sizes[1], g_size_text[0] = sizes[2], g_size_text[1] = sizes[3];
  auto add = [&](float px) {
    ImFont* f = atlas->AddFontFromMemoryTTF(bytes, size, px, &config, kRanges);
#if REX_PLATFORM_SWITCH
    for (int type : {0 , 4 , 1 , 3 }) {
      if (!REXCVAR_GET(menu_shared_fonts))
        break;
      BlurPlFontData shared{};
      if (plGetSharedFontByType(&shared, type) != 0 || !shared.address || !shared.size || shared.address == data)
        continue;
      ImFontConfig merge = config;
      merge.MergeMode = true;
      merge.FontDataOwnedByAtlas = false;
      merge.PixelSnapH = false;
      merge.OversampleH = 2;
      atlas->AddFontFromMemoryTTF(shared.address, int(shared.size), px, &merge, kRanges);
    }
#endif
    return f;
  };
  g_font_small = add(sizes[0]);
  g_font_small_text = add(sizes[2]);
  g_font_large = g_cjk_sizes_once ? g_font_small : add(sizes[1]);
  g_font_large_text = g_cjk_sizes_once ? g_font_small_text : add(sizes[3]);
}

GameMenuDialog::GameMenuDialog(rex::ui::ImGuiDrawer* drawer, std::filesystem::path config_path,
                               std::function<rex::Runtime*()> runtime,
                               std::function<rex::ui::ImmediateDrawer*()> immediate_drawer)
    : rex::ui::ImGuiDialog(drawer),
      config_path_(std::move(config_path)),
      runtime_(std::move(runtime)),
      immediate_drawer_(std::move(immediate_drawer)) {
  rex::ui::RegisterBind("bind_game_menu", "F8", "Open or close the game menu (A+B+X+Y+L+R on the Switch)",
                        [this] { Toggle(); });
  static const char* const kGlobalPairs[][2] = {
      {"banjo_renut_render_height_handheld", "banjo_renut_render_height_docked"},
      {"banjo_renut_dynamic_resolution_handheld", "banjo_renut_dynamic_resolution_docked"},
      {"renut_aa_handheld", "renut_aa_docked"},
      {"msaa_level_handheld", "msaa_level_docked"},
  };
  for (const auto& pair : kGlobalPairs)
    if (rex::cvar::GetFlagInfo(pair[0]) && rex::cvar::GetFlagInfo(pair[1])) {
      const std::string v = rex::cvar::GetFlagByName(pair[0]);
      if (v != rex::cvar::GetFlagByName(pair[1])) {
        REXLOG_INFO("game menu: {} = {} (was {}), as {}", pair[1], v, rex::cvar::GetFlagByName(pair[1]), pair[0]);
        rex::cvar::SetFlagByName(pair[1], v);
      }
    }
}

GameMenuDialog::~GameMenuDialog() {
  rex::ui::UnregisterBind("bind_game_menu");
  if (state_ != State::kClosed)
    rex::ui::SetGameInputBlocked(false);
}

void GameMenuDialog::Toggle() {
  if (state_ == State::kClosed)
    Open();
  else if (state_ == State::kOpening || state_ == State::kOpen)
    BeginClose();
}

std::atomic<bool> g_renut_game_menu_open{false};

void GameMenuDialog::Open() {
  const int lang = UiLanguage();
  if (!loaded_ || lang != g_lang) {
    g_lang = lang;
    if (loaded_)
      Relabel();
  }
  LoadValues();
  rex::ui::SetGameInputBlocked(true);
  state_ = State::kOpening;
  g_renut_game_menu_open.store(true, std::memory_order_relaxed);
  scroll_to_row_ = true;
  draws_since_open_ = 0;
  REXLOG_INFO("game menu: open");
}

namespace {
std::atomic<int64_t> g_rumble_preview_end_ms{0};
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
}
MenuLook GameMenuLook(const ImGuiIO& io) {
  const MenuStyle& st = CurrentStyle();
  MenuLook l;
  l.font = InAtlas(io, io.DisplaySize.y > 900.0f ? g_font_large_text : g_font_small_text);
  l.size = l.font ? g_size_text[io.DisplaySize.y > 900.0f ? 1 : 0] : 0.0f;
  l.bg = st.bg;
  l.accent = st.accent;
  l.accent_dim = st.dim;
  l.text = st.text;
  l.text_dim = st.text_dim;
  l.rounding = std::min(st.rounding, 6.0f);
  l.border = st.border;
  return l;
}

void RumblePreview(bool on, bool stop = false) {
#if REX_PLATFORM_SWITCH
  if (on) {
    rex::input::nx::PreviewRumble(true);
    g_rumble_preview_end_ms.store(NowMs() + 150, std::memory_order_relaxed);
    return;
  }
  const int64_t end = g_rumble_preview_end_ms.load(std::memory_order_relaxed);
  if (end != 0 && (stop || NowMs() >= end)) {
    g_rumble_preview_end_ms.store(0, std::memory_order_relaxed);
    rex::input::nx::PreviewRumble(false);
  }
#else
  (void)on;
  (void)stop;
#endif
}

void GameMenuDialog::BeginClose() {
  RumblePreview(false, true);
  for (auto& page : settings_)
    for (Setting& s : page)
    if (s.apply_on_close && s.dirty)
      Apply(s);
  Save();
  state_ = State::kClosing;
  g_renut_game_menu_open.store(false, std::memory_order_relaxed);
  REXLOG_INFO("game menu: closed");
}

int GameMenuDialog::UiLanguage() const {
  uint32_t lang = rex::system::EffectiveLanguage();
  rex::Runtime* runtime = runtime_ ? runtime_() : nullptr;
  if (runtime && runtime->kernel_state()) {
    const auto db = runtime->kernel_state()->title_xdbf();
    if (db.is_valid())
      lang = uint32_t(db.GetExistingLanguage(static_cast<rex::system::XLanguage>(lang)));
  }
  return RowOfXLanguage(lang);
}

void GameMenuDialog::Relabel() {
  auto copy = [](std::vector<Setting>& to, const std::vector<Setting>& from) {
    for (size_t i = 0; i < to.size() && i < from.size(); ++i) {
      to[i].label = from[i].label;
      to[i].help = from[i].help;
      for (size_t j = 0; j < to[i].choices.size() && j < from[i].choices.size(); ++j)
        to[i].choices[j].label = from[i].choices[j].label;
    }
  };
  static_assert(kPages == kMenuPages);
  std::vector<Setting> fresh[kMenuPages];
  SplitPages(MakeSettings(config_path_.filename().string()), fresh);
  for (int p = 0; p < kPages; ++p)
    copy(settings_[p], fresh[p]);
  for (int p = 0; p < 4; ++p)
    copy(controls_[p], MakeControls(p));
}

void GameMenuDialog::LoadValues() {
  if (!loaded_) {
    SplitPages(MakeSettings(config_path_.filename().string()), settings_);
    for (int p = 0; p < 4; ++p)
      controls_[p] = MakeControls(p);
  }
  auto load = [&](Setting& s) {
    if (s.key == kResetKey)
      return;
    if (loaded_ && (s.restart || s.dirty))
      return;
    const std::string raw = CurrentRaw(s);
    s.value = FindChoice(s, raw);
    if (s.value < 0)
      s.custom = raw;
    if (!loaded_)
      s.running = s.value;
  };
  for (auto& page : settings_)
    for (Setting& s : page)
    load(s);
  for (auto& player : controls_)
    for (Setting& s : player)
      load(s);
  loaded_ = true;
}

void GameMenuDialog::Change(Setting& s, int step) {
  if (s.key == kResetKey) {
    for (auto& player : controls_)
      if (&player.back() == &s)
        for (Setting& b : player)
          if (b.key != kResetKey && b.value != b.default_choice) {
            b.value = b.default_choice;
            b.dirty = true;
            Apply(b);
          }
    return;
  }
  const int n = int(s.choices.size());
  if (n == 0)
    return;
  s.value = s.value < 0 ? (step > 0 ? 0 : n - 1) : (s.value + step % n + n) % n;
  s.dirty = true;
  if (!s.apply_on_close)
    Apply(s);
  if (s.key == "input_rumble_intensity")
    RumblePreview(true);
}

void GameMenuDialog::Apply(Setting& s) {
  if (s.restart || s.value < 0)
    return;
  const Choice& c = s.choices[size_t(s.value)];
  if (s.key == "frame_cap") {
    BlurSetFrameCapLive(c.raw == "Off" ? 0 : c.raw == "Game" ? -2 : std::atoi(c.raw.c_str()));
    return;
  }
  if (s.key == "menu_font" || s.key == "menu_style") {
    rex::cvar::SetFlagByName(s.key, c.raw);
    imgui_drawer()->RequestFontRebuild();
    return;
  }
  if (s.key == "input_menu_combo") {
    rex::cvar::SetFlagByName(s.key, c.raw);
#if REX_PLATFORM_SWITCH
    rex::input::nx::SetGameMenuCombo(c.raw);
#endif
    return;
  }
  for (const std::string& m : s.mirrors)
    rex::cvar::SetFlagByName(m, c.raw);
  if (!rex::cvar::SetFlagByName(s.key, c.raw))
    REXLOG_WARN("game menu: {} = {} not taken", s.key, c.raw);
#if REX_PLATFORM_SWITCH
  if (s.key.rfind("input_p", 0) == 0)
    rex::input::nx::RebuildButtonMaps();
#endif
}

void GameMenuDialog::Save() {
  std::vector<FileEdit> edits;
  auto collect = [&](Setting& s) {
    if (!s.dirty || s.key == kResetKey || s.value < 0)
      return;
    s.dirty = false;
    FileEdit e;
    e.key = s.key;
    if (!s.always_in_file && s.value == s.default_choice)
      e.remove = true;
    else
      e.toml = s.choices[size_t(s.value)].toml;
    for (const std::string& m : s.mirrors) {
      FileEdit me = e;
      me.key = m;
      edits.push_back(std::move(me));
    }
    edits.push_back(std::move(e));
  };
  for (auto& page : settings_)
    for (Setting& s : page)
    collect(s);
  for (auto& player : controls_)
    for (Setting& s : player)
      collect(s);
  if (edits.empty())
    return;
  const bool ok = UpdateConfigFile(config_path_, edits);
  REXLOG_INFO("game menu: {} setting(s) written to {}{}", edits.size(), config_path_.string(), ok ? "" : ": FAILED");
#if REX_PLATFORM_SWITCH
  for (const FileEdit& e : edits)
    if (e.key == "four_core_mode")
      REXLOG_INFO("game menu: four-core mode {}: {}", e.toml, RexSwitchApplyFourCoreMode(e.toml == "true" ? 1 : 0));
#endif
}

rex::system::AchievementManager* GameMenuDialog::Achievements() const {
  rex::Runtime* runtime = runtime_ ? runtime_() : nullptr;
  return runtime && runtime->kernel_state() ? &runtime->kernel_state()->achievements() : nullptr;
}

bool GameMenuDialog::AnyButtonDown() const {
  for (ImGuiKey k : kGamepadKeys)
    if (ImGui::IsKeyDown(k))
      return true;
  return false;
}

int GameMenuDialog::RowCount() const {
  if (tab_ < kPages)
    return int(settings_[tab_].size());
  if (tab_ == kAchievements) {
    rex::system::AchievementManager* manager = Achievements();
    return manager ? int(manager->ListAchievements().size()) : 0;
  }
  return int(controls_[tab_ - kP1].size());
}

REXCVAR_DEFINE_INT32(menu_diag_open_at_s, 0, "Gracemeria/Diagnostics",
                     "Diagnostic: opens the game menu by itself this many seconds after start (0: never)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::atomic<bool> g_diag_open_done{false};
}
bool GameMenuDialog::DiagOpenPending() {
  static const bool on = REXCVAR_GET(menu_diag_open_at_s) > 0;
  return on && !g_diag_open_done.load(std::memory_order_relaxed);
}

void GameMenuDialog::OnDraw(ImGuiIO& io) {
  RumblePreview(false);
  if (static const int open_at = REXCVAR_GET(menu_diag_open_at_s); open_at > 0) [[unlikely]] {
    static const auto start = std::chrono::steady_clock::now();
    if (!g_diag_open_done.load(std::memory_order_relaxed) &&
        std::chrono::steady_clock::now() - start >= std::chrono::seconds(open_at)) {
      g_diag_open_done.store(true, std::memory_order_relaxed);
      REXLOG_INFO("game menu: opened by menu_diag_open_at_s ({} s)", open_at);
      if (state_ == State::kClosed)
        Open();
    }
  }
  if (state_ == State::kClosed)
    return;
  rex::ui::NoteGameInputBlockDrawn();
  if (++draws_since_open_ == 1 || draws_since_open_ == 120) {
#if BANJO_RENUT_RENDERER
    const std::string overlay = renut::gpu::OverlayDiag();
#else
    const std::string overlay = "not Renut's renderer";
#endif
    REXLOG_INFO("game menu: frame {} drawn ({:.0f}x{:.0f}); the overlay so far: {}", draws_since_open_, io.DisplaySize.x,
                io.DisplaySize.y, overlay);
  }
  if (state_ == State::kClosing) {
    if (!AnyButtonDown()) {
      rex::ui::SetGameInputBlocked(false);
      state_ = State::kClosed;
    }
    return;
  }
  if (state_ == State::kOpening && !AnyButtonDown())
    state_ = State::kOpen;

  ImFont* font = MenuFont(io);
  if (font)
    ImGui::PushFont(font, MenuFontSize(io));
  const float scale = font ? 1.0f : std::max(1.0f, io.DisplaySize.y / 720.0f) * 1.55f;

  const int before_tab = tab_;
  if (state_ == State::kOpen) {
    if (Pressed(ImGuiKey_GamepadStart, ImGuiKey_Escape, ImGuiKey_None, false)) {
      if (font)
        ImGui::PopFont();
      BeginClose();
      return;
    }
    if (Pressed(ImGuiKey_GamepadL1, ImGuiKey_PageUp, ImGuiKey_None, false))
      tab_ = (tab_ + kTabCount - 1) % kTabCount;
    if (Pressed(ImGuiKey_GamepadR1, ImGuiKey_PageDown, ImGuiKey_None, false))
      tab_ = (tab_ + 1) % kTabCount;
    const int rows = RowCount();
    int& row = row_[tab_];
    if (rows > 0) {
      if (Pressed(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow)) {
        row = (row + rows - 1) % rows;
        scroll_to_row_ = true;
      }
      if (Pressed(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow)) {
        row = (row + 1) % rows;
        scroll_to_row_ = true;
      }
      row = std::clamp(row, 0, rows - 1);
      if (tab_ != kAchievements) {
        Setting& s = tab_ < kPages ? settings_[tab_][size_t(row)] : controls_[tab_ - kP1][size_t(row)];
        const ImGuiKey confirm = io.ConfigNavSwapGamepadButtons ? ImGuiKey_GamepadFaceRight : ImGuiKey_GamepadFaceDown;
        if (Pressed(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow))
          Change(s, -1);
        if (Pressed(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow) ||
            Pressed(confirm, ImGuiKey_Enter, ImGuiKey_None, false))
          Change(s, +1);
      }
    }
  }
  if (tab_ != before_tab)
    scroll_to_row_ = true;

  SetTheme(REXCVAR_GET(menu_color), ImGui::GetTime());
  const float font_px = font ? MenuFontSize(io) : ImGui::GetFontSize() * scale;
  row_height_ = font_px * 1.75f;
  PickTextFont(io);
  const MenuStyle& style = CurrentStyle();
  const ImVec2 pad = style.pad;
  const float win_w = std::floor(io.DisplaySize.x * 0.88f);
  const float tabs_h = font_px * 2.4f + 6.0f;
  const float footer = FooterHeight(win_w - 2.0f * pad.x);
  const float room = io.DisplaySize.y * 0.92f - 2.0f * pad.y - tabs_h - footer;
  const float list = std::max(row_height_, std::floor(room / row_height_) * row_height_);
  const float win_h = 2.0f * pad.y + tabs_h + list + footer + 2.0f;
  ImGui::SetNextWindowPos(ImVec2(std::floor((io.DisplaySize.x - win_w) * 0.5f), std::floor((io.DisplaySize.y - win_h) * 0.5f)),
                          ImGuiCond_Always);
  ImGui::SetNextWindowSize(ImVec2(win_w, win_h), ImGuiCond_Always);
  ImGui::SetNextWindowFocus();
  ImGui::PushStyleColor(ImGuiCol_WindowBg, BackgroundBlack());
  ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
  ImGui::PushStyleColor(ImGuiCol_Border, style.decor == Decor::kNone ? kAccent : kAccentDim);
  ImGui::PushStyleColor(ImGuiCol_Text, kText);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, kPanel);
  ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, kAccentDim);
  ImGui::PushStyleColor(ImGuiCol_PlotHistogram, kAccent);
  ImGui::PushStyleColor(ImGuiCol_FrameBg, kAccentDark);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, style.rounding);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, style.border);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, pad);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
  const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                 ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                                 ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
                                 ImGuiWindowFlags_NoScrollWithMouse;
  if (ImGui::Begin("##blur_game_menu", nullptr, flags)) {
    if (!font)
      ImGui::SetWindowFontScale(scale);
    {
      const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
      DrawStyleDecor(ImGui::GetWindowDrawList(), wp, ImVec2(wp.x + ws.x, wp.y + ws.y), font_px,
                     float(std::clamp(int(REXCVAR_GET(menu_background_opacity)), 0, 100)) / 100.0f + 0.2f);
    }
    const float width = ImGui::GetContentRegionAvail().x;
    DrawTabs(width);
    const float footer_here = tab_ == kAchievements ? FooterKeysHeight() : footer;
    ImGui::BeginChild("##list", ImVec2(0.0f, list + footer - footer_here), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
    if (!font)
      ImGui::SetWindowFontScale(scale);
    if (tab_ < kPages)
      DrawSettingsRows(settings_[tab_], false, 0);
    else if (tab_ == kAchievements)
      DrawAchievements();
    else
      DrawSettingsRows(controls_[tab_ - kP1], true, tab_ - kP1);
    ImGui::EndChild();
    DrawFooter(footer_here);
  }
  ImGui::End();
  ImGui::PopStyleVar(4);
  ImGui::PopStyleColor(8);
  if (font)
    ImGui::PopFont();
}

void GameMenuDialog::DrawTabs(float width) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float font = ImGui::GetFontSize();
  const float height = font * 1.9f;
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const float hint_w = font * 1.6f;
  auto hint = [&](float x, const char* t) {
    const ImVec2 a(x, origin.y + height * 0.14f), b(x + hint_w, origin.y + height * 0.86f);
    dl->AddRect(a, b, U32(kAccentDim), 5.0f, 0, 2.0f);
    const ImVec2 ts = ImGui::CalcTextSize(t);
    dl->AddText(ImVec2(a.x + (hint_w - ts.x) * 0.5f, origin.y + (height - ts.y) * 0.5f), U32(kTextDim), t);
  };
  hint(origin.x, "L");
  hint(origin.x + width - hint_w, "R");
  const float room = width - 2.0f * (hint_w + font * 0.6f);
  ImFont* tab_font = ImGui::GetFont();
  float tab_size = font;
  float sep = font * 1.1f, pad = font * 0.45f;
  auto total_of = [&](ImFont* f, float size, float s) {
    float total = 0.0f;
    for (int i = 0; i < kTabCount; ++i)
      total += f->CalcTextSizeA(size, FLT_MAX, 0.0f, TabName(i).c_str()).x + (i ? s : 0.0f);
    return total;
  };
  if (total_of(tab_font, tab_size, sep) > room) {
    tab_font = g_text_font;
    tab_size = g_text_size;
    sep = tab_size * 1.1f;
    pad = tab_size * 0.45f;
  }
  const float total = total_of(tab_font, tab_size, sep);
  float x = origin.x + hint_w + font * 0.6f + std::max(0.0f, (room - total) * 0.5f);
  for (int i = 0; i < kTabCount; ++i) {
    if (i) {
      const ImVec2 bar(x + sep * 0.5f, origin.y + height * 0.22f);
      dl->AddLine(bar, ImVec2(bar.x, origin.y + height * 0.78f), U32(kAccentDim), 2.0f);
      x += sep;
    }
    const std::string name = TabName(i);
    const ImVec2 ts = tab_font->CalcTextSizeA(tab_size, FLT_MAX, 0.0f, name.c_str());
    const ImVec2 a(x - pad, origin.y + height * 0.1f), b(x + ts.x + pad, origin.y + height * 0.9f);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID(i);
    ImGui::InvisibleButton("##tab", ImVec2(b.x - a.x, b.y - a.y));
    if (ImGui::IsItemClicked() && state_ == State::kOpen && tab_ != i) {
      tab_ = i;
      scroll_to_row_ = true;
    }
    ImGui::PopID();
    if (i == tab_)
      dl->AddRectFilled(a, b, U32(kAccent), std::min(6.0f, CurrentStyle().rounding));
    dl->AddText(tab_font, tab_size, ImVec2(x, origin.y + (height - ts.y) * 0.5f),
                i == tab_ ? U32(kBlack, 1.0f / kBlack.w) : U32(kText), name.c_str());
    x += ts.x;
  }
  if (g_rainbow) {
    constexpr int kParts = 12;
    const float x0 = origin.x - 4.0f, w = width + 8.0f;
    for (int i = 0; i < kParts; ++i) {
      const ImU32 c0 = U32(Hue(g_rainbow_hue + float(i) / kParts)), c1 = U32(Hue(g_rainbow_hue + float(i + 1) / kParts));
      dl->AddRectFilledMultiColor(ImVec2(x0 + w * i / kParts, origin.y + height + 2.0f),
                                  ImVec2(x0 + w * (i + 1) / kParts, origin.y + height + 6.0f), c0, c1, c1, c0);
    }
  } else {
    dl->AddRectFilled(ImVec2(origin.x - 4.0f, origin.y + height + 2.0f),
                      ImVec2(origin.x + width + 4.0f, origin.y + height + 6.0f), U32(kAccent));
  }
  ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + height + 6.0f + font * 0.5f));
  ImGui::Dummy(ImVec2(width, 0.0f));
}

void GameMenuDialog::DrawSettingsRows(std::vector<Setting>& rows, bool controls, int player) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float width = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float pad = font * 0.7f;
  const float value_x = width * 0.52f;
  const float value_w = width - value_x - pad;
  const float arrow_w = font * 1.6f;
  const bool by_position = rex::cvar::GetFlagByName("input_xbox_layout") == "true";
  int& selected = row_[tab_];
  for (size_t i = 0; i < rows.size(); ++i) {
    Setting& s = rows[i];
    const bool sel = int(i) == selected;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(int(i));
    ImGui::InvisibleButton("##row", ImVec2(width, row_height_));
    if (ImGui::IsItemClicked() && state_ == State::kOpen) {
      const float mx = ImGui::GetIO().MousePos.x - p.x;
      if (s.key != kResetKey && mx >= value_x && mx < value_x + arrow_w)
        Change(s, -1);
      else if (mx >= value_x + value_w - arrow_w || (sel && mx >= value_x) || s.key == kResetKey)
        Change(s, +1);
      selected = int(i);
    }
    if (sel && scroll_to_row_) {
      const int visible = std::max(1, int(ImGui::GetWindowHeight() / row_height_ + 0.01f));
      const int first = std::clamp(int(i) - visible / 2, 0, std::max(0, int(rows.size()) - visible));
      ImGui::SetScrollY(float(first) * row_height_);
      scroll_to_row_ = false;
    }
    ImGui::PopID();
    const ImVec2 a(p.x, p.y + 2.0f), b(p.x + width, p.y + row_height_ - 2.0f);
    if (sel) {
      switch (CurrentStyle().sel) {
        case Sel::kBand:
          dl->AddRectFilled(a, b, U32(kAccentDark), std::min(6.0f, CurrentStyle().rounding));
          dl->AddRectFilled(a, ImVec2(a.x + 5.0f, b.y), U32(kAccent), 2.0f);
          break;
        case Sel::kOutline:
          dl->AddRectFilled(a, b, U32(kAccentDark, 0.55f));
          dl->AddRect(a, b, U32(kAccent), 0.0f, 0, 1.5f);
          dl->AddTriangleFilled(ImVec2(a.x + pad * 0.55f, (a.y + b.y) * 0.5f - font * 0.22f),
                                ImVec2(a.x + pad * 0.55f + font * 0.3f, (a.y + b.y) * 0.5f),
                                ImVec2(a.x + pad * 0.55f, (a.y + b.y) * 0.5f + font * 0.22f), U32(kAccent));
          break;
        case Sel::kLamp:
          dl->AddRectFilled(a, b, U32(kAccentDark), 2.0f);
          dl->AddCircleFilled(ImVec2(a.x + pad * 0.85f, (a.y + b.y) * 0.5f), font * 0.2f, U32(Rgb(0xE24B4A)), 16);
          break;
        case Sel::kDiamonds: {
          dl->AddRectFilled(a, b, U32(kAccentDark));
          dl->AddRect(a, b, U32(kAccent), 0.0f, 0, 1.5f);
          const float cy = (a.y + b.y) * 0.5f, d = font * 0.32f;
          for (const float cx : {a.x, b.x})
            dl->AddQuad(ImVec2(cx, cy - d), ImVec2(cx + d, cy), ImVec2(cx, cy + d), ImVec2(cx - d, cy), U32(kAccent), 2.0f);
          break;
        }
      }
    } else {
      dl->AddLine(ImVec2(a.x + pad, b.y + 1.0f), ImVec2(b.x - pad, b.y + 1.0f), U32(kAccentDim, 0.35f), 1.0f);
    }
    const float ty = p.y + (row_height_ - font) * 0.5f;
    std::string label = s.label;
    dl->AddText(ImVec2(p.x + pad * 1.6f, ty), U32(sel ? kText : kTextDim), label.c_str());
    if (s.restart) {
      const float lw = ImGui::CalcTextSize(label.c_str()).x;
      dl->AddText(ImVec2(p.x + pad * 1.6f + lw + font * 0.15f, ty), U32(kAccent), "*");
    }
    std::string value;
    if (s.key == kResetKey) {
      value = s.choices[0].label;
    } else if (s.value < 0) {
      value = s.custom;
    } else if (controls && s.value == 0) {
      const XboxButton& xb = kXboxButtons[i < std::size(kXboxButtons) ? i : 0];
      value = TrS(C_DEFAULT_OF, ButtonName(by_position ? xb.by_position : xb.by_letter).c_str());
    } else {
      value = s.choices[size_t(s.value)].label;
    }
    const bool pending = s.restart && s.value != s.running;
    const bool warn = s.key == "four_core_mode" && s.value != s.default_choice;
    const ImVec2 vs = ImGui::CalcTextSize(value.c_str());
    const float vx = p.x + value_x + (value_w - vs.x) * 0.5f;
    dl->AddText(ImVec2(vx, ty), U32(warn ? kWarn : pending ? kPending : (sel ? kAccent : kText)), value.c_str());
    if (sel && s.key != kResetKey) {
      const float cy = p.y + row_height_ * 0.5f, h = font * 0.32f;
      const float lx = p.x + value_x + arrow_w * 0.35f, rx = p.x + value_x + value_w - arrow_w * 0.35f;
      dl->AddTriangleFilled(ImVec2(lx, cy), ImVec2(lx + h * 1.3f, cy - h), ImVec2(lx + h * 1.3f, cy + h), U32(kAccent));
      dl->AddTriangleFilled(ImVec2(rx, cy), ImVec2(rx - h * 1.3f, cy - h), ImVec2(rx - h * 1.3f, cy + h), U32(kAccent));
    }
    if (pending) {
      const char* tag = Tr(F_NEXT);
      const ImVec2 tsz = TextSize(tag);
      const float tx = std::min(vx + vs.x + font * 0.6f, p.x + width - tsz.x - pad);
      dl->AddText(g_text_font, g_text_size, ImVec2(tx, ty + (font - g_text_size) * 0.7f), U32(kPending, 0.85f), tag);
    }
  }
  (void)player;
}

void GameMenuDialog::DrawAchievements() {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float width = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float pad = font * 0.7f;
  rex::system::AchievementManager* manager = Achievements();
  if (!manager) {
    ImGui::TextColored(kTextDim, "%s", Tr(A_NOT_LOADED));
    return;
  }
  if (!icons_) {
    rex::ui::ImmediateDrawer* immediate = immediate_drawer_ ? immediate_drawer_() : nullptr;
    rex::Runtime* runtime = runtime_ ? runtime_() : nullptr;
    if (immediate && runtime)
      icons_ = std::make_unique<rex::ui::AchievementIconCache>(immediate, runtime);
  }
  const auto list = manager->ListAchievements();
  int unlocked = 0, earned = 0, total = 0;
  for (const auto& a : list) {
    total += int(a.gamerscore);
    if (manager->IsUnlocked(a.id)) {
      ++unlocked;
      earned += int(a.gamerscore);
    }
  }
  if (list.empty()) {
    ImGui::TextColored(kTextDim, "%s", Tr(A_NONE));
    return;
  }
  {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    char line[96];
    std::snprintf(line, sizeof(line), "%s", TrDD(A_UNLOCKED_OF, unlocked, int(list.size())).c_str());
    dl->AddText(ImVec2(p.x + pad, p.y), U32(kText), line);
    std::snprintf(line, sizeof(line), "%dG / %dG", earned, total);
    const float gw = ImGui::CalcTextSize(line).x;
    dl->AddText(ImVec2(p.x + width - pad - gw, p.y), U32(kAccent), line);
    const float by = p.y + font * 1.35f, bh = font * 0.32f;
    dl->AddRectFilled(ImVec2(p.x + pad, by), ImVec2(p.x + width - pad, by + bh), U32(kAccentDark), bh * 0.5f);
    const float frac = float(unlocked) / float(list.size());
    if (frac > 0.0f)
      dl->AddRectFilled(ImVec2(p.x + pad, by), ImVec2(p.x + pad + (width - 2.0f * pad) * frac, by + bh), U32(kAccent),
                        bh * 0.5f);
    ImGui::Dummy(ImVec2(width, font * 2.1f));
  }
  const float row_h = font * 2.9f;
  const float icon = row_h - font * 0.6f;
  int& selected = row_[tab_];
  ImGui::BeginChild("##ach", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar);
  ImDrawList* cl = ImGui::GetWindowDrawList();
  const float cw = ImGui::GetContentRegionAvail().x;
  for (size_t i = 0; i < list.size(); ++i) {
    const auto& a = list[i];
    const bool got = manager->IsUnlocked(a.id);
    const bool sel = int(i) == selected;
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::PushID(int(i));
    ImGui::InvisibleButton("##a", ImVec2(cw, row_h));
    if (ImGui::IsItemClicked() && state_ == State::kOpen)
      selected = int(i);
    if (sel && scroll_to_row_) {
      const int visible = std::max(1, int(ImGui::GetWindowHeight() / row_h + 0.01f));
      const int first = std::clamp(int(i) - visible / 2, 0, std::max(0, int(list.size()) - visible));
      ImGui::SetScrollY(float(first) * row_h);
      scroll_to_row_ = false;
    }
    ImGui::PopID();
    const ImVec2 ra(p.x, p.y + 2.0f), rb(p.x + cw, p.y + row_h - 2.0f);
    if (sel) {
      cl->AddRectFilled(ra, rb, U32(kAccentDark), 6.0f);
      cl->AddRectFilled(ra, ImVec2(ra.x + 5.0f, rb.y), U32(kAccent), 2.0f);
    } else if (got) {
      cl->AddRectFilled(ra, rb, U32(kPanel), 6.0f);
    }
    const ImVec2 ia(p.x + pad * 1.4f, p.y + (row_h - icon) * 0.5f), ib(ia.x + icon, ia.y + icon);
    rex::ui::ImmediateTexture* tex = icons_ ? icons_->GetIcon(a) : nullptr;
    if (tex)
      cl->AddImage(reinterpret_cast<ImTextureID>(tex), ia, ib, ImVec2(0, 0), ImVec2(1, 1),
                   got ? IM_COL32_WHITE : IM_COL32(90, 110, 95, 255));
    else
      cl->AddRect(ia, ib, U32(kAccentDim), 4.0f, 0, 2.0f);
    cl->AddRect(ia, ib, U32(got ? kAccent : kAccentDim), 4.0f, 0, got ? 2.0f : 1.0f);
    const float tx = ib.x + pad;
    const float text_w = p.x + cw - pad - tx;
    char score[16];
    std::snprintf(score, sizeof(score), "%uG", a.gamerscore);
    const float sw = ImGui::CalcTextSize(score).x;
    cl->AddText(ImVec2(p.x + cw - pad - sw, p.y + font * 0.35f), U32(got ? kAccent : kTextDim), score);
    cl->AddText(ImVec2(tx, p.y + font * 0.35f), U32(got ? kText : kTextDim), a.label.c_str());
    const std::string& desc = got ? a.description : a.unachieved_description;
    const char* tag = got ? Tr(A_UNLOCKED) : nullptr;
    const float tw = tag ? TextSize(tag).x + pad : 0.0f;
    cl->AddText(g_text_font, g_text_size, ImVec2(tx, p.y + font * 1.55f), U32(kTextDim, got ? 1.0f : 0.8f), desc.c_str(),
                nullptr, text_w - tw);
    if (tag)
      cl->AddText(g_text_font, g_text_size, ImVec2(p.x + cw - pad - TextSize(tag).x, p.y + font * 1.55f), U32(kAccent), tag);
  }
  ImGui::EndChild();
}

namespace {
#define kNote Tr(F_NOTE)
#define kKeysList Tr(F_KEYS)
#define kKeysScroll Tr(F_KEYS_SCROLL)
}

static const std::string* HelpOf(int tab, const int* rows, const std::vector<GameMenuDialog::Setting>* pages,
                                 int page_count, bool* warning) {
  if (warning)
    *warning = false;
  if (tab >= 0 && tab < page_count && rows[tab] < int(pages[tab].size())) {
    const GameMenuDialog::Setting& x = pages[tab][size_t(rows[tab])];
    if (warning)
      *warning = x.key == "four_core_mode";
    return &x.help;
  }
  return nullptr;
}

float GameMenuDialog::FooterHeight(float width) const {
  const float font = ImGui::GetFontSize();
  const float line = g_text_size * 1.3f;
  float help_h = line;
  auto taller = [&](const std::vector<Setting>& rows) {
    for (const Setting& s : rows)
      if (!s.help.empty())
        help_h = std::max(help_h, TextSize(s.help.c_str(), width - font * 0.6f).y + g_text_size * 0.3f);
  };
  for (const auto& page : settings_)
    taller(page);
  const bool one_line = TextSize(kNote).x + TextSize(kKeysList).x + font * 1.5f <= width;
  return font * 0.55f + help_h + line * (one_line ? 1.0f : 2.0f);
}

float GameMenuDialog::FooterKeysHeight() const {
  return ImGui::GetFontSize() * 0.55f + g_text_size * 1.3f;
}

void GameMenuDialog::DrawFooter(float height) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float width = ImGui::GetContentRegionAvail().x;
  const float font = ImGui::GetFontSize();
  const float line = g_text_size * 1.3f;
  const ImVec2 p = ImGui::GetCursorScreenPos();
  dl->AddLine(ImVec2(p.x - 4.0f, p.y + font * 0.2f), ImVec2(p.x + width + 4.0f, p.y + font * 0.2f), U32(kAccentDim), 2.0f);
  bool warning = false;
  const std::string* help = HelpOf(tab_, row_, settings_, kPages, &warning);
  if (help && !help->empty())
    dl->AddText(g_text_font, g_text_size, ImVec2(p.x + font * 0.3f, p.y + font * 0.45f),
                U32(warning ? kWarn : kTextDim), help->c_str(), nullptr, width - font * 0.6f);
  const char* keys = tab_ == kAchievements ? kKeysScroll : kKeysList;
  const bool note = tab_ < kPages;
  const bool one_line = TextSize(kNote).x + TextSize(kKeysList).x + font * 1.5f <= width;
  const float keys_y = p.y + height - line + (line - g_text_size) * 0.5f;
  dl->AddText(g_text_font, g_text_size, ImVec2(p.x + width - TextSize(keys).x - font * 0.3f, keys_y), U32(kTextDim),
              keys);
  if (note)
    dl->AddText(g_text_font, g_text_size, ImVec2(p.x + font * 0.3f, one_line ? keys_y : keys_y - line), U32(kAccent),
                kNote);
  ImGui::Dummy(ImVec2(width, height));
}

}
