#include <cstdint>
#include <cstdio>
#include <vector>

struct Model {
  bool count_each;
  std::vector<int> pending;
  uint32_t count = 0;
  std::vector<int> copied;
  void Record(int draw, bool indices) {
    pending.push_back(draw);
    if (indices)
      pending.push_back(draw);
    count += 1;
    if (count_each && indices)
      count += 1;
  }
  void HookFirstStep() {
    if (count == 0)
      return;
    for (int draw : pending) {
      copied.push_back(draw);
      count -= 1;
    }
    pending.clear();
  }
};

static bool Run(bool count_each, bool verbose) {
  Model m{count_each};
  m.Record(1, true);
  m.HookFirstStep();
  const uint32_t after_indexed = m.count;
  m.Record(2, false);
  m.HookFirstStep();
  const bool draw2_copied_in_time = m.pending.empty() && !m.copied.empty() && m.copied.back() == 2;
  if (verbose)
    std::printf("%s: count after the indexed draw's flush %08X, draw 2 copied before draw 3: %s\n",
                count_each ? "fixed" : "base ", after_indexed, draw2_copied_in_time ? "yes" : "no");
  return after_indexed == 0 && draw2_copied_in_time && m.count == 0;
}

int main() {
  const bool fixed = Run(true, true);
  const bool base = Run(false, true);
  return (fixed && !base) ? 0 : 1;
}
