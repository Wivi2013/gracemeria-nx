/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <cctype>
#include <rex/cvar.h>
#include <rex/system/xcontent.h>
#include <rex/filesystem.h>
#include <rex/kernel/xboxkrnl/threading.h>
#include <rex/kernel/xam/module.h>
#include <rex/kernel/xam/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/string.h>
#include <rex/system/kernel_state.h>
#include <rex/system/flags.h>
#include <rex/system/gracemeria_language.h>
#include <rex/system/user_module.h>
#include <rex/system/xenumerator.h>
#include <rex/system/xthread.h>
#include <rex/system/xtypes.h>

#if REX_PLATFORM_WIN32
#include <windows.h>
#endif

#include <fmt/format.h>
#include <fmt/xchar.h>

#if defined(__SWITCH__)
#include <pthread.h>
#include <unistd.h>
#include <cstdio>
#include "../../core/threading_switch.h"
extern "C" unsigned int svcSetThreadActivity(unsigned int handle, unsigned int paused);
extern "C" unsigned int envSetNextLoad(const char* path, const char* argv);
extern "C" char** __system_argv;
#endif

REXCVAR_DEFINE_BOOL(xam_relaunch_self, true, "Kernel",
                    "Switch: a title's XamLoaderLaunchTitle of its own executable loads the NRO again with the launch "
                    "data (relaunch.bin beside the NRO; the homebrew loader's next load) instead of ending");

REXCVAR_DEFINE_STRING(xam_relaunch_titles, "", "Kernel",
                      "pgr3-nx: other executables of the title's disc this program carries, as file names separated by "
                      "';' (\"gw.xex\"): XamLoaderLaunchTitle of one starts the program again with it (relaunch.bin, "
                      "relaunch_title.txt beside the program). Empty: such a launch ends the title, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

namespace {
std::string RelaunchFolder() {
#if defined(__SWITCH__)
  if (__system_argv && __system_argv[0]) {
    std::string path = __system_argv[0];
    const size_t slash = path.find_last_of('/');
    if (slash != std::string::npos) return path.substr(0, slash + 1);
  }
  return "";
#else
  return (rex::filesystem::GetExecutableFolder() / "").string();
#endif
}
std::string RelaunchFile() { return RelaunchFolder() + "relaunch.bin"; }
std::string RelaunchTitleFile() { return RelaunchFolder() + "relaunch_title.txt"; }

std::string RelaunchTitleName(const std::string& launch_path) {
  std::string name = rex::string::utf8_find_name_from_guest_path(launch_path);
  for (auto& c : name) c = char(std::tolower(unsigned(c)));
  const std::string list = REXCVAR_GET(xam_relaunch_titles);
  if (list.empty() || name.empty()) return "";
  std::string entries = ";" + list + ";";
  for (auto& c : entries) c = char(std::tolower(unsigned(c)));
  if (entries.find(";" + name + ";") != std::string::npos) return name;
  const auto* exe = REX_KERNEL_STATE()->GetExecutableModule().get();
  std::string running = exe ? rex::string::utf8_find_name_from_guest_path(exe->path()) : "";
  for (auto& c : running) c = char(std::tolower(unsigned(c)));
  if (name == "default.xex" && running != "default.xex") return name;
  return "";
}
}

REXCVAR_DECLARE(uint32_t, user_language);
REXCVAR_DEFINE_BOOL(xam_swap_disc_signal, false, "Kernel",
                    "tw2de_nx (exact): XamSwapDisc (with no title handler, SetSwapDiscHandler) sets the completion "
                    "event the game passes and waits on: every disc's files are in the one game folder, so the swap is "
                    "done at once. FINAL FANTASY XIII waited for ever at the end of chapter 4 (insert disc 2). false: "
                    "success returned and the event left unset, as before");

namespace rex {
namespace kernel {
namespace xam {
using namespace rex::system;

u32 XamFeatureEnabled_entry(u32 unk) {
  return 0;
}

uint8_t schema_bin[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18,
};

u32 XamGetOnlineSchema_entry() {
  static uint32_t schema_guest = 0;

  if (!schema_guest) {
    schema_guest = REX_KERNEL_MEMORY()->SystemHeapAlloc(8 + sizeof(schema_bin));
    auto schema = REX_KERNEL_MEMORY()->TranslateVirtual(schema_guest);
    std::memcpy(schema + 8, schema_bin, sizeof(schema_bin));
    memory::store_and_swap<uint32_t>(schema + 0, schema_guest + 8);
    memory::store_and_swap<uint32_t>(schema + 4, sizeof(schema_bin));
  }

  return schema_guest;
}

#if REX_PLATFORM_WIN32
static SYSTEMTIME xeGetLocalSystemTime(uint64_t filetime) {
  FILETIME t;
  t.dwHighDateTime = filetime >> 32;
  t.dwLowDateTime = (uint32_t)filetime;

  SYSTEMTIME st;
  SYSTEMTIME local_st;
  FileTimeToSystemTime(&t, &st);
  SystemTimeToTzSpecificLocalTime(NULL, &st, &local_st);
  return local_st;
}
#endif

void XamFormatDateString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

#if REX_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  auto str = fmt::format(u"{:02d}/{:02d}/{}", st.wMonth, st.wDay, st.wYear);
  rex::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

void XamFormatTimeString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

#if REX_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  auto str = fmt::format(u"{:02d}:{:02d}", st.wHour, st.wMinute);
  rex::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

u32 keXamBuildResourceLocator(uint64_t module, std::u16string_view container,
                              std::u16string_view resource, mapped_void buffer_ptr,
                              uint32_t buffer_count) {
  std::u16string path;
  if (!module) {
    path = fmt::format(u"file://media:/{}.xzp#{}", container, resource);
    REXKRNL_DEBUG("XamBuildResourceLocator({0}) returning locator to local file {0}.xzp",
                  rex::string::to_utf8(container));
  } else {
    path = fmt::format(u"section://{:X},{}#{}", (uint32_t)module, container, resource);
  }
  rex::string::copy_and_swap_truncating(buffer_ptr.as<char16_t*>(), path, buffer_count);
  return 0;
}

u32 XamBuildResourceLocator_entry(u64 module, mapped_wstring container, mapped_wstring resource,
                                  mapped_void buffer_ptr, u32 buffer_count) {
  return keXamBuildResourceLocator(module, container.value(), resource.value(), buffer_ptr,
                                   buffer_count);
}

u32 XamBuildGamercardResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                           u32 buffer_count) {

  return keXamBuildResourceLocator(0, u"gamercrd", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildSharedSystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  return keXamBuildResourceLocator(0, u"shrdres", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildLegacySystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  return XamBuildSharedSystemResourceLocator_entry(filename, buffer_ptr, buffer_count);
}

u32 XamBuildXamResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                     u32 buffer_count) {
  return keXamBuildResourceLocator(0, u"xam", filename.value(), buffer_ptr, buffer_count);
}

u32 XamGetSystemVersion_entry() {
  return 0;
}

void XCustomRegisterDynamicActions_entry() {
}

u32 XGetAVPack_entry() {
  REXKRNL_IMPORT_RESULT("XGetAVPack", "6");
  return 6;
}

REXCVAR_DEFINE_BOOL(xam_region_from_language, false, "Kernel",
                    "XGetGameRegion follows user_language (Japanese: Japan; Korean, Chinese: Asia; German, Italian, "
                    "Polish, Russian: Europe; the rest 0xFFFF), for a game that picks its language by region "
                    "(ds2-nx). false: 0xFFFF always, as before")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

REXCVAR_DEFINE_STRING(game_region, "USA", "Kernel",
                      "The side of Ace Combat 6's USA/Japan disc: USA (the text in your language, English voices) or Japan "
                      "(Japanese voices too, and Japanese text when language is Japanese). Read at start")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

uint32_t xeXGetGameRegion() {
  static const bool japan = gracemeria::language::RegionIsJapan(REXCVAR_GET(game_region));
  if (japan) {
    return 0x0101u;
  }
  static const bool by_language = REXCVAR_GET(xam_region_from_language);
  if (!by_language) {
    return 0xFFFFu;
  }
  switch (static_cast<rex::system::XLanguage>(REXCVAR_GET(user_language))) {
    case rex::system::XLanguage::kJapanese:
      return 0x0101u;
    case rex::system::XLanguage::kKorean:
    case rex::system::XLanguage::kTChinese:
    case rex::system::XLanguage::kSChinese:
      return 0x01FFu;
    case rex::system::XLanguage::kGerman:
    case rex::system::XLanguage::kItalian:
    case rex::system::XLanguage::kPolish:
    case rex::system::XLanguage::kRussian:
      return 0x02FEu;
    default:
      return 0xFFFFu;
  }
}

u32 XGetGameRegion_entry() {
  return xeXGetGameRegion();
}

u32 XGetLanguage_entry() {
  return rex::system::EffectiveLanguage();
}

u32 XamGetCurrentTitleId_entry() {
  auto module = REX_KERNEL_STATE()->GetExecutableModule();
  if (module) {
    return module->title_id();
  }
  return 0;
}

u32 XamGetExecutionId_entry(mapped_u32 info_ptr) {
  auto module = REX_KERNEL_STATE()->GetExecutableModule();
  assert_not_null(module);

  uint32_t guest_hdr_ptr;
  X_STATUS result = module->GetOptHeader(XEX_HEADER_EXECUTION_INFO, &guest_hdr_ptr);

  if (XFAILED(result)) {
    return result;
  }

  *info_ptr = guest_hdr_ptr;
  return X_STATUS_SUCCESS;
}

u32 XamLoaderSetLaunchData_entry(mapped_void data, u32 size) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  auto& loader_data = xam->loader_data();
  loader_data.launch_data_present = size ? true : false;
  loader_data.launch_data.resize(size);
  std::memcpy(loader_data.launch_data.data(), data, size);
  return 0;
}

static void TakeRelaunchData(XamModule* xam) {
  static bool taken = false;
  if (taken) return;
  taken = true;
  const std::string file = RelaunchFile();
  FILE* f = std::fopen(file.c_str(), "rb");
  if (!f) return;
  std::vector<uint8_t> bytes;
  uint8_t chunk[4096];
  for (size_t n; (n = std::fread(chunk, 1, sizeof(chunk), f)) > 0;) bytes.insert(bytes.end(), chunk, chunk + n);
  std::fclose(f);
  std::remove(file.c_str());
  auto& loader_data = xam->loader_data();
  loader_data.launch_data_present = !bytes.empty();
  loader_data.launch_data = std::move(bytes);
  REXKRNL_INFO("[loader] relaunched with {} bytes of launch data", loader_data.launch_data.size());
}

u32 XamLoaderGetLaunchDataSize_entry(mapped_u32 size_ptr) {
  if (!size_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  TakeRelaunchData(xam.get());
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    *size_ptr = 0;
    return X_ERROR_NOT_FOUND;
  }

  *size_ptr = uint32_t(xam->loader_data().launch_data.size());
  return X_ERROR_SUCCESS;
}

u32 XamLoaderGetLaunchData_entry(mapped_void buffer_ptr, u32 buffer_size) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  TakeRelaunchData(xam.get());
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    return X_ERROR_NOT_FOUND;
  }

  uint32_t copy_size = std::min(uint32_t(loader_data.launch_data.size()), uint32_t(buffer_size));
  std::memcpy(buffer_ptr, loader_data.launch_data.data(), copy_size);
  return X_ERROR_SUCCESS;
}

void XamLoaderLaunchTitle_entry(mapped_string raw_name_ptr, u32 flags) {
  auto xam = REX_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");

  auto& loader_data = xam->loader_data();
  loader_data.launch_flags = flags;

  if (raw_name_ptr) {
    std::string path(raw_name_ptr.value());
    if (path.empty()) {
      loader_data.launch_path = "game:\\default.xex";
    } else {
      if (rex::string::utf8_find_name_from_guest_path(path) == path) {
        path = rex::string::utf8_join_guest_paths(
            rex::string::utf8_find_base_guest_path(
                REX_KERNEL_STATE()->GetExecutableModule()->path()),
            path);
      }
      loader_data.launch_path = path;
    }
  } else {
    assert_always("Game requested exit to dashboard via XamLoaderLaunchTitle");
  }
  REXKRNL_INFO("[loader] XamLoaderLaunchTitle '{}' flags {:08X}, {} bytes of launch data", loader_data.launch_path,
               uint32_t(flags), loader_data.launch_data_present ? loader_data.launch_data.size() : 0);

  const std::string relaunch_title = raw_name_ptr ? RelaunchTitleName(loader_data.launch_path) : "";
  if (!relaunch_title.empty()) {
    if (FILE* f = std::fopen(RelaunchTitleFile().c_str(), "wb")) {
      std::fwrite(relaunch_title.data(), 1, relaunch_title.size(), f);
      std::fclose(f);
    }
    REXKRNL_INFO("[loader] '{}' is carried by this program: starting it again with it (relaunch_title.txt)",
                 relaunch_title);
  }
#if defined(_WIN32)
  if (!relaunch_title.empty()) {
    if (FILE* f = std::fopen(RelaunchFile().c_str(), "wb")) {
      if (loader_data.launch_data_present && !loader_data.launch_data.empty()) {
        std::fwrite(loader_data.launch_data.data(), 1, loader_data.launch_data.size(), f);
      }
      std::fclose(f);
    }
    wchar_t exe_path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = GetCommandLineW();
    if (CreateProcessW(exe_path, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
      CloseHandle(pi.hThread);
      CloseHandle(pi.hProcess);
    }
    rex::FlushLogging();
    TerminateProcess(GetCurrentProcess(), 0);
  }
#endif

#if defined(__SWITCH__)
  const auto* exe = REX_KERNEL_STATE()->GetExecutableModule().get();
  const bool own = raw_name_ptr && exe &&
                   rex::string::utf8_find_name_from_guest_path(loader_data.launch_path) ==
                       rex::string::utf8_find_name_from_guest_path(exe->path());
  if (((own && REXCVAR_GET(xam_relaunch_self)) || !relaunch_title.empty()) && __system_argv && __system_argv[0] &&
      __system_argv[0][0]) {
    if (FILE* f = std::fopen(RelaunchFile().c_str(), "wb")) {
      if (loader_data.launch_data_present && !loader_data.launch_data.empty()) {
        std::fwrite(loader_data.launch_data.data(), 1, loader_data.launch_data.size(), f);
      }
      std::fclose(f);
    }
    envSetNextLoad(__system_argv[0], __system_argv[0]);
    const RexSwitchHandle self = RexSwitchHandleFor(pthread_self());
    auto threads = REX_KERNEL_OBJECTS()->GetObjectsByType<rex::system::XThread>();
    uint32_t paused = 0;
    for (auto& thread : threads) {
      if (!thread->thread()) continue;
      const RexSwitchHandle handle =
          RexSwitchHandleFor(reinterpret_cast<pthread_t>(thread->thread()->native_handle()));
      if (handle == REX_SWITCH_INVALID_HANDLE || handle == self) continue;
      if (svcSetThreadActivity(handle, 1) == 0) ++paused;
    }
    REXKRNL_INFO("[loader] paused {} threads, loading the NRO again", paused);
    rex::FlushLogging();
    _exit(0);
  }
#endif

  REX_KERNEL_STATE()->TerminateTitle();
}

void XamLoaderTerminateTitle_entry() {
  REX_KERNEL_STATE()->TerminateTitle();
}

u32 XamAlloc_entry(u32 unk, u32 size, mapped_u32 out_ptr) {
  assert_true(unk == 0);

  uint32_t ptr = REX_KERNEL_MEMORY()->SystemHeapAlloc(size);
  *out_ptr = ptr;

  return X_ERROR_SUCCESS;
}

u32 XamFree_entry(mapped_u32 ptr) {
  REX_KERNEL_MEMORY()->SystemHeapFree(ptr.guest_address());

  return X_ERROR_SUCCESS;
}

u32 XamQueryLiveHiveW_entry(mapped_wstring name, mapped_void out_buf, u32 out_size,
                            u32 type ) {
  return X_STATUS_INVALID_PARAMETER_1;
}

u32 XamLoaderGetDvdTrayState_entry(mapped_u32 out_state) {
  if (out_state)
    *out_state = 1;
  return X_STATUS_SUCCESS;
}

u32 XamSwapDisc_entry(u32 disc_number, ppc_ptr_t<X_KEVENT> completion, u32 texts) {
  (void)texts;
  static const bool signal = REXCVAR_GET(xam_swap_disc_signal);
  if (signal && completion) {
    REXKRNL_INFO("XamSwapDisc({}): every disc is the game folder, the swap is done (xam_swap_disc_signal)",
                 (uint32_t)disc_number);
    rex::kernel::xboxkrnl::xeKeSetEvent(completion, 1, 0);
    return X_ERROR_SUCCESS;
  }
  REXKRNL_DEBUG("XamSwapDisc({}) - stub, returning success", (uint32_t)disc_number);
  return X_STATUS_SUCCESS;
}

}
}
}

REX_EXPORT(__imp__XamFeatureEnabled, rex::kernel::xam::XamFeatureEnabled_entry)
REX_EXPORT(__imp__XamGetOnlineSchema, rex::kernel::xam::XamGetOnlineSchema_entry)
REX_EXPORT(__imp__XamFormatDateString, rex::kernel::xam::XamFormatDateString_entry)
REX_EXPORT(__imp__XamFormatTimeString, rex::kernel::xam::XamFormatTimeString_entry)
REX_EXPORT(__imp__XamBuildResourceLocator, rex::kernel::xam::XamBuildResourceLocator_entry)
REX_EXPORT(__imp__XamBuildGamercardResourceLocator,
           rex::kernel::xam::XamBuildGamercardResourceLocator_entry)
REX_EXPORT(__imp__XamBuildSharedSystemResourceLocator,
           rex::kernel::xam::XamBuildSharedSystemResourceLocator_entry)
REX_EXPORT(__imp__XamBuildLegacySystemResourceLocator,
           rex::kernel::xam::XamBuildLegacySystemResourceLocator_entry)
REX_EXPORT(__imp__XamBuildXamResourceLocator, rex::kernel::xam::XamBuildXamResourceLocator_entry)
REX_EXPORT(__imp__XamGetSystemVersion, rex::kernel::xam::XamGetSystemVersion_entry)
REX_EXPORT(__imp__XCustomRegisterDynamicActions,
           rex::kernel::xam::XCustomRegisterDynamicActions_entry)
REX_EXPORT(__imp__XGetAVPack, rex::kernel::xam::XGetAVPack_entry)
REX_EXPORT(__imp__XGetGameRegion, rex::kernel::xam::XGetGameRegion_entry)
REX_EXPORT(__imp__XGetLanguage, rex::kernel::xam::XGetLanguage_entry)
REX_EXPORT(__imp__XamGetCurrentTitleId, rex::kernel::xam::XamGetCurrentTitleId_entry)
REX_EXPORT(__imp__XamGetExecutionId, rex::kernel::xam::XamGetExecutionId_entry)
REX_EXPORT(__imp__XamLoaderSetLaunchData, rex::kernel::xam::XamLoaderSetLaunchData_entry)
REX_EXPORT(__imp__XamLoaderGetLaunchDataSize, rex::kernel::xam::XamLoaderGetLaunchDataSize_entry)
REX_EXPORT(__imp__XamLoaderGetLaunchData, rex::kernel::xam::XamLoaderGetLaunchData_entry)
REX_EXPORT(__imp__XamLoaderLaunchTitle, rex::kernel::xam::XamLoaderLaunchTitle_entry)
REX_EXPORT(__imp__XamLoaderTerminateTitle, rex::kernel::xam::XamLoaderTerminateTitle_entry)
REX_EXPORT(__imp__XamAlloc, rex::kernel::xam::XamAlloc_entry)
REX_EXPORT(__imp__XamFree, rex::kernel::xam::XamFree_entry)
REX_EXPORT(__imp__XamQueryLiveHiveW, rex::kernel::xam::XamQueryLiveHiveW_entry)
REX_EXPORT(__imp__XamLoaderGetDvdTrayState, rex::kernel::xam::XamLoaderGetDvdTrayState_entry)
namespace rex::kernel::xam {
static void (*g_swap_disc_handler)(PPCContext& ctx, uint8_t* base) = nullptr;
void SetSwapDiscHandler(void (*handler)(PPCContext& ctx, uint8_t* base)) { g_swap_disc_handler = handler; }
}
extern "C" REX_FUNC(__imp__XamSwapDisc) {
  REX_EXPORT_CENSUS("__imp__XamSwapDisc");
  if (rex::kernel::xam::g_swap_disc_handler) {
    rex::kernel::xam::g_swap_disc_handler(ctx, base);
    return;
  }
  rex::ppc::HostToGuestFunction<rex::kernel::xam::XamSwapDisc_entry>(ctx, base);
}
static rex::ppc::detail::PPCFuncRegistrar _ppc_reg___imp__XamSwapDisc("__imp__XamSwapDisc", &__imp__XamSwapDisc);
