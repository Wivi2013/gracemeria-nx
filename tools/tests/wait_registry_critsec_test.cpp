#include <rex/system/wait_registry.h>

#include <cstdio>
#include <cstring>

namespace wr = rex::system::waitreg;

void rex::system::waitreg::WaitGuestCallers(uint32_t out[5]) {
  for (int i = 0; i < 5; ++i)
    out[i] = 0;
}

static int g_failed = 0;
#define CHECK(c)                                                  \
  do {                                                            \
    if (!(c)) {                                                   \
      std::printf("FAIL line %d: %s\n", __LINE__, #c);            \
      ++g_failed;                                                 \
    }                                                             \
  } while (0)

static void put_be32(uint8_t *p, uint32_t v) {
  p[0] = uint8_t(v >> 24);
  p[1] = uint8_t(v >> 16);
  p[2] = uint8_t(v >> 8);
  p[3] = uint8_t(v);
}

int main() {
  alignas(16) uint8_t page[0x1000] = {};
  uint8_t *cs = page + 0x100;
  put_be32(cs + 16, 1);
  put_be32(cs + 20, 1);
  put_be32(cs + 24, 0x80123400u);

  wr::CritSecView v = wr::ReadCriticalSection(0x40001100u, cs);
  CHECK(v.read && v.fits && v.lock_count == 1 && v.recursion == 1 && v.owner == 0x80123400u);
  put_be32(cs + 16, 0xFFFFFFFFu);
  put_be32(cs + 20, 0);
  put_be32(cs + 24, 0);
  v = wr::ReadCriticalSection(0x40001100u, cs);
  CHECK(v.read && !v.fits && v.lock_count == -1 && v.recursion == 0 && v.owner == 0);
  put_be32(cs + 16, 0xDEADBEEFu);
  put_be32(cs + 20, 0x7FFFFFFFu);
  put_be32(cs + 24, 5);
  v = wr::ReadCriticalSection(0x40001100u, cs);
  CHECK(v.read && !v.fits);
  CHECK(!wr::ReadCriticalSection(0x40001FE8u, cs).read);
  CHECK(wr::ReadCriticalSection(0x40001FE4u, cs).read);
  CHECK(!wr::ReadCriticalSection(0, cs).read);
  CHECK(!wr::ReadCriticalSection(0x40001100u, nullptr).read);

  CHECK(!wr::ObjectNotesOn());
  wr::g_on.store(true);
  CHECK(!wr::ObjectNotesOn());
  wr::g_objects_on.store(true);
  CHECK(wr::ObjectNotesOn());
  wr::Begin(0xF8000010u, 2, 1, wr::kWaitOne, -1);
  wr::NoteObjectSlow(0x40001100u, cs, 0x80123400u);
  wr::WaitView views[4];
  size_t n = wr::CopyWaits(views, 4);
  CHECK(n == 1 && views[0].handle == 0xF8000010u && views[0].object_guest == 0x40001100u &&
        views[0].object_host == cs);
  wr::End();
  CHECK(wr::CopyWaits(views, 4) == 0);
  wr::Begin(0xF8000014u, 2, 1, wr::kWaitOne, -1);
  n = wr::CopyWaits(views, 4);
  CHECK(n == 1 && views[0].object_guest == 0 && views[0].object_host == nullptr);
  wr::End();
  CHECK(wr::HostThreadOfKthread(0x80999900u) == 0);
  CHECK(wr::HostThreadOfKthread(0) == 0);

  if (g_failed == 0)
    std::printf("wait_registry_critsec_test: PASS\n");
  return g_failed ? 1 : 0;
}
