#include <cstdint>
#include <cstring>

#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc.h>
#include <rex/system/flags.h>
#include <rex/system/gracemeria_language.h>
#include <rex/system/kernel_state.h>

namespace {

constexpr uint32_t kGamePointer = 0x826E4EB4;
constexpr uint32_t kTextSlotOffset = 0x24474;
constexpr uint32_t kRegionOffset = 0x24480;
constexpr uint32_t kEnglishMenuText = gracemeria::language::MenuTextFile(1);

uint32_t Load32(uint32_t address) {
  uint32_t v;
  std::memcpy(&v, rex::system::kernel_state()->memory()->TranslateVirtual(address), 4);
  return __builtin_bswap32(v);
}

void Store32(uint32_t address, uint32_t value) {
  value = __builtin_bswap32(value);
  std::memcpy(rex::system::kernel_state()->memory()->TranslateVirtual(address), &value, 4);
}

// The file the menu text loader asks for instead of the English one; 0 outside the loader.
thread_local uint32_t t_menu_text_file = 0;

}

// The game's language choice: Japanese or English by region. The disc's other languages are put in here.
REX_EXTERN(__imp__sub_821BB668);
REX_HOOK_RAW(sub_821BB668) {
  __imp__sub_821BB668(ctx, base);
  const uint32_t game = Load32(kGamePointer);
  if (!game)
    return;
  const uint32_t language = rex::system::EffectiveLanguage();
  const uint32_t picked = Load32(game + kTextSlotOffset);
  const uint32_t slot = gracemeria::language::TextSlot(language, picked);
  if (slot != picked)
    Store32(game + kTextSlotOffset, slot);
  REXLOG_INFO("[gracemeria] language: console {}, region {:04X}, text slot {} (the game's own: {})", language,
              Load32(game + kRegionOffset), slot, picked);
}

// The menu text loader reads file 2 (Japanese) or 3 (any other slot).
REX_EXTERN(__imp__sub_821BBC30);
REX_HOOK_RAW(sub_821BBC30) {
  const uint32_t game = Load32(kGamePointer);
  const uint32_t slot = game ? Load32(game + kTextSlotOffset) : 1;
  t_menu_text_file = gracemeria::language::MenuTextFile(slot);
  REXLOG_INFO("[gracemeria] menu text: file {}", t_menu_text_file);
  __imp__sub_821BBC30(ctx, base);
  t_menu_text_file = 0;
}

REX_EXTERN(__imp__sub_821D28F0);
REX_HOOK_RAW(sub_821D28F0) {
  if (t_menu_text_file && ctx.r4.u32 == kEnglishMenuText)
    ctx.r4.u64 = t_menu_text_file;
  __imp__sub_821D28F0(ctx, base);
}

REX_EXTERN(__imp__sub_821D3128);
REX_HOOK_RAW(sub_821D3128) {
  if (t_menu_text_file && ctx.r5.u32 == kEnglishMenuText)
    ctx.r5.u64 = t_menu_text_file;
  __imp__sub_821D3128(ctx, base);
}
