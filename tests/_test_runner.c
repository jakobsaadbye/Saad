// Runs the tests, on as many threads as the computer has cores (or --threads N):
//
//   tests/*.sd, tests/std/*.sd, tests/backend/*.sd   must compile and run with exit code 0
//   tests/should_fail/*.sd                          must be rejected by the compiler. A line '// expect-error: text'
//                                                  is text the error must have, and '// check-only' means only
//                                                  'saad check' finds the error (a build only reads the files it uses)
//
// Every test is a process of its own: 'saad build' writes the program to build/tests/<test>/, so tests that build at
// the same time don't write over each other, and then it runs, in the folder of the repository. The results are
// printed in the order of the tests, as soon as the one that is next is done, and at the end how it went and how long
// it took. runtests.ps1 builds the compiler and this, and runs it on Windows. It builds on Linux too, where the programs
// are built with --elf and run with tools/linux/run.sh (tools/linux/runtests.sh runs every test there)
//
//   build/run_tests.exe [--threads N] [filter]     only the tests whose path has the filter in it, e.g cli

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dirent.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#define popen  _popen
#define pclose _pclose
#define SAAD     "bin\\saad.exe"
#define PROGRAM  "program.exe"
#else
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
#define SAAD     "bin/saad"
#define PROGRAM  "program.o"
#endif

#define COLOR_RED   "\x1b[31m"
#define COLOR_GREEN "\x1b[32m"
#define COLOR_DIM   "\x1b[90m"
#define COLOR_RESET "\x1b[0m"

#define DETAIL_LINES 4      // Lines of the output of a test that failed, to see why

typedef enum { TEST_RUN, TEST_SHOULD_FAIL } TestKind;

typedef struct {
    char     path[512];
    TestKind kind;
    // The result, when done
    bool     done;
    bool     ok;
    char    *verdict;       // Why it failed, e.g "exit code 1". NULL when it passed
    char    *details;       // Lines that say why it failed, or NULL
} Test;

static Test *tests;
static int   test_count;
static int   next_test;     // The next test a worker takes

#ifdef _WIN32
static CRITICAL_SECTION lock;
static void lock_init(void)   { InitializeCriticalSection(&lock); }
static void lock_take(void)   { EnterCriticalSection(&lock); }
static void lock_give(void)   { LeaveCriticalSection(&lock); }
static void sleep_ms(int ms)  { Sleep(ms); }
static int  cores(void)       { SYSTEM_INFO info; GetSystemInfo(&info); return (int)info.dwNumberOfProcessors; }
static double now(void) {
    LARGE_INTEGER count, frequency;
    QueryPerformanceCounter(&count);
    QueryPerformanceFrequency(&frequency);
    return (double)count.QuadPart / (double)frequency.QuadPart;
}
static void make_folder(const char *path) { _mkdir(path); }
#else
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static void lock_init(void)   {}
static void lock_take(void)   { pthread_mutex_lock(&lock); }
static void lock_give(void)   { pthread_mutex_unlock(&lock); }
static void sleep_ms(int ms)  { usleep(ms * 1000); }
static int  cores(void)       { long n = sysconf(_SC_NPROCESSORS_ONLN); return n > 0 ? (int)n : 1; }
static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static void make_folder(const char *path) { mkdir(path, 0755); }
#endif

static char *copy_text(const char *text) {
    size_t n = strlen(text);
    char *copy = malloc(n + 1);
    memcpy(copy, text, n + 1);
    return copy;
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *text = malloc(size + 1);
    size_t got = fread(text, 1, size, f);
    text[got] = '\0';
    fclose(f);
    return text;
}

// The text without the colors of the terminal, e.g \x1b[31m
static void strip_colors(char *text) {
    int j = 0;
    for (int i = 0; text[i]; i++) {
        if (text[i] == '\x1b' && text[i + 1] == '[') {
            i += 2;
            while (text[i] && text[i] != 'm') i++;
            if (!text[i]) break;
            continue;
        }
        text[j++] = text[i];
    }
    text[j] = '\0';
}

// Runs a command and gives what it wrote to its output and its errors, and its exit code. A crash is a code above 255
// on Windows (e.g 0xC0000005), and 128 + the signal on Linux
static char *run_command(const char *command, int *exit_code) {
    char full[4096];
#ifdef _WIN32
    // cmd.exe takes away the first and the last quote of a command that starts with one, so it is all in quotes too
    snprintf(full, sizeof(full), "\"%s 2>&1\"", command);
#else
    snprintf(full, sizeof(full), "%s 2>&1", command);
#endif
    FILE *pipe = popen(full, "r");
    if (!pipe) {
        *exit_code = -1;
        return copy_text("couldn't start the command");
    }
    size_t cap = 4096, len = 0;
    char *out = malloc(cap);
    char buffer[4096];
    size_t n;
    while ((n = fread(buffer, 1, sizeof(buffer), pipe)) > 0) {
        if (len + n + 1 > cap) {
            while (len + n + 1 > cap) cap *= 2;
            out = realloc(out, cap);
        }
        memcpy(out + len, buffer, n);
        len += n;
    }
    out[len] = '\0';
    int status = pclose(pipe);
#ifdef _WIN32
    *exit_code = status;
#else
    if (WIFEXITED(status))        *exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) *exit_code = 128 + WTERMSIG(status);
    else                          *exit_code = -1;
#endif
    strip_colors(out);
    return out;
}

// The last lines of an output that have something in them, indented, to show why a test failed. Lines with 'error'
// in them first, if there are any
static char *last_lines(const char *output, int count, bool errors_only) {
    const char *lines[256];
    int lengths[256];
    int n = 0;
    const char *start = output;
    for (const char *c = output; ; c++) {
        if (*c == '\n' || *c == '\0') {
            int length = (int)(c - start);
            while (length > 0 && (start[length - 1] == '\r' || start[length - 1] == ' ')) length--;
            bool keep = length > 0;
            if (keep && errors_only) {
                keep = false;
                for (int k = 0; k + 5 <= length; k++) {
                    if (strncmp(start + k, "rror", 4) == 0) { keep = true; break; }
                }
            }
            if (keep) {
                if (n == 256) { memmove(lines, lines + 1, sizeof(lines[0]) * 255); memmove(lengths, lengths + 1, sizeof(lengths[0]) * 255); n--; }
                lines[n] = start;
                lengths[n] = length;
                n++;
            }
            if (*c == '\0') break;
            start = c + 1;
        }
    }
    if (n == 0) return errors_only ? last_lines(output, count, false) : NULL;
    int first = n > count ? n - count : 0;
    if (errors_only) first = 0, n = n > count ? count : n;      // The first errors are the ones that matter
    size_t size = 1;
    for (int i = first; i < n; i++) size += lengths[i] + 6;
    char *text = malloc(size);
    text[0] = '\0';
    for (int i = first; i < n; i++) {
        strcat(text, "    ");
        strncat(text, lines[i], lengths[i]);
        strcat(text, "\n");
    }
    return text;
}

// On Windows a crash is an exception code (NTSTATUS) of an error, 0xC0000000 and up, e.g 0xC0000005. Other codes are
// what the program gave exit(), e.g 0xFFFFFFFF for exit(-1)
static bool crashed(int code) {
#ifdef _WIN32
    return ((unsigned int)code & 0xF0000000u) == 0xC0000000u;
#else
    return code > 128 && code != 255;
#endif
}

// What an exit code says, for a program that didn't exit with 0
static char *describe_exit(int code) {
    char text[160];
#ifdef _WIN32
    unsigned int u = (unsigned int)code;
    if (u == 0xC0000135)      snprintf(text, sizeof(text), "a DLL it needs wasn't found (0xC0000135), e.g sqlite3.dll isn't next to it or on the PATH");
    else if (u == 0xC0000005) snprintf(text, sizeof(text), "crashed: access violation (0xC0000005)");
    else if (u == 0xC00000FD) snprintf(text, sizeof(text), "crashed: stack overflow (0xC00000FD)");
    else if (crashed(code))   snprintf(text, sizeof(text), "crashed (0x%08X)", u);
    else                      snprintf(text, sizeof(text), "exit code %d", code);
#else
    if (code > 128) snprintf(text, sizeof(text), "crashed (signal %d)", code - 128);
    else            snprintf(text, sizeof(text), "exit code %d", code);
#endif
    return copy_text(text);
}


// The folder a test's program is built in: build/tests/<its path, with _ for the slashes>
static void program_folder_of(const Test *test, char *folder, size_t size) {
    char name[512];
    snprintf(name, sizeof(name), "%s", test->path);
    char *dot = strrchr(name, '.');
    if (dot) *dot = '\0';
    for (char *c = name; *c; c++) if (*c == '/' || *c == '\\') *c = '_';
    snprintf(folder, size, "build/tests/%s", name);
    make_folder(folder);
}

static void finish(Test *test, bool ok, char *verdict, char *details) {
    lock_take();
    test->ok = ok;
    test->verdict = verdict;
    test->details = details;
    test->done = true;
    lock_give();
}

static void run_test(Test *test) {
    char folder[600], program[700], command[2048];
    program_folder_of(test, folder, sizeof(folder));
    snprintf(program, sizeof(program), "%s/%s", folder, PROGRAM);

    if (test->kind == TEST_SHOULD_FAIL) {
        char *source = read_file(test->path);
        bool check_only = source && strstr(source, "\n// check-only") != NULL;
        if (source && strncmp(source, "// check-only", 13) == 0) check_only = true;
        if (check_only) snprintf(command, sizeof(command), "\"%s\" check \"%s\"", SAAD, test->path);
        else            snprintf(command, sizeof(command), "\"%s\" build \"%s\" --out \"%s\"", SAAD, test->path, program);
        int code;
        char *output = run_command(command, &code);

        // The texts the error must have: the lines '// expect-error: text'
        char *missing = NULL;
        const char *marker = "// expect-error: ";
        for (char *at = source; at && (at = strstr(at, marker)); ) {
            at += strlen(marker);
            char *end = at;
            while (*end && *end != '\n' && *end != '\r') end++;
            char expected[512];
            snprintf(expected, sizeof(expected), "%.*s", (int)(end - at), at);
            if (!strstr(output, expected)) { missing = copy_text(expected); break; }
            at = end;
        }
        free(source);

        if (code == 0) {
            finish(test, false, copy_text("it compiled"), NULL);
        } else if (crashed(code)) {
            char verdict[200];
            char *why = describe_exit(code);
            snprintf(verdict, sizeof(verdict), "the compiler %s", why);
            free(why);
            finish(test, false, copy_text(verdict), last_lines(output, DETAIL_LINES, false));
        } else if (missing) {
            char *errors = last_lines(output, 3, true);
            char *details = malloc(strlen(missing) + (errors ? strlen(errors) : 0) + 64);
            sprintf(details, "    expected the error to contain: %s\n%s", missing, errors ? errors : "");
            free(errors);
            free(missing);
            finish(test, false, copy_text("wrong error"), details);
        } else {
            finish(test, true, NULL, NULL);
        }
        free(output);
        return;
    }

    // Built, and then run in the folder of the repository, as 'saad run' runs a program in the folder it was started in
#ifdef _WIN32
    snprintf(command, sizeof(command), "\"%s\" build \"%s\" --out \"%s\"", SAAD, test->path, program);
#else
    snprintf(command, sizeof(command), "\"%s\" build \"%s\" --elf --out \"%s\"", SAAD, test->path, program);
#endif
    int code;
    char *output = run_command(command, &code);
    if (code != 0) {
        finish(test, false, copy_text("compile error"), last_lines(output, 3, true));
        free(output);
        return;
    }
    free(output);

#ifdef _WIN32
    snprintf(command, sizeof(command), "\"%s\"", program);
    for (char *c = command; *c; c++) if (*c == '/') *c = '\\';
#else
    snprintf(command, sizeof(command), "bash tools/linux/run.sh \"%s\"", program);
#endif
    output = run_command(command, &code);
    if (code != 0) {
        char verdict[200];
        char *why = describe_exit(code);
        snprintf(verdict, sizeof(verdict), "%s", why);
        free(why);
        finish(test, false, copy_text(verdict), last_lines(output, DETAIL_LINES, false));
    } else {
        finish(test, true, copy_text("OK"), NULL);
    }
    free(output);
}

#ifdef _WIN32
static DWORD WINAPI worker(LPVOID unused) {
#else
static void *worker(void *unused) {
#endif
    (void)unused;
    while (true) {
        lock_take();
        int i = next_test < test_count ? next_test++ : -1;
        lock_give();
        if (i < 0) break;
        run_test(&tests[i]);
    }
    return 0;
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(const char **)a, *(const char **)b);
}

// The .sd files of a folder, in the order of their names, whose path has the filter in it
static void add_folder(const char *folder, TestKind kind, const char *filter) {
    DIR *dir = opendir(folder);
    if (!dir) {
        printf("error: Couldn't open the folder '%s'\n", folder);
        exit(2);
    }
    char *names[2048];
    int count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && count < 2048) {
        const char *dot = strrchr(entry->d_name, '.');
        if (!dot || strcmp(dot, ".sd") != 0) continue;
        names[count++] = copy_text(entry->d_name);
    }
    closedir(dir);
    qsort(names, count, sizeof(names[0]), compare_names);
    for (int i = 0; i < count; i++) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", folder, names[i]);
        free(names[i]);
        if (filter && !strstr(path, filter)) continue;
        tests = realloc(tests, sizeof(Test) * (test_count + 1));
        memset(&tests[test_count], 0, sizeof(Test));
        snprintf(tests[test_count].path, sizeof(tests[test_count].path), "%s", path);
        tests[test_count].kind = kind;
        test_count++;
    }
}

static int name_width = 0;   // The dots go to 2 past the longest path, so OK and FAILED line up

// The whole line at once: a console on Windows writes unbuffered output a piece at a time
static void print_result(const Test *test) {
    char line[1024];
    int n = name_width - (int)strlen(test->path);
    if (n < 2) n = 2;
    int at = snprintf(line, sizeof(line), "Run %s ", test->path);
    for (int k = 0; k < n && at < (int)sizeof(line) - 64; k++) line[at++] = '.';
    snprintf(line + at, sizeof(line) - at, " %s" COLOR_RESET "\n", test->ok ? COLOR_GREEN "OK" : COLOR_RED "FAILED");
    fputs(line, stdout);
    fflush(stdout);
}

int main(int argc, char **argv) {
#ifdef _WIN32
    // The colors of the terminal: Windows 10 and on understand them when asked to
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(console, &mode)) SetConsoleMode(console, mode | 0x0004);    // ENABLE_VIRTUAL_TERMINAL_PROCESSING
#endif
    int threads = cores();
    const char *filter = NULL;
    for (int i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "--threads") == 0 || strcmp(argv[i], "-threads") == 0) && i + 1 < argc) {
            threads = atoi(argv[++i]);
            if (threads < 1) {
                printf("error: --threads takes a number of threads, at least 1\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("Usage: run_tests [--threads N] [filter]\n\n");
            printf("  --threads N   How many tests run at once. As many as the computer has cores, when it isn't given\n");
            printf("  filter        Only the tests whose path has it, e.g cli or tests/std\n");
            return 0;
        } else if (argv[i][0] == '-') {
            printf("error: Unknown option '%s'. --help lists the options\n", argv[i]);
            return 2;
        } else {
            filter = argv[i];
        }
    }

    add_folder("tests", TEST_RUN, filter);
    add_folder("tests/std", TEST_RUN, filter);
    add_folder("tests/backend", TEST_RUN, filter);
    add_folder("tests/should_fail", TEST_SHOULD_FAIL, filter);
    if (test_count == 0) {
        printf("No tests%s%s\n", filter ? " with " : "", filter ? filter : "");
        return 2;
    }
    if (threads > test_count) threads = test_count;
    for (int i = 0; i < test_count; i++) {
        int length = (int)strlen(tests[i].path) + 2;
        if (length > name_width) name_width = length;
    }
    static char out_buffer[1 << 16];
    setvbuf(stdout, out_buffer, _IOFBF, sizeof(out_buffer));
    make_folder("build");
    make_folder("build/tests");

    printf("Running %d tests on %d thread%s\n\n", test_count, threads, threads == 1 ? "" : "s");
    fflush(stdout);
    double started = now();
    lock_init();

#ifdef _WIN32
    HANDLE *handles = malloc(sizeof(HANDLE) * threads);
    for (int i = 0; i < threads; i++) handles[i] = CreateThread(NULL, 0, worker, NULL, 0, NULL);
#else
    pthread_t *handles = malloc(sizeof(pthread_t) * threads);
    for (int i = 0; i < threads; i++) pthread_create(&handles[i], NULL, worker, NULL);
#endif

    // The results in the order of the tests: the next one as soon as it is done
    int printed = 0;
    while (printed < test_count) {
        lock_take();
        bool ready = tests[printed].done;
        lock_give();
        if (!ready) {
            sleep_ms(5);
            continue;
        }
        print_result(&tests[printed]);
        printed++;
    }

#ifdef _WIN32
    WaitForMultipleObjects(threads, handles, TRUE, INFINITE);
#else
    for (int i = 0; i < threads; i++) pthread_join(handles[i], NULL);
#endif
    double seconds = now() - started;

    // How it went
    int passed = 0;
    for (int i = 0; i < test_count; i++) if (tests[i].ok) passed++;
    int failed = test_count - passed;
    printf("\n");
    if (failed > 0) {
        printf(COLOR_RED "Failed:" COLOR_RESET "\n");
        for (int i = 0; i < test_count; i++) {
            if (tests[i].ok) continue;
            printf("    %s  " COLOR_RED "%s" COLOR_RESET "\n", tests[i].path, tests[i].verdict ? tests[i].verdict : "");
            if (tests[i].details) printf(COLOR_DIM "%s" COLOR_RESET, tests[i].details);
        }
        printf("\n");
    }
    // The passed in green, and the failed in red when there are any
    printf(COLOR_GREEN "%d passed" COLOR_RESET ", %s%d failed" COLOR_RESET " of %d tests, in %.1f s on %d thread%s\n",
           passed, failed ? COLOR_RED : "", failed, test_count, seconds, threads, threads == 1 ? "" : "s");
    return failed ? 1 : 0;
}
