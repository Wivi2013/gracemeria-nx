#include "rex/system/gracemeria_language.h"

#include <cstdio>

using gracemeria::language::MenuTextFile;
using gracemeria::language::RegionIsJapan;
using gracemeria::language::TextSlot;

namespace {

int failures = 0;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++failures;
  }
}

}

int main() {
  // Console languages: 1 English, 2 Japanese, 3 German, 4 French, 5 Spanish, 6 Italian, 7 Korean ... 12 Russian.
  // The disc's text slots: 0 Japanese, 1 English, 2 a second English, 3 German, 4 Italian, 5 French, 6 Spanish.
  Check(TextSlot(3, 1) == 3, "German has slot 3");
  Check(TextSlot(6, 1) == 4, "Italian has slot 4");
  Check(TextSlot(4, 1) == 5, "French has slot 5");
  Check(TextSlot(5, 1) == 6, "Spanish has slot 6");
  Check(TextSlot(1, 1) == 1, "English stays the game's own");
  Check(TextSlot(2, 0) == 0, "Japanese in the Japan region stays Japanese");
  Check(TextSlot(2, 1) == 1, "Japanese in the USA region stays English, as the game chose");
  for (unsigned language : {0u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 0xFFFFFFFFu})
    Check(TextSlot(language, 1) == 1, "a language the disc does not have stays English");
  Check(TextSlot(3, 0) == 3, "a language the disc has wins over the game's Japanese guess");

  Check(MenuTextFile(0) == 2, "Japanese menu text is file 2");
  Check(MenuTextFile(1) == 3, "English menu text is file 3");
  Check(MenuTextFile(3) == 5, "German menu text is file 5");
  Check(MenuTextFile(4) == 6, "Italian menu text is file 6");
  Check(MenuTextFile(5) == 7, "French menu text is file 7");
  Check(MenuTextFile(6) == 8, "Spanish menu text is file 8");
  Check(MenuTextFile(7) == 3 && MenuTextFile(0xFFFFFFFFu) == 3, "a slot the disc does not have reads English");

  Check(RegionIsJapan("Japan") && RegionIsJapan("japan"), "Japan in any case");
  Check(!RegionIsJapan("USA") && !RegionIsJapan("") && !RegionIsJapan("Japanese"), "anything else is the USA side");

  if (failures == 0) std::printf("all pass\n");
  return failures == 0 ? 0 : 1;
}
