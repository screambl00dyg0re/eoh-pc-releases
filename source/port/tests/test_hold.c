// SPDX-License-Identifier: GPL-2.0-or-later
/* Online rollback: threads the game starts while fight frames may still be undone wait before their first instruction
 * (runtime_threads_hold in src/runtime_thread.c). A held thread runs once released, never runs when a rewind throws it
 * away, runs anyway after the time limit, runs at once when the game thread joins it; another thread's threads and
 * threads started while the hold is off are not held. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "runtime.h"

void *runtime_low_alloc(size_t n) { return calloc(1,n); }
void runtime_low_free(void *p) { free(p); }
int runtime_mutex_describe(uintptr_t o, char *out, size_t n) { (void)o; (void)out; (void)n; return 0; }
int runtime_eventflag_describe(uint64_t o, char *out, size_t n) { (void)o; (void)out; (void)n; return 0; }
void runtime_thread_keys_cleanup(void) {}
int spartanport_setjmp(spartanport_jmp_buf b) { (void)b; return 0; }
void spartanport_longjmp(spartanport_jmp_buf b, int v) { (void)b; (void)v; abort(); }

typedef int32_t (*ABI Create)(void **, void *, void *(*ABI)(void *), void *, const char *);
typedef int32_t (*ABI Join)(void *, void **);
static Create create;
static Join join;
static volatile int ran[8];
static ABI void *game_code(void *arg) { __atomic_add_fetch(&ran[(intptr_t)arg],1,__ATOMIC_SEQ_CST); return arg; }
static int has_run(int i) { return __atomic_load_n(&ran[i],__ATOMIC_SEQ_CST); }
static void sleep_ms(int ms) { struct timespec t={ms/1000,(long)(ms%1000)*1000000L}; nanosleep(&t,NULL); }
static int ran_within(int i, int ms) {
    for (int waited=0;waited<ms;waited+=5) { if (has_run(i)) return 1; sleep_ms(5); }
    return has_run(i);
}
static void *start(int i, const char *name) {
    void *t=NULL;
    assert(!create(&t,NULL,game_code,(void *)(intptr_t)i,name));
    return t;
}
static void *other_thread(void *unused) { (void)unused; start(4,"OTHER_THREADS_THREAD"); return NULL; }

int main(void) {
    static unsigned char template_[64];
    runtime_set_main_tls(template_,sizeof(template_),sizeof(template_),16);
    create=(Create)runtime_thread_resolve("6UgtwV+0zb4#libkernel");
    join=(Join)runtime_thread_resolve("onNY9Byn-W8#libkernel");
    assert(create && join);

    start(0,"BEFORE_HOLD");                                  /* the hold is off: runs at once */
    assert(ran_within(0,1000));

    runtime_threads_hold(1,5000);
    uint64_t before=runtime_threads_born();
    start(1,"RELEASED");
    sleep_ms(100);
    assert(!has_run(1));                                     /* held */
    assert(runtime_threads_wait_born(before,10,NULL,0)==0);  /* a held thread runs no game code: no wait */
    assert(runtime_threads_release(before)==0);              /* born after `before`: still held */
    assert(runtime_threads_release(runtime_threads_born())==1);
    assert(ran_within(1,1000));

    before=runtime_threads_born();
    start(2,"THROWN_AWAY");
    char names[64];
    assert(runtime_threads_drop(before,names,sizeof names)==1 && strstr(names,"THROWN_AWAY"));
    sleep_ms(100);
    assert(!has_run(2));                                     /* never ran */
    assert(runtime_threads_release(runtime_threads_born())==0);

    void *joined=start(3,"JOINED");                          /* the game thread waits for it: it runs now */
    void *result=NULL;
    assert(!join(joined,&result) && result==(void *)(intptr_t)3 && has_run(3)==1);

    pthread_t other;                                         /* another thread's threads are not held */
    assert(!pthread_create(&other,NULL,other_thread,NULL));
    pthread_join(other,NULL);
    assert(ran_within(4,1000));

    start(5,"HOLD_OFF");                                     /* turning the hold off lets every held thread run */
    sleep_ms(50);
    assert(!has_run(5));
    runtime_threads_hold(0,0);
    assert(ran_within(5,1000));

    runtime_threads_hold(1,150);                             /* the time limit */
    start(6,"TIME_LIMIT");
    sleep_ms(50);
    assert(!has_run(6));
    assert(ran_within(6,2000));
    runtime_threads_hold(0,0);

    uint64_t c[4]; runtime_threads_gate_counts(c);
    printf("held %llu, released %llu, thrown away %llu, after the time limit or joined %llu\n",(unsigned long long)c[0],
           (unsigned long long)c[1],(unsigned long long)c[2],(unsigned long long)c[3]);
    assert(c[0]==5 && c[2]==1 && c[3]==2);
    puts("PASS: online threads wait for their fight frame (released, thrown away unrun, joined, time limit, other threads)");
    fflush(stdout);
    _Exit(0);
}
