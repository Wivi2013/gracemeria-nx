#include <stdint.h>

#define RENUT_BOLT_IND_SLOTS (1u << 18)
#define RENUT_BOLT_IND_PROBES 64u

typedef struct {
  uint64_t target;
  uint32_t site;
  uint32_t state;
  uint64_t count;
} RenutBoltIndSlot;

RenutBoltIndSlot renut_bolt_ind_table[RENUT_BOLT_IND_SLOTS];
uint64_t renut_bolt_ind_dropped;
const uint64_t renut_bolt_ind_slots = RENUT_BOLT_IND_SLOTS;

void renut_bolt_rt_record(uint64_t target, uint64_t site) {
  uint64_t h = (target ^ (site * 0x9E3779B97F4A7C15ull)) * 0xFF51AFD7ED558CCDull;
  uint32_t i = (uint32_t)(h >> 40) & (RENUT_BOLT_IND_SLOTS - 1);
  for (uint32_t probe = 0; probe < RENUT_BOLT_IND_PROBES; probe++, i = (i + 1) & (RENUT_BOLT_IND_SLOTS - 1)) {
    RenutBoltIndSlot *s = &renut_bolt_ind_table[i];
    uint32_t state = __atomic_load_n(&s->state, __ATOMIC_ACQUIRE);
    if (state == 0) {
      uint32_t expected = 0;
      if (__atomic_compare_exchange_n(&s->state, &expected, 1u, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        s->target = target;
        s->site = (uint32_t)site;
        __atomic_store_n(&s->state, 2u, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s->count, 1, __ATOMIC_RELAXED);
        return;
      }
      state = expected;
    }
    if (state == 2 && s->target == target && s->site == (uint32_t)site) {
      __atomic_fetch_add(&s->count, 1, __ATOMIC_RELAXED);
      return;
    }
  }
  __atomic_fetch_add(&renut_bolt_ind_dropped, 1, __ATOMIC_RELAXED);
}
