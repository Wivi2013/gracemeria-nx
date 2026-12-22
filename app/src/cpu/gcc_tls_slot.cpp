namespace {
struct Slots {
  void* value[8] = {};
  void (*drop[8])(void*) = {};
  ~Slots() {
    for (int i = 0; i < 8; ++i)
      if (value[i] && drop[i]) drop[i](value[i]);
  }
};
thread_local Slots t_slots;
}

extern "C" void* rex_gcc_tls_get(unsigned slot, void* (*make)(), void (*drop)(void*)) {
  Slots& s = t_slots;
  if (!s.value[slot]) {
    s.value[slot] = make();
    s.drop[slot] = drop;
  }
  return s.value[slot];
}
