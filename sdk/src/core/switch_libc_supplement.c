#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <pwd.h>
#include <sys/types.h>
#include <unistd.h>

#include <switch.h>

#define REX_BANDS 64
static Mutex g_bands[REX_BANDS];

static Mutex* Band(int fd) {
    return &g_bands[(unsigned)fd % REX_BANDS];
}

ssize_t pread(int fd, void* buf, size_t nbytes, off_t offset) {
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    }
    Mutex* m = Band(fd);
    mutexLock(m);
    ssize_t r = -1;
    const off_t before = lseek(fd, 0, SEEK_CUR);
    if (before >= 0 && lseek(fd, offset, SEEK_SET) == offset) {
        r = read(fd, buf, nbytes);
        const int e = errno;
        lseek(fd, before, SEEK_SET);
        errno = e;
    }
    mutexUnlock(m);
    return r;
}

ssize_t pwrite(int fd, const void* buf, size_t nbytes, off_t offset) {
    if (offset < 0) {
        errno = EINVAL;
        return -1;
    }
    Mutex* m = Band(fd);
    mutexLock(m);
    ssize_t r = -1;
    const off_t before = lseek(fd, 0, SEEK_CUR);
    if (before >= 0 && lseek(fd, offset, SEEK_SET) == offset) {
        r = write(fd, buf, nbytes);
        const int e = errno;
        lseek(fd, before, SEEK_SET);
        errno = e;
    }
    mutexUnlock(m);
    return r;
}

uid_t getuid(void) {
    return 0;
}

int getpwuid_r(uid_t uid, struct passwd* pwd, char* buf, size_t buflen, struct passwd** result) {
    (void)uid;
    (void)pwd;
    (void)buf;
    (void)buflen;
    if (result) {
        *result = NULL;
    }
    return 0;
}

int creat(const char* path, mode_t mode) {
    return open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
}

void RexSwitchPerfSetThreadName(u32 handle, const char* name);

int pthread_setname_np(pthread_t thread, const char* name) {
    if (pthread_equal(thread, pthread_self()))
        RexSwitchPerfSetThreadName(threadGetCurHandle(), name);
    return 0;
}

#include <sys/reent.h>

int _getentropy_r(struct _reent* r, void* buf, size_t len) {
    if (len > 256) {
        r->_errno = EIO;
        return -1;
    }
    randomGet(buf, len);
    return 0;
}

time_t timegm(struct tm* tm) {
    long long year = (long long)tm->tm_year + 1900;
    long long month = tm->tm_mon;
    year += month / 12;
    month %= 12;
    if (month < 0) {
        month += 12;
        year -= 1;
    }
    const long long m = month + 1;
    const long long y = year - (m <= 2);
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const long long yoe = y - era * 400;
    const long long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + tm->tm_mday - 1;
    const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + (long long)tm->tm_hour * 3600 + (long long)tm->tm_min * 60 +
                    tm->tm_sec);
}

#include <assert.h>
#include <stdio.h>

const char* RexSwitchLogDir(void);

void __assert_func(const char* file, int line, const char* func, const char* expr) {
    static _Atomic int inside = 0;
    if (inside++ == 0) {
        char path[FS_MAX_PATH];
        snprintf(path, sizeof(path), "%srex_assert.log", RexSwitchLogDir());
        FILE* f = fopen(path, "a");
        if (f) {
            fprintf(f, "assertion failed: %s\n  at %s:%d (%s)\n", expr ? expr : "?",
                    file ? file : "?", line, func ? func : "?");
            fclose(f);
        }
    }
    diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_ShouldNotHappen));
}
