#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include <switch.h>

extern int __system_argc;
extern char** __system_argv;

static char g_rex_log_dir[FS_MAX_PATH] = "sdmc:/switch/";

const char* RexSwitchLogDir(void) {
    return g_rex_log_dir;
}

static void RexSwitchInitLogDir(void) {
    if (__system_argc < 1 || !__system_argv || !__system_argv[0]) {
        return;
    }
    const char* nro = __system_argv[0];
    const char* bar = strrchr(nro, '/');
    if (!bar) {
        return;
    }
    const char* vulkan_device = strchr(nro, ':') ? "" : "sdmc:";
    char dir[FS_MAX_PATH];
    int n = snprintf(dir, sizeof(dir), "%s%.*slogs", vulkan_device, (int)(bar - nro + 1), nro);
    if (n <= 0 || (size_t)n + sizeof("/rex/") > sizeof(dir)) {
        return;
    }
    mkdir(dir, 0777);
    strcat(dir, "/rex");
    mkdir(dir, 0777);
    struct stat st;
    if (stat(dir, &st) == 0 && S_ISDIR(st.st_mode)) {
        strcat(dir, "/");
        strcpy(g_rex_log_dir, dir);
    }
}

void RexSwitchCrashLog(const char* reason, const ThreadExceptionDump* ctx, u64 stack, u64 pc);

__attribute__((weak)) const char* RexAppBuildStamp(void) {
    return "unknown build";
}

static void RexKeepPreviousLog(const char* name) {
    char path[FS_MAX_PATH], prev[FS_MAX_PATH];
    snprintf(path, sizeof(path), "%s%s.log", g_rex_log_dir, name);
    snprintf(prev, sizeof(prev), "%s%s.prev.log", g_rex_log_dir, name);
    remove(prev);
    if (rename(path, prev) != 0) {
        remove(path);
    }
}

void abort(void) {
    RexSwitchCrashLog("abort()", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 101));
}

static void RexSwitchExitHook(void) {
    RexSwitchCrashLog("exit() outside an orderly shutdown", NULL, (u64)__builtin_frame_address(0),
                      (u64)__builtin_return_address(0));
    diagAbortWithResult(MAKERESULT(Module_Libnx, 103));
}

#define REX_STDERR_KEEP 8192
static char g_rex_stderr_keep[REX_STDERR_KEEP];
static size_t g_rex_stderr_kept;
static volatile int g_rex_stderr_to_file;
static int g_rex_stderr_fd = -1;
static int g_rex_stderr_failed;

#ifndef REX_STDERR_OWN_LOCK
#define REX_STDERR_OWN_LOCK 1
#endif
#if REX_STDERR_OWN_LOCK
static RMutex g_rex_stderr_lock;
#define REX_STDERR_LOCK() rmutexLock(&g_rex_stderr_lock)
#define REX_STDERR_UNLOCK() rmutexUnlock(&g_rex_stderr_lock)
#else
#define REX_STDERR_LOCK() ((void)0)
#define REX_STDERR_UNLOCK() ((void)0)
#endif

static int RexStderrFile(void) {
    if (g_rex_stderr_fd < 0 && !g_rex_stderr_failed) {
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%srex_stderr.log", g_rex_log_dir);
        RexKeepPreviousLog("rex_stderr");
        g_rex_stderr_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (g_rex_stderr_fd < 0) {
            g_rex_stderr_failed = 1;
        } else {
            const char* stamp = RexAppBuildStamp();
            write(g_rex_stderr_fd, stamp, strlen(stamp));
            write(g_rex_stderr_fd, "\n", 1);
        }
    }
    return g_rex_stderr_fd;
}

static void RexStderrKeep(const char* ptr, size_t len) {
    if (g_rex_stderr_kept > REX_STDERR_KEEP) g_rex_stderr_kept = REX_STDERR_KEEP;
    if (len >= REX_STDERR_KEEP) {
        memcpy(g_rex_stderr_keep, ptr + len - REX_STDERR_KEEP, REX_STDERR_KEEP);
        g_rex_stderr_kept = REX_STDERR_KEEP;
        return;
    }
    if (g_rex_stderr_kept + len > REX_STDERR_KEEP) {
        const size_t drop = g_rex_stderr_kept + len - REX_STDERR_KEEP;
        memmove(g_rex_stderr_keep, g_rex_stderr_keep + drop, g_rex_stderr_kept - drop);
        g_rex_stderr_kept -= drop;
    }
    memcpy(g_rex_stderr_keep + g_rex_stderr_kept, ptr, len);
    g_rex_stderr_kept += len;
}

static ssize_t RexStderrWrite(struct _reent* r, void* fd, const char* ptr, size_t len) {
    (void)r;
    (void)fd;
    REX_STDERR_LOCK();
    if (!g_rex_stderr_to_file) {
        RexStderrKeep(ptr, len);
        REX_STDERR_UNLOCK();
        return (ssize_t)len;
    }
    const int file = RexStderrFile();
    const ssize_t written = file < 0 ? (ssize_t)len : write(file, ptr, len);
    REX_STDERR_UNLOCK();
    return written;
}

void RexSwitchStderrToFile(int on) {
    if (!on || g_rex_stderr_to_file) return;
#if REX_STDERR_OWN_LOCK
    REX_STDERR_LOCK();
    if (g_rex_stderr_to_file) {
        REX_STDERR_UNLOCK();
        return;
    }
#else
    flockfile(stderr);
#endif
    g_rex_stderr_to_file = 1;
    const int file = RexStderrFile();
    if (file >= 0 && g_rex_stderr_kept) write(file, g_rex_stderr_keep, g_rex_stderr_kept);
    g_rex_stderr_kept = 0;
#if REX_STDERR_OWN_LOCK
    REX_STDERR_UNLOCK();
#else
    funlockfile(stderr);
#endif
}

const char* RexSwitchStderrRecent(size_t* len) {
    *len = g_rex_stderr_to_file ? 0 : g_rex_stderr_kept;
    return *len ? g_rex_stderr_keep : NULL;
}

static int RexStderrOpen(struct _reent* r, void* file, const char* path, int flags, int mode) {
    (void)r;
    (void)file;
    (void)path;
    (void)flags;
    (void)mode;
    return 0;
}

static int RexStderrClose(struct _reent* r, void* fd) {
    (void)r;
    (void)fd;
    return 0;
}

static const devoptab_t g_rex_stderr_device = {
    .name = "rexstderr",
    .structSize = sizeof(int),
    .open_r = RexStderrOpen,
    .close_r = RexStderrClose,
    .write_r = RexStderrWrite,
};

__attribute__((constructor(101)))
static void RexSwitchCrashHooksInit(void) {
    RexSwitchInitLogDir();
    if (AddDevice(&g_rex_stderr_device) >= 0 && freopen("rexstderr:/", "w", stderr)) {
        setvbuf(stderr, NULL, _IONBF, 0);
    } else {
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%srex_stderr.log", g_rex_log_dir);
        RexKeepPreviousLog("rex_stderr");
        if (freopen(path, "w", stderr)) {
            setvbuf(stderr, NULL, _IONBF, 0);
            fprintf(stderr, "%s\n", RexAppBuildStamp());
        }
    }
    atexit(RexSwitchExitHook);
}
