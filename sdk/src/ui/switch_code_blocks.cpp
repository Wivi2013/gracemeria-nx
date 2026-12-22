#if defined(__SWITCH__)

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>

#ifndef REX_SWITCH_TOML_NAME
#define REX_SWITCH_TOML_NAME "katamari.toml"
#endif

extern "C" {
extern char _start;
extern int __system_argc;
extern char** __system_argv;
}

namespace {

constexpr u64 kBlock = 0x200000;
constexpr u64 kPage = 0x1000;

struct Segment {
  u64 va;
  u64 old_src;
  u64 new_src;
  u64 size;
  u64 perm;
};
struct Args {
  u32 process;
  u32 count;
  Segment seg[4];
};
static_assert(sizeof(Segment) == 40 && __builtin_offsetof(Args, seg) == 8, "kStub reads this layout");

const u32 kStub[] = {
    0xa9bd53f3,
    0xa9015bf5,
    0xf90013f7,
    0xaa0003f3,
    0xb9400274,
    0xb9400675,
    0x91002276,
    0x34000595,
    0x2a1403e0,
    0xf94002c1,
    0xf94006c2,
    0xf9400ec3,
    0xd4000f01,
    0x350004e0,
    0x2a1403e0,
    0xf94002c1,
    0xf9400ac2,
    0xf9400ec3,
    0xd4000ee1,
    0x2a0003f7,
    0x350001c0,
    0x2a1403e0,
    0xf94002c1,
    0xf9400ec2,
    0xf94012c3,
    0xd4000e61,
    0x2a0003f7,
    0x340002a0,
    0x2a1403e0,
    0xf94002c1,
    0xf9400ac2,
    0xf9400ec3,
    0xd4000f01,
    0x350002e0,
    0x2a1403e0,
    0xf94002c1,
    0xf94006c2,
    0xf9400ec3,
    0xd4000ee1,
    0x35000220,
    0x2a1403e0,
    0xf94002c1,
    0xf9400ec2,
    0xf94012c3,
    0xd4000e61,
    0x35000160,
    0x2a1703e0,
    0x14000005,
    0x9100a2d6,
    0x510006b5,
    0x17ffffd5,
    0x52800000,
    0xf94013f7,
    0xa9415bf5,
    0xa8c353f3,
    0xd65f03c0,
    0xd4200000,
};

char g_status[320] = "[code blocks] did not run";

struct CodePage {
  void* heap;
  void* va;
};

bool MapCodePage(Handle proc, const void* code, size_t size, CodePage* out) {
  void* page = memalign(kPage, kPage);
  if (!page) return false;
  memset(page, 0, kPage);
  memcpy(page, code, size);
  armDCacheFlush(page, kPage);
  virtmemLock();
  void* va = virtmemFindCodeMemory(kPage, kPage);
  Result rc = va ? svcMapProcessCodeMemory(proc, reinterpret_cast<u64>(va), reinterpret_cast<u64>(page), kPage) : 1;
  virtmemUnlock();
  if (R_FAILED(rc)) {
    free(page);
    return false;
  }
  rc = svcSetProcessMemoryPermission(proc, reinterpret_cast<u64>(va), kPage, Perm_Rx);
  if (R_FAILED(rc)) {
    svcUnmapProcessCodeMemory(proc, reinterpret_cast<u64>(va), reinterpret_cast<u64>(page), kPage);
    free(page);
    return false;
  }
  out->heap = page;
  out->va = va;
  return true;
}

void UnmapCodePage(Handle proc, const CodePage& p) {
  svcUnmapProcessCodeMemory(proc, reinterpret_cast<u64>(p.va), reinterpret_cast<u64>(p.heap), kPage);
  free(p.heap);
}

u64 Blocks(u64 va, u64 size) {
  const u64 lo = (va + kBlock - 1) & ~(kBlock - 1);
  const u64 hi = (va + size) & ~(kBlock - 1);
  return hi > lo ? (hi - lo) / kBlock : 0;
}

bool TomlSays(const char* key, const char* word) {
  if (__system_argc < 1 || !__system_argv || !__system_argv[0]) return false;
  const char* nro = __system_argv[0];
  const char* bar = strrchr(nro, '/');
  if (!bar) return false;
  char path[FS_MAX_PATH];
  const int n = snprintf(path, sizeof(path), "%s%.*s" REX_SWITCH_TOML_NAME, strchr(nro, ':') ? "" : "sdmc:",
                         static_cast<int>(bar - nro + 1), nro);
  if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return false;
  FILE* f = fopen(path, "r");
  if (!f) return false;
  bool off = false;
  char line[256];
  const size_t key_len = strlen(key);
  while (fgets(line, sizeof(line), f)) {
    const char* p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, key, key_len) == 0 && (p[key_len] == ' ' || p[key_len] == '=' || p[key_len] == '\t') &&
        strstr(p, word))
      off = true;
  }
  fclose(f);
  return off;
}

void SelfTest(Handle proc) {
  static const u32 kReturns1[] = {0x52800020, 0xd65f03c0};
  static const u32 kReturns2[] = {0x52800040, 0xd65f03c0};
  CodePage stub, code;
  const auto say = [](const char* what) {
    snprintf(g_status, sizeof(g_status), "[code blocks] no loader (an emulator), left where it is; swap self-test: %s", what);
  };
  if (!MapCodePage(proc, kStub, sizeof(kStub), &stub)) return say("FAILED, no page for the swap");
  if (!MapCodePage(proc, kReturns1, sizeof(kReturns1), &code)) return say("FAILED, no page to swap");
  const auto swap = reinterpret_cast<u32 (*)(Args*)>(stub.va);
  const auto run = reinterpret_cast<int (*)()>(code.va);
  if (run() != 1) return say("FAILED, the first page does not run");
  void* second = memalign(kPage, kPage);
  if (!second) return say("FAILED, no second page");
  memset(second, 0, kPage);
  memcpy(second, kReturns2, sizeof(kReturns2));
  armDCacheFlush(second, kPage);
  Args a = {};
  a.process = proc;
  a.count = 1;
  a.seg[0] = {reinterpret_cast<u64>(code.va), reinterpret_cast<u64>(code.heap), reinterpret_cast<u64>(second), kPage,
              Perm_Rx};
  const u32 good = swap(&a);
  const int after_good = run();
  char what[64];
  snprintf(what, sizeof(what), "%s (0x%X, runs %d)", good == 0 && after_good == 2 ? "passed" : "FAILED", good, after_good);
  say(what);
  svcUnmapProcessCodeMemory(proc, reinterpret_cast<u64>(code.va), reinterpret_cast<u64>(second), kPage);
  free(second);
  free(code.heap);
  UnmapCodePage(proc, stub);
}

bool TurnedOffInToml(const char* key) { return TomlSays(key, "false"); }

void Apply(Handle proc, bool with_data) {
  const u64 text_va = reinterpret_cast<u64>(&_start);
  MemoryInfo text = {}, ro = {}, old = {}, rw = {};
  u32 page_info = 0;
  const auto skip = [](const char* why, u64 value) {
    snprintf(g_status, sizeof(g_status), "[code blocks] left where it is: %s (0x%llX)", why,
             static_cast<unsigned long long>(value));
  };
  if (R_FAILED(svcQueryMemory(&text, &page_info, text_va)) || text.addr != text_va || (text.perm & Perm_Rx) != Perm_Rx) {
    return skip("the text is not what was expected", text.addr);
  }
  const u32 text_type = text.type & 0xFF;
  if (text_type != MemType_ModuleCodeStatic && text_type != MemType_ModuleCodeMutable) {
    return skip("the text is not mapped by a loader", text_type);
  }
  if (R_FAILED(svcQueryMemory(&ro, &page_info, text_va + text.size)) || (ro.perm & Perm_Rw) != Perm_R) {
    return skip("the read-only data is not what was expected", ro.perm);
  }
  const u64 after_ro = text_va + text.size + ro.size;
  MemoryInfo relro = {};
  bool have_relro = false;
  if (with_data && R_SUCCEEDED(svcQueryMemory(&relro, &page_info, after_ro)) && relro.addr == after_ro &&
      (relro.perm & Perm_Rw) == Perm_R &&
      ((relro.type & 0xFF) == MemType_ModuleCodeMutable || (relro.type & 0xFF) == MemType_ModuleCodeStatic)) {
    have_relro = true;
  }
  const u64 rw_at = after_ro + (have_relro ? relro.size : 0);
  const u32 rw_type = (R_SUCCEEDED(svcQueryMemory(&rw, &page_info, rw_at)) ? rw.type : 0) & 0xFF;
  char data_note[96] = "";
  if (with_data && (rw.addr != rw_at || (rw.perm & Perm_Rw) != Perm_Rw ||
                    (rw_type != MemType_ModuleCodeMutable && rw_type != MemType_ModuleCodeStatic))) {
    snprintf(data_note, sizeof(data_note), "; data left: at 0x%llX (expected 0x%llX), perm %u, type 0x%X",
             static_cast<unsigned long long>(rw.addr), static_cast<unsigned long long>(rw_at),
             static_cast<unsigned>(rw.perm), static_cast<unsigned>(rw.type));
    with_data = false;
    have_relro = false;
  }
  u64 total = text.size + ro.size + (have_relro ? relro.size : 0);
  const u64 total_all = total + (with_data ? rw.size : 0);

  u64 heap_base = 0;
  if (R_FAILED(svcGetInfo(&heap_base, InfoType_HeapRegionAddress, CUR_PROCESS_HANDLE, 0)) ||
      R_FAILED(svcQueryMemory(&old, &page_info, heap_base)) || !(old.attr & MemAttr_IsBorrowed)) {
    return skip("the loader's copy is not at the start of the heap", old.attr);
  }

  const u64 sp = reinterpret_cast<u64>(__builtin_frame_address(0));
  if (with_data && sp >= rw.addr && sp < rw.addr + rw.size) {
    snprintf(data_note, sizeof(data_note), "; data left: the stack is in it (0x%llX)", static_cast<unsigned long long>(sp));
    with_data = false;
  }
  u64 size_all = with_data ? total_all : total;
  void* raw = memalign(kBlock, size_all + kBlock + kPage);
  if (!raw && with_data) {
    snprintf(data_note, sizeof(data_note), "; data left: no memory for its copy (%llu KB)",
             static_cast<unsigned long long>(rw.size >> 10));
    with_data = false;
    if (have_relro) {
      total -= relro.size;
      have_relro = false;
    }
    size_all = total;
    raw = memalign(kBlock, size_all + kBlock + kPage);
  }
  if (!raw) return skip("no memory for the copy", size_all);
  const u64 copy = reinterpret_cast<u64>(raw) + ((text_va - reinterpret_cast<u64>(raw)) & (kBlock - 1));
  memcpy(reinterpret_cast<void*>(copy), reinterpret_cast<const void*>(text_va), total);
  armDCacheFlush(reinterpret_cast<void*>(copy), total);

  CodePage stub;
  if (!MapCodePage(proc, kStub, sizeof(kStub), &stub)) {
    free(raw);
    return skip("the swap's page could not be mapped", 0);
  }
  Args a = {};
  a.process = proc;
  a.count = 2;
  a.seg[0] = {text_va, heap_base, copy, text.size, Perm_Rx};
  a.seg[1] = {text_va + text.size, heap_base + text.size, copy + text.size, ro.size, Perm_R};
  if (have_relro) {
    const u64 off = text.size + ro.size;
    a.seg[a.count++] = {relro.addr, heap_base + off, copy + off, relro.size, Perm_R};
  }
  if (with_data) {
    a.seg[a.count++] = {rw.addr, heap_base + total, copy + total, rw.size, Perm_Rw};
    memcpy(reinterpret_cast<void*>(copy + total), reinterpret_cast<const void*>(rw.addr), rw.size);
  }
  const u32 rc = reinterpret_cast<u32 (*)(Args*)>(stub.va)(&a);
  UnmapCodePage(proc, stub);
  if (rc != 0) return skip("the kernel refused the swap", rc);
  snprintf(g_status, sizeof(g_status),
           "[code blocks] text %llu KB and read-only data %llu KB%s now on a copy in line with 2 MB blocks: room for %llu and "
           "%llu blocks%s (0x%llX, copy 0x%llX)",
           static_cast<unsigned long long>(text.size >> 10), static_cast<unsigned long long>(ro.size >> 10),
           with_data ? " and data" : "", static_cast<unsigned long long>(Blocks(text_va, text.size)),
           static_cast<unsigned long long>(Blocks(text_va + text.size, ro.size)),
           with_data ? " (and the data's)" : "", static_cast<unsigned long long>(text_va),
           static_cast<unsigned long long>(copy));
  const size_t used = strlen(g_status);
  if (with_data) {
    snprintf(g_status + used, sizeof(g_status) - used, "; data %llu KB, %llu blocks",
             static_cast<unsigned long long>(rw.size >> 10),
             static_cast<unsigned long long>(Blocks(rw.addr, rw.size)));
  } else {
    snprintf(g_status + used, sizeof(g_status) - used, "%s", data_note[0] ? data_note : "; data left: switched off");
  }
}

__attribute__((constructor(101))) void RexCodeBlocksInit() {
  const Handle proc = envGetOwnProcessHandle();
  if (proc == INVALID_HANDLE) {
    SelfTest(CUR_PROCESS_HANDLE);
    return;
  }
  if (TurnedOffInToml("banjo_code_blocks")) {
    snprintf(g_status, sizeof(g_status), "[code blocks] off (banjo_code_blocks = false)");
    return;
  }
  Apply(proc, !TurnedOffInToml("ssasr_code_blocks_data"));
}

}

extern "C" const char* RexCodeBlocksStatus(void) { return g_status; }

#endif
