#pragma once

#if defined(__SWITCH__)

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint32_t RexSwitchHandle;
#define REX_SWITCH_INVALID_HANDLE ((RexSwitchHandle)0)

#define CPU_SETSIZE 64

typedef struct {
    uint64_t bits;
} cpu_set_t;

static inline void CPU_ZERO(cpu_set_t* s) { s->bits = 0; }
static inline void CPU_SET(int cpu, cpu_set_t* s) {
    if (cpu >= 0 && cpu < CPU_SETSIZE) s->bits |= (uint64_t)1 << cpu;
}
static inline void CPU_CLR(int cpu, cpu_set_t* s) {
    if (cpu >= 0 && cpu < CPU_SETSIZE) s->bits &= ~((uint64_t)1 << cpu);
}
static inline int CPU_ISSET(int cpu, const cpu_set_t* s) {
    return (cpu >= 0 && cpu < CPU_SETSIZE) && ((s->bits >> cpu) & 1);
}
static inline int CPU_COUNT(const cpu_set_t* s) {
    return __builtin_popcountll(s->bits);
}

#ifndef SA_RESTART
#define SA_RESTART 0
#endif

#ifndef PTHREAD_MUTEX_STALLED
#define PTHREAD_MUTEX_STALLED 0
#endif
#ifndef PTHREAD_MUTEX_ROBUST
#define PTHREAD_MUTEX_ROBUST 1
#endif

int pthread_mutexattr_setrobust(pthread_mutexattr_t* attr, int robustness);
int pthread_mutexattr_getrobust(const pthread_mutexattr_t* attr, int* robustness);
int pthread_attr_setschedpolicy(pthread_attr_t* attr, int policy);
int pthread_mutex_consistent(pthread_mutex_t* mutex);

int pthread_getaffinity_np(pthread_t thread, size_t size, cpu_set_t* set);
int pthread_setaffinity_np(pthread_t thread, size_t size, const cpu_set_t* set);
int pthread_getschedparam(pthread_t thread, int* policy, struct sched_param* param);
int pthread_setschedparam(pthread_t thread, int policy, const struct sched_param* param);

void RexSwitchRegisterCurrentThread(void);
void RexSwitchUnregisterCurrentThread(void);
RexSwitchHandle RexSwitchHandleFor(pthread_t thread);

int RexSwitchPauseThread(pthread_t thread);
int RexSwitchResumeThread(pthread_t thread);

#define REX_SWITCH_PRIO_AUDIO   0x2B
#define REX_SWITCH_PRIO_PRESENT 0x2C
#define REX_SWITCH_PRIO_GUEST   0x3B

uint32_t RexSwitchCurrentThreadId(void);

void RexSwitchSetCurrentThreadPriority(int priority);
bool RexSwitchSetCurrentThreadPriorityOk(int priority);
unsigned RexSwitchCurrentThreadCoreMask(void);
unsigned RexSwitchCurrentThreadHandle(void);
int RexSwitchCurrentThreadPriority(void);
bool RexSwitchSetThreadPriorityOf(unsigned handle, int priority);
bool RexSwitchSetCurrentThreadCores(int preferred, unsigned mask);

bool RexSwitchSetCurrentThreadCore(int core);

bool RexSwitchSetCurrentThreadMask(int preferred, unsigned long long mask);
bool RexSwitchSetThreadMaskOf(void* native_handle, int preferred, unsigned long long mask);

bool RexSwitchPinCurrentThreadToCore(int core);

bool RexSwitchUnpinCurrentThread(int core);

int RexSwitchCurrentCore(void);

int RexSwitchInitSystemCore(void);
unsigned RexSwitchProcessCoreMask(void);
int RexSwitchSystemCore(void);
int RexSwitchSystemCoreMode(void);
unsigned RexSwitchAppCoreMask(void);
bool RexSwitchMoveCurrentThreadToSystemCore(int priority);
bool RexSwitchSetCurrentThreadCoresWithSystem(int preferred, unsigned mask);
bool RexSwitchShareSystemCore(void);
bool RexSwitchShareSystemCoreOf(unsigned handle, unsigned mask);
void RexSwitchNoteSystemCoreThread(unsigned handle);
void RexSwitchForgetSystemCoreThread(unsigned handle);
unsigned RexSwitchSystemCoreThread(void);
int RexSwitchEnsureForwarderNpdm(void);
int RexSwitchApplyFourCoreMode(int on);
bool RexSwitchSystemCoreXma(void);
int RexSwitchSystemCoreMixerPriority(void);
void RexSwitchSystemCoreDescribe(char* out, size_t out_len);
int RexSwitchSystemCoreDutyCapPct(void);
void RexSwitchThrottleSystemCoreSlice(uint64_t active_ticks);
void RexSwitchSampleCoreIdle(void);
bool RexSwitchCoreIdleSample(int core, unsigned long long* idle_ticks, unsigned long long* at_ticks);

void RexSwitchDescribeThreadFailure(size_t stack_size, char* out, size_t out_len);

size_t RexSwitchReleaseSpareStacks(void);
void RexSwitchStackFigures(size_t* live, size_t* kept, size_t* kept_bytes);
uint64_t RexSwitchStacksTaken(void);
bool RexSwitchWaitIfEqual(volatile uint32_t* word, uint32_t value, int64_t ns);
void RexSwitchWakeAddress(volatile uint32_t* word, int32_t count);
int RexSwitchApplyNamedPriority(unsigned handle, const char* name);
unsigned RexSwitchNamedPrioritiesApplied(void);

#ifdef __cplusplus
}
#endif

#endif
