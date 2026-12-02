#ifndef THREADS_H
#define THREADS_H

// Work on several threads at once, as simple as it gets: a number of jobs, and a function that does one of them.
//
//     void parse_one(int job, void *context) { ... jobs[job] ... }
//     run_jobs_in_parallel(job_count, processor_count(), parse_one, jobs);
//
// Each thread takes the next job that no thread has taken yet, until there are none left, and the call returns when all
// of them are done. The main thread works too. The jobs must not touch the same data, except what they only read

void run_jobs_in_parallel(int job_count, int thread_count, void (*work)(int job, void *context), void *context);
int  processor_count(void);

#endif

#ifdef THREADS_IMPLEMENTATION

#ifdef _WIN32
// The few functions of Windows it needs, declared here, as windows.h declares names that the compiler uses itself
#include <process.h>
__declspec(dllimport) unsigned long __stdcall WaitForSingleObject(void *handle, unsigned long milliseconds);
__declspec(dllimport) int           __stdcall CloseHandle(void *handle);
#else
#include <pthread.h>
#include <unistd.h>
#endif

typedef struct JobQueue {
    int   next_job;   // The next job to take, taken with an atomic add
    int   job_count;
    void (*work)(int job, void *context);
    void *context;
} JobQueue;

static void take_jobs_until_none_left(JobQueue *queue) {
    while (true) {
        int job = __atomic_fetch_add(&queue->next_job, 1, __ATOMIC_RELAXED);
        if (job >= queue->job_count) return;
        queue->work(job, queue->context);
    }
}

#ifdef _WIN32
static unsigned __stdcall job_thread(void *queue) { take_jobs_until_none_left(queue); return 0; }
#else
static void *job_thread(void *queue) { take_jobs_until_none_left(queue); return NULL; }
#endif

void run_jobs_in_parallel(int job_count, int thread_count, void (*work)(int job, void *context), void *context) {
    JobQueue queue = { 0, job_count, work, context };
    if (thread_count > job_count) thread_count = job_count;

    // The main thread is one of them, so thread_count - 1 are started
    int started = thread_count > 1 ? thread_count - 1 : 0;
#ifdef _WIN32
    uintptr_t *threads = malloc(sizeof(uintptr_t) * (started + 1));
    for (int i = 0; i < started; i++) threads[i] = _beginthreadex(NULL, 0, job_thread, &queue, 0, NULL);
    take_jobs_until_none_left(&queue);
    for (int i = 0; i < started; i++) {
        WaitForSingleObject((void *) threads[i], 0xFFFFFFFF);
        CloseHandle((void *) threads[i]);
    }
#else
    pthread_t *threads = malloc(sizeof(pthread_t) * (started + 1));
    for (int i = 0; i < started; i++) pthread_create(&threads[i], NULL, job_thread, &queue);
    take_jobs_until_none_left(&queue);
    for (int i = 0; i < started; i++) pthread_join(threads[i], NULL);
#endif
    free(threads);
}

int processor_count(void) {
#ifdef _WIN32
    const char *count = getenv("NUMBER_OF_PROCESSORS");
    int n = count ? atoi(count) : 1;
#else
    int n = (int) sysconf(_SC_NPROCESSORS_ONLN);
#endif
    return n > 0 ? n : 1;
}

#endif
