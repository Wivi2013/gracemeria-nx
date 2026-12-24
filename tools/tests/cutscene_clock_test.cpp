// Story cutscenes against real time: g++ -std=c++20 -Iapp/src tools/tests/cutscene_clock_test.cpp
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>

#include "cutscene_clock.h"

using gracemeria::CutsceneClock;

static int failures = 0;
#define CHECK(x) \
  do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

struct Scene {
  CutsceneClock clock;
  int64_t now = 5'000'000;
  uint32_t frame = 100;
  int64_t voice = 0;      // what was played since the voice started, in us
  int steps = 0;
  int most = 0;

  int Start() { return steps = clock.Steps(now, voice, frame, true); }
  int Frame(int64_t us, uint32_t frames = 1, bool voice_runs = true) {
    now += us;
    frame += frames;
    if (voice_runs)
      voice += us;
    const int n = clock.Steps(now, voice, frame, true);
    steps += n;
    most = n > most ? n : most;
    return n;
  }
  // How many scene frames the picture is behind the voice.
  double Behind() const { return double(voice) * 30000.0 / 1001.0 / 1e6 - (steps - 1); }
};

int main() {
  {  // Before the voice starts each drawn frame is one step, late or not.
    CutsceneClock clock;
    CHECK(clock.Steps(0, 0, 1, false) == 1);
    CHECK(clock.Steps(400'000, 400'000, 2, false) == 1);
    CHECK(clock.Steps(410'000, 410'000, 3, true) == 1);
  }
  {  // A steady 30 fps stays as it was, small jitter included.
    Scene s;
    CHECK(s.Start() == 1);
    for (int i = 0; i < 900; ++i)
      CHECK(s.Frame(33'333 + (i % 2 ? 6'000 : -6'000)) == 1);
  }
  {  // One 195 ms frame is made up within a few frames, two extra steps at most in each.
    Scene s;
    s.Start();
    for (int i = 0; i < 30; ++i)
      s.Frame(33'333);
    s.Frame(195'000);
    for (int i = 0; i < 4; ++i)
      s.Frame(33'333);
    CHECK(std::fabs(s.Behind()) < 2.0);
    CHECK(s.most == 3);
    CHECK(s.Frame(33'333) == 1);
  }
  for (int64_t us : {41'667, 50'000, 66'667, 90'000}) {  // 24, 20, 15 and 11 fps for a minute
    Scene s;
    s.Start();
    for (int64_t t = 0; t < 60'000'000; t += us)
      s.Frame(us);
    CHECK(std::fabs(s.Behind()) < 2.0);
  }
  {  // A pause (frames drawn without the scene, the voice silent) is not made up.
    Scene s;
    s.Start();
    for (int i = 0; i < 30; ++i)
      s.Frame(33'333);
    CHECK(s.Frame(400'000, 24, false) == 1);
    CHECK(s.Frame(33'333) == 1);
    CHECK(s.Frame(33'333) == 1);
  }
  for (int64_t freeze : {2'380'000, 5'087'000}) {  // Two logs: one frame while shaders compiled, the voices ran on.
    Scene s;
    s.Start();
    for (int i = 0; i < 30; ++i)
      s.Frame(33'333);
    s.Frame(freeze);
    for (int i = 0; i < 8; ++i)  // The picture goes to its place at once, not fast-forward for seconds.
      s.Frame(33'333);
    CHECK(std::fabs(s.Behind()) < 2.0);
    CHECK(s.Frame(33'333) == 1);
  }
  {  // The HOME menu stops the whole program: one very long frame in which nothing was played is not made up.
    Scene s;
    s.Start();
    s.Frame(33'333);
    CHECK(s.Frame(20'000'000, 1, false) == 1);
    CHECK(s.Frame(33'333) == 1);
  }
  {  // The next scene starts from its own voice.
    Scene s;
    s.Start();
    s.Frame(300'000);
    CHECK(s.clock.Steps(s.now + 33'333, s.voice + 33'333, s.frame + 1, false) == 1);
    CHECK(s.clock.Steps(s.now + 66'666, s.voice + 66'666, s.frame + 2, true) == 1);
    CHECK(s.clock.Steps(s.now + 99'999, s.voice + 99'999, s.frame + 3, true) == 1);
  }
  if (failures == 0)
    std::printf("cutscene_clock_test: OK\n");
  return failures != 0;
}
