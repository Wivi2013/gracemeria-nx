#include <rex/hook.h>
#include <rex/cvar.h>
#include <rex/logging.h>
#include "rex_macros.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_MSC_VER)
#include <stdlib.h>
#define RENUT_BSWAP32(x) _byteswap_ulong(x)
#else
#define RENUT_BSWAP32(x) __builtin_bswap32(x)
#endif

static constexpr uint32_t kItemCount = 0x82E1048C;

static constexpr uint32_t kItemTextOff = 8;
static constexpr uint32_t kItemFlagOff = 268;
static constexpr uint32_t kItemLenOff = 272;

static constexpr uint32_t kMenuListOff = 284;
static constexpr uint32_t kMenuList2Off = 248;
static constexpr uint32_t kPauseLeftMsgOff = 264;
static constexpr uint32_t kPauseRightMsgOff = 268;

static constexpr uint32_t kSectionArray = 0x82E1045C;
static constexpr uint32_t kSectionCount = 0x82E10458;
static constexpr uint32_t kGuestSectionMax = 12;
static constexpr uint32_t kSectionRenut = 8;
static constexpr uint32_t kSectionTitleElemOff = 196;
static constexpr uint32_t kPauseModeField = 440;
static constexpr uint32_t kSectionIconBorrow = 3;
static constexpr bool kTuPauseTab = false;

REX_EXTERN(__imp__sub_8258E8F8);
REX_EXTERN(__imp__sub_8258E008);
REX_EXTERN(__imp__sub_8258D3A8);
REX_EXTERN(__imp__sub_8258D038);
REX_EXTERN(__imp__sub_8258C948);

REX_IMPORT(sub_8258DC38, RenutRebuildPauseMenu, void(uint32_t));
REX_IMPORT(sub_8255E5B0, RenutGetCurSel, uint32_t(uint32_t));
REX_IMPORT(sub_82A25780, RenutSetTitleText, uint32_t(uint32_t, uint32_t));

using rex::cvar::FlagType;

struct CvarRow {
  std::string name;
  FlagType type;
  std::vector<std::string> allowed;
  std::optional<double> min;
  std::optional<double> max;
};

struct CvarCategory {
  std::string display;
  bool expanded = true;
  std::vector<CvarRow> cvars;
};

enum class RowKind { Header, Cvar };
struct DisplayRow {
  RowKind kind;
  size_t cat;
  size_t cvar;
};

static bool g_cvarMenuOpen = false;
static std::vector<CvarCategory> g_cats;
static std::vector<DisplayRow> g_rows;
static std::vector<uint32_t> g_rowItemObj;

static int g_restoreSel = -1;

static bool g_pendingRebuild = false;
static uint32_t g_pendingRebuildObj = 0;

static std::string PrettyCategory(const std::string& category) {
  size_t slash = category.rfind('/');
  std::string name = (slash == std::string::npos) ? category : category.substr(slash + 1);
  return name.empty() ? "General" : name;
}

static void RebuildRows() {
  g_rows.clear();
  for (size_t c = 0; c < g_cats.size(); ++c) {
    g_rows.push_back({RowKind::Header, c, 0});
    if (g_cats[c].expanded) {
      for (size_t v = 0; v < g_cats[c].cvars.size(); ++v)
        g_rows.push_back({RowKind::Cvar, c, v});
    }
  }
  g_rowItemObj.assign(g_rows.size(), 0);
}

static void SnapshotCvars() {
  g_cats.clear();
  for (const auto& e : rex::cvar::GetRegistry()) {
    if (e.category.rfind("Nuts&Bolts", 0) != 0)
      continue;
    CvarRow row;
    row.name = e.name;
    row.type = e.type;
    row.allowed = e.constraints.allowed_values;
    row.min = e.constraints.min;
    row.max = e.constraints.max;

    const std::string pretty = PrettyCategory(e.category);
    size_t ci = g_cats.size();
    for (size_t i = 0; i < g_cats.size(); ++i) {
      if (g_cats[i].display == pretty) {
        ci = i;
        break;
      }
    }
    if (ci == g_cats.size())
      g_cats.push_back({pretty, true, {}});
    g_cats[ci].cvars.push_back(std::move(row));
  }
  RebuildRows();
}

static uint32_t CvarModeRowCount() {
  return static_cast<uint32_t>(g_rows.size());
}

static inline uint32_t ReadGuestBE32(uint8_t* base, uint32_t gaddr) {
  return RENUT_BSWAP32(*reinterpret_cast<uint32_t*>(base + gaddr));
}
static inline void WriteGuestBE32(uint8_t* base, uint32_t gaddr, uint32_t value) {
  *reinterpret_cast<uint32_t*>(base + gaddr) = RENUT_BSWAP32(value);
}

static void SetItemLabel(uint8_t* base, uint32_t itemObj, const std::string& text) {
  uint8_t* dst = base + itemObj + kItemTextOff;
  constexpr size_t kMaxChars = 120;
  size_t n = text.size() < kMaxChars ? text.size() : kMaxChars;
  for (size_t i = 0; i < n; ++i) {
    dst[i * 2 + 0] = 0x00;
    dst[i * 2 + 1] = static_cast<uint8_t>(text[i]);
  }
  dst[n * 2 + 0] = 0x00;
  dst[n * 2 + 1] = 0x00;
  WriteGuestBE32(base, itemObj + kItemFlagOff, 0);
  WriteGuestBE32(base, itemObj + kItemLenOff, static_cast<uint32_t>(n));
}

static void WriteWideBE(uint8_t* base, uint32_t gaddr, const char* s) {
  uint8_t* d = base + gaddr;
  size_t i = 0;
  for (; s[i]; ++i) {
    d[i * 2 + 0] = 0x00;
    d[i * 2 + 1] = static_cast<uint8_t>(s[i]);
  }
  d[i * 2 + 0] = 0x00;
  d[i * 2 + 1] = 0x00;
}

static bool IsCyclable(const CvarRow& row) {
  if (row.type == FlagType::Boolean)
    return false;
  if (!row.allowed.empty())
    return true;
  const bool numeric = row.type == FlagType::Int32 || row.type == FlagType::Int64 ||
                       row.type == FlagType::Uint32 || row.type == FlagType::Uint64;
  return numeric && (row.min.has_value() || row.max.has_value());
}

static std::string CvarRowLabel(const CvarRow& row) {
  if (row.type == FlagType::Command)
    return std::string("> ") + row.name;
  std::string value = rex::cvar::GetFlagByName(row.name);
  if (row.type == FlagType::Boolean) {
    bool on = (value == "true" || value == "1" || value == "yes");
    return std::string(on ? "[x] " : "[ ] ") + row.name;
  }
  if (IsCyclable(row))
    return row.name + ":  < " + value + " >";
  return row.name + ":  " + value;
}

static std::string DisplayRowLabel(uint32_t index) {
  const DisplayRow& row = g_rows[index];
  const CvarCategory& cat = g_cats[row.cat];
  if (row.kind == RowKind::Header)
    return std::string(cat.expanded ? "[-] " : "[+] ") + cat.display;
  return "    " + CvarRowLabel(cat.cvars[row.cvar]);
}

static bool UpdateRowInPlace(uint8_t* base, uint32_t sel) {
  if (sel < g_rowItemObj.size() && g_rowItemObj[sel] != 0) {
    SetItemLabel(base, g_rowItemObj[sel], DisplayRowLabel(sel));
    return true;
  }
  return false;
}

static void ApplyCvarChange(const CvarRow& row, bool forward) {
  const std::string cur = rex::cvar::GetFlagByName(row.name);

  if (row.type == FlagType::Boolean) {
    bool on = (cur == "true" || cur == "1" || cur == "yes");
    rex::cvar::SetFlagByName(row.name, on ? "false" : "true");
    return;
  }

  if (!row.allowed.empty()) {
    const size_t n = row.allowed.size();
    size_t idx = 0;
    for (size_t i = 0; i < n; ++i) {
      if (row.allowed[i] == cur) {
        idx = i;
        break;
      }
    }
    size_t next = forward ? (idx + 1) % n : (idx + n - 1) % n;
    rex::cvar::SetFlagByName(row.name, row.allowed[next]);
    return;
  }

  if (row.type == FlagType::Int32 || row.type == FlagType::Int64 ||
      row.type == FlagType::Uint32 || row.type == FlagType::Uint64) {
    long long v = std::strtoll(cur.c_str(), nullptr, 10);
    long long nv = v + (forward ? 1 : -1);
    if (row.max && nv > static_cast<long long>(*row.max))
      nv = row.min ? static_cast<long long>(*row.min) : static_cast<long long>(*row.max);
    else if (row.min && nv < static_cast<long long>(*row.min))
      nv = row.max ? static_cast<long long>(*row.max) : static_cast<long long>(*row.min);
    rex::cvar::SetFlagByName(row.name, std::to_string(nv));
    return;
  }

}

static constexpr const char* kRenutConfigPath = "renut.toml";

static std::string TomlQuote(const std::string& s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  out += '"';
  return out;
}

static std::string TrimWs(const std::string& s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == std::string::npos)
    return "";
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

void RenutSaveConfig() {
  std::unordered_map<std::string, std::string> desired;
  std::unordered_set<std::string> managed;
  for (const auto& e : rex::cvar::GetRegistry()) {
    if (e.type == FlagType::Command)
      continue;
    managed.insert(e.name);
    const std::string val = e.getter();
    if (val != e.default_value)
      desired[e.name] = (e.type == FlagType::String) ? TomlQuote(val) : val;
  }

  std::vector<std::string> out;
  bool fileExisted = false;
  {
    std::ifstream in(kRenutConfigPath);
    if (in) {
      fileExisted = true;
      std::string line;
      while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r')
          line.pop_back();

        const std::string trimmed = TrimWs(line);
        bool handled = false;
        if (!trimmed.empty() && trimmed[0] != '#' && trimmed[0] != '[') {
          const size_t eq = trimmed.find('=');
          if (eq != std::string::npos) {
            const std::string key = TrimWs(trimmed.substr(0, eq));
            if (managed.count(key)) {
              auto it = desired.find(key);
              if (it != desired.end()) {
                out.push_back(key + " = " + it->second);
                desired.erase(it);
              }
              handled = true;
            }
          }
        }
        if (!handled)
          out.push_back(line);
      }
    }
  }

  if (!fileExisted && desired.empty())
    return;

  std::vector<std::pair<std::string, std::string>> added(desired.begin(), desired.end());
  std::sort(added.begin(), added.end());
  for (const auto& kv : added)
    out.push_back(kv.first + " = " + kv.second);

  std::ofstream f(kRenutConfigPath, std::ios::trunc);
  if (!f) {
    REXLOG_ERROR("RenutSaveConfig: failed to open {}", kRenutConfigPath);
    return;
  }
  for (const auto& l : out)
    f << l << "\n";
}

void pauseMenu_InjectItems() {
  if (!g_cvarMenuOpen)
    return;
  REX_PPC_MEMBASE_PTR(membase);
  WriteGuestBE32(membase, kItemCount, CvarModeRowCount());
}

void pauseMenu_RestoreSel(PPCRegister& r4) {
  if (g_restoreSel >= 0) {
    r4.u32 = static_cast<uint32_t>(g_restoreSel);
    g_restoreSel = -1;
  }
}

REX_HOOK_RAW(sub_8258E8F8) {
  const uint32_t index = ctx.r4.u32;
  const uint32_t itemObj = ctx.r5.u32;

  if (g_cvarMenuOpen && index < g_rows.size()) {
    if (index < g_rowItemObj.size())
      g_rowItemObj[index] = itemObj;
    SetItemLabel(base, itemObj, DisplayRowLabel(index));
    ctx.r3.u64 = 1;
    return;
  }

  __imp__sub_8258E8F8(ctx, base);
}

REX_HOOK_RAW(sub_8258E008) {
  const uint32_t pauseObj = ctx.r3.u32;
  const uint32_t source = ctx.r4.u32;

  const uint32_t list = ReadGuestBE32(base, pauseObj + kMenuListOff);
  const uint32_t list2 = ReadGuestBE32(base, pauseObj + kMenuList2Off);
  const bool forUs = (source == list || source == list2);

  if (forUs && g_cvarMenuOpen) {
    uint32_t sel;
    {
      rex::CallFrame frame{ctx};
      sel = RenutGetCurSel(frame, base, list);
    }
    if (sel < g_rows.size()) {
      const DisplayRow& row = g_rows[sel];
      if (row.kind == RowKind::Header) {
        g_cats[row.cat].expanded = !g_cats[row.cat].expanded;
        RebuildRows();
        g_restoreSel = -1;
        g_pendingRebuildObj = pauseObj;
        g_pendingRebuild = true;
      } else {
        const CvarRow& cv = g_cats[row.cat].cvars[row.cvar];
        if (cv.type == FlagType::Command) {
          rex::cvar::InvokeCommand(cv.name, "");
        } else {
          ApplyCvarChange(cv, true);
          RenutSaveConfig();
          if (!UpdateRowInPlace(base, sel)) {
            g_restoreSel = static_cast<int>(sel);
            g_pendingRebuildObj = pauseObj;
            g_pendingRebuild = true;
          }
        }
      }
      ctx.r3.u64 = 1;
      return;
    }
  }

  __imp__sub_8258E008(ctx, base);
}

void renutCvarMenu_FrameTick() {
  if (!g_pendingRebuild)
    return;
  g_pendingRebuild = false;
  if (g_cvarMenuOpen)
    RenutRebuildPauseMenu(g_pendingRebuildObj);
}

void pauseSection_InjectTab() {
  if (kTuPauseTab == false)
    return;
  REX_PPC_MEMBASE_PTR(membase);
  uint32_t count = ReadGuestBE32(membase, kSectionCount);
  if (count < kGuestSectionMax) {
    WriteGuestBE32(membase, kSectionArray + count * 4, kSectionRenut);
    WriteGuestBE32(membase, kSectionCount, count + 1);
  }
}

REX_HOOK_RAW(sub_8258D3A8) {
  const uint32_t tabPos = ctx.r4.u32;
  const uint32_t idAddr = kSectionArray + tabPos * 4;
  if (ReadGuestBE32(base, idAddr) == kSectionRenut) {
    WriteGuestBE32(base, idAddr, kSectionIconBorrow);
    __imp__sub_8258D3A8(ctx, base);
    WriteGuestBE32(base, idAddr, kSectionRenut);
    return;
  }
  __imp__sub_8258D3A8(ctx, base);
}

#if 0
REX_HOOK_RAW(sub_825A7CF0) {
  const uint32_t pauseObj = ctx.r3.u32;
  const uint32_t tabPos = ctx.r4.u32;
  if (ReadGuestBE32(base, kSectionArray + tabPos * 4) == kSectionRenut) {
    const uint32_t titleEl = ReadGuestBE32(base, pauseObj + kSectionTitleElemOff);
    const uint32_t savedR1 = ctx.r1.u32;
    ctx.r1.u32 = (ctx.r1.u32 - 64) & ~15u;
    const uint32_t scratch = ctx.r1.u32;
    WriteWideBE(base, scratch, "reNut Settings");
    {
      rex::CallFrame frame{ctx};
      RenutSetTitleText(frame, base, titleEl, scratch);
    }
    ctx.r1.u32 = savedR1;
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_825A7CF0(ctx, base);
}
#endif

REX_HOOK_RAW(sub_8258D038) {
  const uint32_t pauseObj = ctx.r3.u32;
  const uint32_t mode = ctx.r4.u32;

  if (mode == kSectionRenut) {
    SnapshotCvars();
    g_cvarMenuOpen = true;
    g_restoreSel = -1;
    __imp__sub_8258D038(ctx, base);
    rex::CallFrame frame{ctx};
    RenutRebuildPauseMenu(frame, base, pauseObj);
    return;
  }

  g_cvarMenuOpen = false;
  __imp__sub_8258D038(ctx, base);
}

REX_HOOK_RAW(sub_8258C948) {
  const uint32_t pauseObj = ctx.r3.u32;
  const uint32_t source = ctx.r4.u32;
  const uint32_t modeAddr = pauseObj + kPauseModeField;
  const bool inRenut = (ReadGuestBE32(base, modeAddr) == kSectionRenut);

  if (g_pendingRebuild) {
    g_pendingRebuild = false;
    if (g_cvarMenuOpen) {
      rex::CallFrame frame{ctx};
      RenutRebuildPauseMenu(frame, base, g_pendingRebuildObj);
    }
  }

  // Dpad left/right on a cyclable (non-bool) cvar row changes its value instead
  // of switching sections. Other rows fall through to normal tab navigation.
  if (inRenut && g_cvarMenuOpen) {
    const uint32_t leftMsg = ReadGuestBE32(base, pauseObj + kPauseLeftMsgOff);
    const uint32_t rightMsg = ReadGuestBE32(base, pauseObj + kPauseRightMsgOff);
    if (source == leftMsg || source == rightMsg) {
      const uint32_t list = ReadGuestBE32(base, pauseObj + kMenuListOff);
      uint32_t sel;
      {
        rex::CallFrame frame{ctx};
        sel = RenutGetCurSel(frame, base, list);
      }
      if (sel < g_rows.size() && g_rows[sel].kind == RowKind::Cvar) {
        const CvarRow& cv = g_cats[g_rows[sel].cat].cvars[g_rows[sel].cvar];
        if (IsCyclable(cv)) {
          ApplyCvarChange(cv, source == rightMsg);
          RenutSaveConfig();
          if (!UpdateRowInPlace(base, sel)) {
            g_restoreSel = static_cast<int>(sel);
            g_pendingRebuildObj = pauseObj;
            g_pendingRebuild = true;
          }
          ctx.r3.u64 = 1;
          return;
        }
      }
    }
  }

  if (inRenut) {
    WriteGuestBE32(base, modeAddr, 0);
    __imp__sub_8258C948(ctx, base);
    if (ReadGuestBE32(base, modeAddr) == 0)
      WriteGuestBE32(base, modeAddr, kSectionRenut);
    return;
  }
  __imp__sub_8258C948(ctx, base);
}
