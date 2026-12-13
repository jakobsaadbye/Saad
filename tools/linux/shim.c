//////////////////////////////////////////////////////////////////////////////////////////
// Linux test harness: runs Win64-ABI code produced by the Saad backend on Linux.
//
// The program is written as an ELF object by 'saad build --elf' (or build/out.asm is assembled with
// 'nasm -felf64 --prefix ms_'), with every global/extern symbol prefixed with "ms_". This file provides those ms_ symbols as
// __attribute__((ms_abi)) wrappers around the real C functions, so gcc takes care of the
// Win64 calling convention at the boundary (shadow space, register usage, varargs).
//
// If a program uses a C function that is not wrapped here, linking fails with an undefined
// reference to ms_<name>. Add a wrapper below.
//////////////////////////////////////////////////////////////////////////////////////////
#define _GNU_SOURCE   // statx, of GetFileInformationByHandle
#define MS __attribute__((ms_abi))
#include <stdarg.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

// ---- printf family: walk the format and fetch each argument from the ms va_list ----
static int ms_vformat(char *out, size_t out_cap, FILE *f, const char *fmt, __builtin_ms_va_list ap) {
    char buf[4096]; size_t pos = 0; int total = 0;
    #define EMIT(s, n) do { if (f) fwrite(s, 1, n, f); else if (out) { size_t k = (n); if (pos + k >= out_cap) k = out_cap - pos - 1; memcpy(out + pos, s, k); pos += k; } total += (n); } while (0)
    for (const char *p = fmt; *p; ) {
        if (*p != '%') { const char *q = p; while (*q && *q != '%') q++; EMIT(p, (size_t)(q - p)); p = q; continue; }
        if (p[1] == '%') { EMIT("%", 1); p += 2; continue; }
        char spec[64]; int n = 0; spec[n++] = *p++;
        while (*p && strchr("-+ #0123456789.*", *p) && n < 40) {
            if (*p == '*') { int w = (int) __builtin_va_arg(ap, long long); n += snprintf(spec + n, 12, "%d", w); p++; }
            else spec[n++] = *p++;
        }
        while (*p && strchr("hlLqjzt", *p)) p++;          // drop length modifiers, we re-add our own
        char conv = *p ? *p++ : 0; int len;
        if (strchr("fFeEgGaA", conv)) { spec[n++] = conv; spec[n] = 0; double d = __builtin_va_arg(ap, double); len = snprintf(buf, sizeof buf, spec, d); }
        else if (strchr("diuxXo", conv)) { spec[n++] = 'l'; spec[n++] = 'l'; spec[n++] = conv; spec[n] = 0; long long v = __builtin_va_arg(ap, long long); len = snprintf(buf, sizeof buf, spec, v); }
        else if (conv == 'c') { spec[n++] = 'c'; spec[n] = 0; long long v = __builtin_va_arg(ap, long long); len = snprintf(buf, sizeof buf, spec, (int)v); }
        else if (conv == 's') {
            spec[n++] = 's'; spec[n] = 0; char *s = __builtin_va_arg(ap, char *);
            len = snprintf(buf, sizeof buf, spec, s);
            if (len >= (int) sizeof buf) { // Longer than buf, e.g a whole file
                char *big = malloc((size_t) len + 1);
                snprintf(big, (size_t) len + 1, spec, s);
                EMIT(big, (size_t) len);
                free(big);
                continue;
            }
        }
        else if (conv == 'p') { void *v = __builtin_va_arg(ap, void *); len = snprintf(buf, sizeof buf, "%016llX", (unsigned long long)(uintptr_t) v); } // Like msvcrt
        else { len = 0; }
        EMIT(buf, (size_t)len);
    }
    if (out) out[pos] = 0;
    return total;
}
MS int ms_printf(const char *fmt, ...) { __builtin_ms_va_list ap; __builtin_ms_va_start(ap, fmt); int r = ms_vformat(NULL, 0, stdout, fmt, ap); __builtin_ms_va_end(ap); fflush(stdout); return r; }
MS int ms_sprintf(char *out, const char *fmt, ...) { __builtin_ms_va_list ap; __builtin_ms_va_start(ap, fmt); int r = ms_vformat(out, 1 << 30, NULL, fmt, ap); __builtin_ms_va_end(ap); return r; }

// ---- libc ----
MS void *ms_malloc(int64_t n) { return malloc(n); }
MS void *ms_calloc(int64_t a, int64_t b) { return calloc(a, b); }
MS void *ms_realloc(void *p, int64_t n) { return realloc(p, n); }
MS void  ms_free(void *p) { free(p); }
MS void *ms_memset(void *d, int v, int64_t n) { return memset(d, v, n); }
MS void *ms_memcpy(void *d, const void *s, int64_t n) { return memcpy(d, s, n); }
MS int64_t ms_strlen(const char *s) { return (int64_t) strlen(s); }
MS void  ms_exit(int c) { fflush(stdout); exit(c); }
MS void  ms_ExitProcess(unsigned c) { fflush(stdout); exit((int)c); }
MS int   ms_abs(int x) { return abs(x); }

// ---- stdio, stdlib and string.h used by std/c ----
MS int     ms_puts(const char *s) { int r = puts(s); fflush(stdout); return r; }
MS FILE   *ms_fopen(const char *p, const char *m) { return fopen(p, m); }
MS int     ms_fclose(FILE *f) { return fclose(f); }
MS int64_t ms_fread(void *b, int64_t s, int64_t c, FILE *f) { return (int64_t) fread(b, s, c, f); }
MS int64_t ms_fwrite(const void *b, int64_t s, int64_t c, FILE *f) { return (int64_t) fwrite(b, s, c, f); }
MS int     ms_fflush(FILE *f) { return fflush(f); }
MS int     ms_fseek(FILE *f, int32_t o, int w) { return fseek(f, o, w); }
MS int32_t ms_ftell(FILE *f) { return (int32_t) ftell(f); }
MS int     ms_remove(const char *p) { return remove(p); }
MS int     ms_rename(const char *a, const char *b) { return rename(a, b); }
MS char   *ms_getenv(const char *n) { return getenv(n); }
// _putenv("NAME=value") of Windows, where an empty value removes the variable
MS int     ms__putenv(const char *a) {
    const char *eq = strchr(a, '=');
    if (!eq || eq == a) return -1;
    char name[1024];
    size_t n = (size_t) (eq - a);
    if (n >= sizeof(name)) return -1;
    memcpy(name, a, n);
    name[n] = 0;
    return eq[1] ? setenv(name, eq + 1, 1) : unsetenv(name);
}
MS double  ms_strtod(const char *s, char **e) { return strtod(s, e); }
MS int     ms_system(const char *c) { fflush(stdout); return system(c); }
MS int     ms_memcmp(const void *a, const void *b, int64_t n) { return memcmp(a, b, n); }

// ---- kernel32 functions used by std/os/windows.sd and std/time.sd ----
#include <time.h>
#include <unistd.h>
MS void ms_Sleep(uint32_t ms) { usleep((useconds_t) ms * 1000); }
#include <sys/stat.h>
#include <errno.h>
static uint32_t last_error;
MS int ms_CreateDirectoryA(const char *path, void *security) { (void) security; int ok = mkdir(path, 0777) == 0; last_error = ok ? 0 : (errno == EEXIST ? 183 : (uint32_t) errno); return ok; }
MS uint32_t ms_GetLastError(void) { return last_error; }

// FindFirstFileA and FindNextFileA with opendir and readdir. The pattern is "folder/*" or "folder\\*"
#include <dirent.h>
typedef struct { uint32_t attributes; uint32_t times[6]; uint32_t size_high, size_low, reserved0, reserved1; char name[260]; char alternate[14]; } MsFindData;
typedef struct { DIR *dir; char folder[4096]; } MsFind;
static int ms_find_fill(MsFind *find, MsFindData *data) {
    struct dirent *entry = readdir(find->dir);
    if (!entry) return 0;
    memset(data, 0, sizeof *data);
    snprintf(data->name, sizeof data->name, "%s", entry->d_name);
    char path[8192];
    snprintf(path, sizeof path, "%s/%s", find->folder, entry->d_name);
    struct stat info;
    data->attributes = stat(path, &info) == 0 && S_ISDIR(info.st_mode) ? 0x10 : 0x80;
    return 1;
}
MS void *ms_FindFirstFileA(const char *pattern, MsFindData *data) {
    MsFind *find = calloc(1, sizeof *find);
    snprintf(find->folder, sizeof find->folder, "%s", pattern);
    size_t n = strlen(find->folder);
    if (n >= 2 && find->folder[n - 1] == '*' && (find->folder[n - 2] == '/' || find->folder[n - 2] == '\\')) find->folder[n - 2] = 0;
    find->dir = opendir(find->folder[0] ? find->folder : "/");
    if (!find->dir || !ms_find_fill(find, data)) {
        if (find->dir) closedir(find->dir);
        free(find);
        last_error = 2;
        return (void *) -1;
    }
    return find;
}
MS int ms_FindNextFileA(void *handle, MsFindData *data) { return ms_find_fill(handle, data); }
MS int ms_FindClose(void *handle) { MsFind *find = handle; closedir(find->dir); free(find); return 1; }
MS uint32_t ms_GetFileAttributesA(const char *path) {
    struct stat info;
    if (stat(path, &info) != 0) return 0xFFFFFFFF;
    return S_ISDIR(info.st_mode) ? 0x10 : 0x80;
}

#include <fcntl.h>
// CreateFileA and GetFileInformationByHandle, for os.getFileInfo. The handle keeps the path, and the information comes from
// lstat (the link itself, like FILE_FLAG_OPEN_REPARSE_POINT) and statx for the time it was made
typedef struct { uint32_t attributes; uint32_t creation[2], access[2], write[2]; uint32_t volume_serial, size_high, size_low, links, index_high, index_low; } MsFileInformation;
typedef struct { uint32_t magic; char path[4096]; } MsFileHandle;
#define MS_FILE_HANDLE_MAGIC 0x46494c45
static void ms_filetime(int64_t seconds, int64_t nanoseconds, uint32_t *ft) {
    uint64_t v = (uint64_t)(seconds + 11644473600LL) * 10000000ULL + (uint64_t) nanoseconds / 100;
    ft[0] = (uint32_t) v; ft[1] = (uint32_t)(v >> 32);
}
MS void *ms_CreateFileA(const char *path, uint32_t access, uint32_t share, void *security, uint32_t disposition, uint32_t flags, void *template_file) {
    (void) access; (void) share; (void) security; (void) disposition; (void) flags; (void) template_file;
    struct stat info;
    if (lstat(path, &info) != 0) { last_error = 2; return (void *) -1; }
    MsFileHandle *handle = calloc(1, sizeof *handle);
    handle->magic = MS_FILE_HANDLE_MAGIC;
    snprintf(handle->path, sizeof handle->path, "%s", path);
    return handle;
}
MS int ms_GetFileInformationByHandle(void *h, MsFileInformation *data) {
    MsFileHandle *handle = h;
    struct stat info;
    if (handle == NULL || handle->magic != MS_FILE_HANDLE_MAGIC || lstat(handle->path, &info) != 0) { last_error = 6; return 0; }
    memset(data, 0, sizeof *data);
    uint32_t a = 0;
    if (S_ISDIR(info.st_mode)) a |= 0x10;
    if (S_ISLNK(info.st_mode)) a |= 0x400;
    if (S_ISCHR(info.st_mode) || S_ISBLK(info.st_mode)) a |= 0x40;
    if ((info.st_mode & 0222) == 0) a |= 0x1;
    const char *name = strrchr(handle->path, '/');
    name = name ? name + 1 : handle->path;
    if (name[0] == '.' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0) a |= 0x2;
    if (a == 0) a = 0x80;   // FILE_ATTRIBUTE_NORMAL: none of the others
    data->attributes = a;
    int64_t born_seconds = info.st_ctim.tv_sec, born_nanoseconds = info.st_ctim.tv_nsec;
    struct statx extended;
    if (statx(AT_FDCWD, handle->path, AT_SYMLINK_NOFOLLOW, STATX_BTIME, &extended) == 0 && (extended.stx_mask & STATX_BTIME)) {
        born_seconds = extended.stx_btime.tv_sec; born_nanoseconds = extended.stx_btime.tv_nsec;
    }
    ms_filetime(born_seconds, born_nanoseconds, data->creation);
    ms_filetime(info.st_atim.tv_sec, info.st_atim.tv_nsec, data->access);
    ms_filetime(info.st_mtim.tv_sec, info.st_mtim.tv_nsec, data->write);
    data->volume_serial = (uint32_t) info.st_dev;
    uint64_t size = (uint64_t) info.st_size;
    data->size_high = (uint32_t)(size >> 32); data->size_low = (uint32_t) size;
    data->links = (uint32_t) info.st_nlink;
    data->index_high = (uint32_t)((uint64_t) info.st_ino >> 32); data->index_low = (uint32_t) info.st_ino;
    return 1;
}
MS int ms_CloseHandle(void *h) {
    MsFileHandle *handle = h;
    if (handle == NULL || handle->magic != MS_FILE_HANDLE_MAGIC) return 0;
    handle->magic = 0;
    free(handle);
    return 1;
}
MS int ms_RemoveDirectoryA(const char *path) {
    int ok = rmdir(path) == 0;
    last_error = ok ? 0 : (errno == ENOTEMPTY || errno == EEXIST ? 145 : errno == ENOENT ? 2 : (uint32_t) errno);
    return ok;
}
#include <fcntl.h>
MS int ms_CopyFileA(const char *from, const char *to, int fail_if_exists) {
    int in = open(from, O_RDONLY);
    if (in < 0) { last_error = 2; return 0; }
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | (fail_if_exists ? O_EXCL : 0), 0666);
    if (out < 0) { last_error = errno == EEXIST ? 80 : 5; close(in); return 0; }
    char buffer[65536]; ssize_t n; int ok = 1;
    while ((n = read(in, buffer, sizeof buffer)) > 0) { if (write(out, buffer, (size_t) n) != n) { ok = 0; break; } }
    if (n < 0) ok = 0;
    close(in); close(out);
    last_error = ok ? 0 : 5;
    return ok;
}
// The process: the folder it is in, the program, the folder for temporary files and the processors
static uint32_t ms_give_text(const char *text, uint32_t size, char *buffer) {
    uint32_t n = (uint32_t) strlen(text);
    if (buffer == NULL || size < n + 1) return n + 1;
    memcpy(buffer, text, n + 1);
    return n;
}
MS uint32_t ms_GetCurrentDirectoryA(uint32_t size, char *buffer) {
    char path[4096];
    if (!getcwd(path, sizeof path)) return 0;
    return ms_give_text(path, size, buffer);
}
MS int ms_SetCurrentDirectoryA(const char *path) { int ok = chdir(path) == 0; last_error = ok ? 0 : 2; return ok; }
MS uint32_t ms_GetTempPathA(uint32_t size, char *buffer) {
    const char *dir = getenv("TMPDIR");
    char path[4096];
    snprintf(path, sizeof path, "%s/", dir && dir[0] ? dir : "/tmp");
    return ms_give_text(path, size, buffer);
}
MS uint32_t ms_GetModuleFileNameA(void *module, char *buffer, uint32_t size) {
    (void) module;
    char path[4096];
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n < 0) return 0;
    path[n] = 0;
    if ((uint32_t) n + 1 > size) { if (size > 0) { memcpy(buffer, path, size - 1); buffer[size - 1] = 0; } return size; }
    memcpy(buffer, path, (size_t) n + 1);
    return (uint32_t) n;
}
MS uint32_t ms_GetActiveProcessorCount(uint16_t group) { (void) group; long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (uint32_t) n : 1; }

// BCryptGenRandom with getrandom
#include <sys/random.h>
MS int32_t ms_BCryptGenRandom(void *algorithm, uint8_t *buffer, uint32_t count, uint32_t flags) {
    (void) algorithm; (void) flags;
    uint32_t done = 0;
    while (done < count) {
        ssize_t n = getrandom(buffer + done, count - done, 0);
        if (n <= 0) { if (errno == EINTR) continue; return -1; }
        done += (uint32_t) n;
    }
    return 0;
}
MS int  ms_QueryPerformanceCounter(int64_t *c) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); *c = (int64_t) t.tv_sec * 1000000000 + t.tv_nsec; return 1; }
MS int  ms_QueryPerformanceFrequency(int64_t *f) { *f = 1000000000; return 1; }
MS void ms_GetSystemTimeAsFileTime(uint64_t *ft) { struct timespec t; clock_gettime(CLOCK_REALTIME, &t); *ft = ((uint64_t) t.tv_sec + 11644473600ULL) * 10000000ULL + (uint64_t) t.tv_nsec / 100; }
// The bias of the zone of the computer in minutes west of UTC, as TIME_ZONE_INFORMATION's first field, with its
// daylight saving in it: TIME_ZONE_ID_UNKNOWN, so the other fields, which stay 0, don't count
MS uint32_t ms_GetTimeZoneInformation(int32_t *info) { time_t now = time(NULL); struct tm local; localtime_r(&now, &local); memset(info, 0, 172); info[0] = (int32_t) (-local.tm_gmtoff / 60); return 0; }
#define F1(name) MS double ms_##name(double x) { return name(x); } MS float ms_##name##f(float x) { return name##f(x); }
F1(ceil) F1(floor) F1(fabs) F1(round) F1(trunc) F1(rint) F1(nearbyint)
F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F1(sinh) F1(cosh) F1(tanh) F1(sqrt) F1(exp) F1(log) F1(log10)
MS double ms_atan2(double y, double x) { return atan2(y, x); } MS float ms_atan2f(float y, float x) { return atan2f(y, x); }
MS double ms_pow(double x, double y) { return pow(x, y); }     MS float ms_powf(float x, float y) { return powf(x, y); }
F1(asinh) F1(acosh) F1(atanh) F1(cbrt) F1(exp2) F1(expm1) F1(log2) F1(log1p) F1(logb) F1(erf) F1(erfc) F1(tgamma) F1(lgamma)
#define F2(name) MS double ms_##name(double x, double y) { return name(x, y); } MS float ms_##name##f(float x, float y) { return name##f(x, y); }
F2(fmod) F2(remainder) F2(fmin) F2(fmax) F2(fdim) F2(copysign) F2(nextafter)
MS double ms_hypot(double x, double y) { return hypot(x, y); }
MS double ms_fma(double x, double y, double z) { return fma(x, y, z); } MS float ms_fmaf(float x, float y, float z) { return fmaf(x, y, z); }
MS double ms_ldexp(double x, int e) { return ldexp(x, e); }   MS double ms_frexp(double x, int *e) { return frexp(x, e); }
MS double ms_modf(double x, double *i) { return modf(x, i); } MS float ms_modff(float x, float *i) { return modff(x, i); }
MS double ms_scalbn(double x, int e) { return scalbn(x, e); } MS float ms_scalbnf(float x, int e) { return scalbnf(x, e); }
MS int ms_ilogb(double x) { return ilogb(x); }                MS int ms_ilogbf(float x) { return ilogbf(x); }
MS long ms_lround(double x) { return lround(x); }
MS long long ms_llround(double x) { return llround(x); }

// Standard handles are the file descriptor + 1, so stdin isn't NULL
#include <sys/ioctl.h>
#include <sys/wait.h>
static int fd_of(void *h) { return (int)(intptr_t) h - 1; }
MS void *ms_GetStdHandle(uint32_t n) { int fd = n == (uint32_t)-10 ? 0 : n == (uint32_t)-11 ? 1 : 2; return (void *)(intptr_t)(fd + 1); }
MS int ms_ReadFile(void *h, void *b, uint32_t n, uint32_t *got, void *o) { ssize_t r = read(fd_of(h), b, n); *got = r > 0 ? (uint32_t) r : 0; return r >= 0; }
MS int ms_WriteFile(void *h, const void *b, uint32_t n, uint32_t *put, void *o) { fflush(stdout); ssize_t r = write(fd_of(h), b, n); *put = r > 0 ? (uint32_t) r : 0; return r >= 0; }
MS int ms_PeekNamedPipe(void *h, void *b, uint32_t size, uint32_t *got, uint32_t *avail, uint32_t *left) {
    int n = 0; if (ioctl(fd_of(h), FIONREAD, &n) < 0) return 0; if (avail) *avail = (uint32_t) n; return 1;
}
// cmd.exe /c removes the outer quotes of a command that starts with a quote, which std/os does on purpose
MS FILE *ms__popen(const char *command, const char *mode) {
    size_t n = strlen(command); char *c = strdup(command);
    if (n >= 2 && c[0] == '"' && c[n - 1] == '"') { memmove(c, c + 1, n - 2); c[n - 2] = 0; }
    fflush(stdout); FILE *f = popen(c, mode[0] == 'w' ? "w" : "r"); free(c); return f;
}
MS int ms__pclose(FILE *f) { int s = pclose(f); return WIFEXITED(s) ? WEXITSTATUS(s) : -1; }
static int saved_argc; static char **saved_argv;
extern char **environ;
MS int ms___getmainargs(int *argc, char ***argv, char ***env, int wild, void *info) { *argc = saved_argc; *argv = saved_argv; *env = environ; return 0; }

// ---- entry ----
MS int ms_main(void);
int main(int argc, char **argv) { saved_argc = argc; saved_argv = argv; int r = ms_main(); fflush(stdout); return r; }

// ---- Threads (std/thread and the @threadLocal globals of std/prelude/errors.sd) ----
// A function of the program has the Win64 ABI, so the functions that pthread calls back go through a wrapper
#include <pthread.h>
#include <sched.h>

typedef void (MS *ms_callback)(void *);

static ms_callback key_destructor; // Of the key that the program makes. It makes one, for the @threadLocal globals
static void call_key_destructor(void *value) { if (key_destructor) key_destructor(value); }
MS int   ms_pthread_key_create(uint32_t *key, ms_callback destructor) { pthread_key_t k; key_destructor = destructor; int r = pthread_key_create(&k, destructor ? call_key_destructor : NULL); *key = (uint32_t)k; return r; }
MS void *ms_pthread_getspecific(uint32_t key) { return pthread_getspecific((pthread_key_t)key); }
MS int   ms_pthread_setspecific(uint32_t key, void *value) { return pthread_setspecific((pthread_key_t)key, value); }

typedef struct ThreadStart { ms_callback function; void *argument; } ThreadStart;
static void *start_thread(void *data) { ThreadStart start = *(ThreadStart *)data; free(data); start.function(start.argument); return NULL; }
MS int ms_pthread_create(uint64_t *thread, void *attributes, ms_callback function, void *argument) {
    ThreadStart *start = malloc(sizeof(ThreadStart));
    start->function = function;
    start->argument = argument;
    pthread_t t;
    int r = pthread_create(&t, (pthread_attr_t *)attributes, start_thread, start);
    *thread = (uint64_t)t;
    return r;
}
MS int ms_pthread_join(uint64_t thread, void **result) { return pthread_join((pthread_t)thread, result); }
MS int ms_pthread_detach(uint64_t thread) { return pthread_detach((pthread_t)thread); }
MS uint64_t ms_pthread_self(void) { return (uint64_t)pthread_self(); }
MS int ms_pthread_mutex_init(pthread_mutex_t *m, void *attributes) { return pthread_mutex_init(m, (pthread_mutexattr_t *)attributes); }
MS int ms_pthread_mutex_lock(pthread_mutex_t *m) { return pthread_mutex_lock(m); }
MS int ms_pthread_mutex_unlock(pthread_mutex_t *m) { return pthread_mutex_unlock(m); }
MS int ms_pthread_mutex_destroy(pthread_mutex_t *m) { return pthread_mutex_destroy(m); }
#include <sys/mman.h>
MS void *ms_mmap(void *address, size_t size, int protect, int flags, int fd, long long offset) { return mmap(address, size, protect, flags, fd, (off_t)offset); }
MS int ms_mprotect(void *address, size_t size, int protect) { return mprotect(address, size, protect); }
MS int ms_madvise(void *address, size_t size, int advice) { return madvise(address, size, advice); }
MS int ms_pthread_cond_init(pthread_cond_t *c, void *attributes) { return pthread_cond_init(c, (pthread_condattr_t *)attributes); }
MS int ms_pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m) { return pthread_cond_wait(c, m); }
MS int ms_pthread_cond_signal(pthread_cond_t *c) { return pthread_cond_signal(c); }
MS int ms_pthread_cond_broadcast(pthread_cond_t *c) { return pthread_cond_broadcast(c); }
MS int ms_pthread_cond_destroy(pthread_cond_t *c) { return pthread_cond_destroy(c); }
MS int ms_sched_yield(void) { return sched_yield(); }
MS int ms_usleep(uint32_t microseconds) { return usleep(microseconds); }
MS long ms_sysconf(int name) { return sysconf(name); }

// ---- Sockets (std/net) ----
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>

MS int     ms_socket(int domain, int type, int protocol) { return socket(domain, type, protocol); }
MS int     ms_bind(int s, const struct sockaddr *address, uint32_t length) { return bind(s, address, length); }
MS int     ms_listen(int s, int backlog) { return listen(s, backlog); }
MS int     ms_accept(int s, struct sockaddr *address, uint32_t *length) { return accept(s, address, (socklen_t *)length); }
MS int     ms_connect(int s, const struct sockaddr *address, uint32_t length) { return connect(s, address, length); }
MS int64_t ms_recv(int s, void *buffer, uint64_t length, int flags) { return recv(s, buffer, length, flags); }
MS int64_t ms_send(int s, const void *buffer, uint64_t length, int flags) { return send(s, buffer, length, flags); }
MS int     ms_close(int s) { return close(s); }
MS int     ms_shutdown(int s, int how) { return shutdown(s, how); }
MS int     ms_setsockopt(int s, int level, int name, const void *value, uint32_t length) { return setsockopt(s, level, name, value, length); }
MS int     ms_getsockname(int s, struct sockaddr *address, uint32_t *length) { return getsockname(s, address, (socklen_t *)length); }
MS int     ms_getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result) { return getaddrinfo(node, service, hints, result); }
MS void    ms_freeaddrinfo(struct addrinfo *info) { freeaddrinfo(info); }
MS const char *ms_gai_strerror(int code) { return gai_strerror(code); }
MS int    *ms___errno_location(void) { return __errno_location(); }
MS char   *ms_strerror(int code) { return strerror(code); }

// ---- poll (std/net Poll) ----
#include <poll.h>
MS int ms_poll(struct pollfd *fds, uint64_t count, int milliseconds) { return poll(fds, (nfds_t)count, milliseconds); }

// ---- epoll (std/net Poller). struct epoll_event is packed on x86-64, Saad's EpollEvent isn't: they are converted ----
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
typedef struct { uint32_t events; uint32_t pad; uint64_t data; } SaadEpollEvent;
MS int ms_epoll_create1(int flags) { return epoll_create1(flags); }
MS int ms_epoll_ctl(int ep, int op, int fd, SaadEpollEvent *e) {
    struct epoll_event k = {0};
    if (e) { k.events = e->events; k.data.u64 = e->data; }
    return epoll_ctl(ep, op, fd, &k);
}
MS int ms_epoll_wait(int ep, SaadEpollEvent *out, int count, int milliseconds) {
    struct epoll_event k[512];
    if (count > 512) count = 512;
    int n = epoll_wait(ep, k, count, milliseconds);
    for (int i = 0; i < n; i++) { out[i].events = k[i].events; out[i].pad = 0; out[i].data = k[i].data.u64; }
    return n;
}
MS int ms_accept4(int s, struct sockaddr *address, uint32_t *length, int flags) { return accept4(s, address, (socklen_t *)length, flags); }
MS int ms_ioctl(int fd, uint64_t request, int *argument) { return ioctl(fd, request, argument); }
MS int ms_getrlimit(int resource, struct rlimit *limit) { return getrlimit(resource, limit); }
MS int ms_setrlimit(int resource, const struct rlimit *limit) { return setrlimit(resource, limit); }
