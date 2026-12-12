/********************************************************************************
 * Copyright (C) 2005-2007 by Prakash Punnoor                                   *
 * prakash@punnoor.de                                                           *
 *                                                                              *
 * This library is free software; you can redistribute it and/or                *
 * modify it under the terms of the GNU Lesser General Public                   *
 * License as published by the Free Software Foundation; either                 *
 * version 2 of the License                                                     *
 *                                                                              *
 * This library is distributed in the hope that it will be useful,              *
 * but WITHOUT ANY WARRANTY; without even the implied warranty of               *
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU            *
 * Lesser General Public License for more details.                              *
 *                                                                              *
 * You should have received a copy of the GNU Lesser General Public             *
 * License along with this library; if not, write to the Free Software          *
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA *
 ********************************************************************************/
#ifndef THREADING_H
#define THREADING_H

#include "common.h"

/* Exactly one thread backend may be enabled. Both primitive sets below
 * are compiled conditionally: if BOTH macros were defined, both would
 * become real calls and every critical section would be taken twice
 * (double lock, undefined unlock order). Make the invariant a
 * compile-time contract instead of an assumption. */
#if defined(HAVE_POSIX_THREADS) && defined(HAVE_WINDOWS_THREADS)
#  error "libaften: enable exactly one thread backend (POSIX or Windows)"
#endif

/* Lock hierarchy (invariant honoured by a52enc.c):
 *
 *   enter_mutex  >  samples_mutex / samples_cs  >  confirm_mutex
 *
 * aften_encode_close() MUST release samples_mutex before taking any
 * enter_mutex: a worker inside copy_samples() holds enter_mutex while
 * waiting on samples_cond, so the reverse order deadlocks.
 *
 * ctx->ts.shutdown is written under samples_mutex / samples_cs and read
 * under the same lock in copy_samples(). `volatile` is not an atomic and
 * provides no ordering; the lock is what makes the publication safe. */

typedef enum
{
    START,
    WORK,
    END,
    ABORT
} ThreadState;

#ifdef HAVE_POSIX_THREADS
#include <pthread.h>

typedef pthread_t       THREAD;
typedef pthread_mutex_t MUTEX;
typedef pthread_cond_t  COND;

typedef struct A52GlobalThreadSync
{
    int current_thread_num;
    int threads_to_abort;
    volatile int samples_thread_num;
    /* Set by aften_encode_close(): makes the copy_samples()
     * ordering wait bail out so workers reach the ABORT check. */
    volatile int shutdown;
    /* Set once the global sync primitives are ready;
     * guards the OOM teardown in aften_encode_close(). */
int ts_global_ready;
int drain_done;
    MUTEX samples_mutex;
} A52GlobalThreadSync;

typedef struct A52ThreadSync
{
    THREAD thread;
    MUTEX enter_mutex;
    MUTEX confirm_mutex;
    COND  enter_cond;
    COND  confirm_cond;

    COND samples_cond;
    COND* next_samples_cond;
} A52ThreadSync;

#define thread_create(threadid, threadfunc, threadparam) \
    pthread_create(threadid, NULL, (void *(*) (void *))threadfunc, threadparam)
#define thread_join(x)         pthread_join(x, NULL)

#define posix_mutex_init(x)          pthread_mutex_init(x, NULL)
#define posix_mutex_destroy(x)       pthread_mutex_destroy(x)
#define posix_mutex_lock(x)          pthread_mutex_lock(x)
#define posix_mutex_unlock(x)        pthread_mutex_unlock(x)

#define posix_cond_init(x)           pthread_cond_init(x, NULL)
#define posix_cond_destroy(x)        pthread_cond_destroy(x)
#define posix_cond_wait(cond, mutex) pthread_cond_wait(cond, mutex)
#define posix_cond_signal(x)         pthread_cond_signal(x)
#define posix_cond_broadcast(x)      pthread_cond_broadcast(x)


#ifdef HAVE_GET_NPROCS
#include <sys/sysinfo.h>

static inline int
get_ncpus()
{
    return get_nprocs();
}
#elif defined(SYS_DARWIN)
#include <sys/sysctl.h>

static inline int
get_ncpus()
{
    int mib[2] = { CTL_HW, HW_NCPU };
    int numCPUs;
    size_t len = sizeof(numCPUs);

    return sysctl(mib, 2, &numCPUs, &len, NULL, 0) ? 1 : numCPUs;
}
#elif defined(_SC_NPROCESSORS_ONLN)
#include <unistd.h>

static inline int
get_ncpus(void)
{
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return (n > 0 && n < 256) ? (int)n : 1;
}
#else

static inline int
get_ncpus(void)
{
    return 1;
}
#endif

#else /* HAVE_POSIX_THREADS */
#ifdef HAVE_WINDOWS_THREADS
/* SRWLOCK требует _WIN32_WINNT >= 0x0600; дефолт MinGW ниже. */
#  if !defined(_WIN32_WINNT) || (_WIN32_WINNT < 0x0600)
#    undef _WIN32_WINNT
#    define _WIN32_WINNT 0x0600
#  endif
#include <windows.h>
#include <stdlib.h>

typedef HANDLE THREAD;
typedef HANDLE EVENT;
typedef CRITICAL_SECTION CS;

typedef struct A52GlobalThreadSync
{
    int current_thread_num;
    int threads_to_abort;
    volatile int samples_thread_num;
    volatile int shutdown;
int ts_global_ready;
int drain_done;
    CS samples_cs;
} A52GlobalThreadSync;

typedef struct A52ThreadSync
{
    THREAD thread;
    EVENT ready_event;
    EVENT enter_event;
    EVENT samples_event;
    EVENT* next_samples_event;
} A52ThreadSync;

/* Рабочая функция имеет сигнатуру int(*)(void*), а не
 * DWORD(WINAPI*)(LPVOID). Каст между ними — UB на 32-битном x86
 * (разные calling convention). Heap-thunk делает вызов законным на
 * любом ABI ценой одной аллокации на поток. */
typedef struct AftenThreadThunk {
    int (*fn)(void*);
    void *arg;
} AftenThreadThunk;

static DWORD WINAPI
aften_thread_trampoline(LPVOID p)
{
    AftenThreadThunk t = *(AftenThreadThunk *)p;
    free(p);
    return (DWORD)t.fn(t.arg);
}

static inline int
thread_create(HANDLE *thread, int (*threadfunc)(void*), LPVOID threadparam)
{
    DWORD thread_id;
    AftenThreadThunk *t = (AftenThreadThunk *)malloc(sizeof(*t));
    if(!t) return -1;
    t->fn  = threadfunc;
    t->arg = threadparam;
    *thread = CreateThread(NULL, 0, aften_thread_trampoline, t, 0, &thread_id);
    if(*thread == NULL) { free(t); return -1; }
    return 0;
}

static inline void
thread_join(HANDLE thread)
{
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
}

static inline void
windows_event_init(EVENT *event)
{
    *event = CreateEvent(NULL, FALSE, FALSE, NULL);
}

static inline void
windows_event_destroy(EVENT *event)
{
    if(*event) { CloseHandle(*event); *event = NULL; }
}

static inline void
windows_event_set(EVENT *event)
{
    SetEvent(*event);
}

/* AC3SYNCER-API-RESERVE: авто-сброс событий делает явный ResetEvent
 * избыточным (см. copy_samples); сохранён как часть поверхности
 * примитивов для будущих ручных событий. */
static inline void
windows_event_reset(EVENT *event)
{
    ResetEvent(*event);
}

static inline void
windows_event_wait(EVENT *event)
{
    if(*event) WaitForSingleObject(*event, INFINITE);
}

static inline void
windows_cs_init(CS *cs)
{
    InitializeCriticalSection(cs);
}

static inline void
windows_cs_destroy(CS *cs)
{
    DeleteCriticalSection(cs);
}

static inline void
windows_cs_enter(CS *cs)
{
    EnterCriticalSection(cs);
}

static inline void
windows_cs_leave(CS *cs)
{
    LeaveCriticalSection(cs);
}


static inline int
get_ncpus()
{
    SYSTEM_INFO sys_info;

    GetSystemInfo(&sys_info);
    return sys_info.dwNumberOfProcessors;
}
#else /* HAVE_WINDOWS_THREADS */

#define NO_THREADS

static inline int
get_ncpus()
{
    return 1;
}

/* AC3SYNCER-API-RESERVE: without a thread backend a worker cannot be created: report an
 * error instead of a fake success. aften_encode_init() clamps
 * n_threads to 1 under NO_THREADS, so the path is unreachable —
 * but the stub must not lie if that guard is ever removed. */
#define thread_create(X, Y, Z) (-1)
#define thread_join(X)         ((void)0)
#endif /* HAVE_WINDOWS_THREADS */
#endif /* HAVE_POSIX_THREADS */

#ifndef HAVE_POSIX_THREADS
#define posix_mutex_init(x)
#define posix_mutex_destroy(x)
#define posix_mutex_lock(x)
#define posix_mutex_unlock(x)

#define posix_cond_init(x)
#define posix_cond_destroy(x)
#define posix_cond_wait(cond, mutex)
#define posix_cond_signal(x)
#define posix_cond_broadcast(x)
#endif /* HAVE_POSIX_THREADS */

#ifndef HAVE_WINDOWS_THREADS
#define windows_event_init(x)
#define windows_event_destroy(x)
#define windows_event_set(x)
#define windows_event_reset(x)
#define windows_event_wait(x)

#define windows_cs_init(x)
#define windows_cs_destroy(x)
#define windows_cs_enter(x)
#define windows_cs_leave(x)
#endif /* HAVE_WINDOWS_THREADS */


/* ---------------------------------------------------------------------------
 * Process-wide лок инициализации со СТАТИЧЕСКИМ инициализатором.
 * pthread_mutex_t/CRITICAL_SECTION нельзя инициализировать статически
 * переносимо, поэтому: POSIX — PTHREAD_MUTEX_INITIALIZER,
 * Windows — SRWLOCK (Vista+), без потоков — no-op.
 * ------------------------------------------------------------------------- */
#ifdef HAVE_POSIX_THREADS
typedef pthread_mutex_t AftenGlobalLock;
#define AFTEN_GLOBAL_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define aften_global_lock(x)   pthread_mutex_lock(x)
#define aften_global_unlock(x) pthread_mutex_unlock(x)
#elif defined(HAVE_WINDOWS_THREADS)
typedef SRWLOCK AftenGlobalLock;
#define AFTEN_GLOBAL_LOCK_INIT SRWLOCK_INIT
#define aften_global_lock(x)   AcquireSRWLockExclusive(x)
#define aften_global_unlock(x) ReleaseSRWLockExclusive(x)
#else
typedef int AftenGlobalLock;
#define AFTEN_GLOBAL_LOCK_INIT 0
#define aften_global_lock(x)   ((void)0)
#define aften_global_unlock(x) ((void)0)
#endif

#endif /* THREADING_H */