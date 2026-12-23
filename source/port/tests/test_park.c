// SPDX-License-Identifier: GPL-2.0-or-later
/* Rollback step R2: putting a sleeping game thread back (runtime_threads_save in src/runtime_thread.c).
 * A fake game thread sleeps with a value on its stack, one in a register and one in a thread-local
 * variable; after a rewind it must wake up with the values it slept with at the save. Windows only. */
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "runtime.h"

void *runtime_low_alloc(size_t n) { return calloc(1,n); }
void runtime_low_free(void *p) { free(p); }
int runtime_mutex_describe(uintptr_t o, char *out, size_t n) { (void)o; (void)out; (void)n; return 0; }
int runtime_eventflag_describe(uint64_t o, char *out, size_t n) { (void)o; (void)out; (void)n; return 0; }
void runtime_thread_keys_cleanup(void) {}
int spartanport_setjmp(spartanport_jmp_buf b) { (void)b; return 0; }
void spartanport_longjmp(spartanport_jmp_buf b, int v) { (void)b; (void)v; abort(); }

static pthread_mutex_t lock=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake=PTHREAD_COND_INITIALIZER, slept=PTHREAD_COND_INITIALIZER;
static int waiting, go;
static ABI __attribute__((noinline)) void game_wait(void) {
    pthread_mutex_lock(&lock);
    waiting=1; pthread_cond_signal(&slept);
    while (!go) pthread_cond_wait(&wake,&lock);
    go=0;
    pthread_mutex_unlock(&lock);
}
static void until_asleep(void) {
    pthread_mutex_lock(&lock);
    while (!waiting) pthread_cond_wait(&slept,&lock);
    pthread_mutex_unlock(&lock);
    struct timespec t={0,50000000}; nanosleep(&t,NULL);
}
static void wake_up(void) {
    pthread_mutex_lock(&lock); waiting=0; go=1; pthread_cond_signal(&wake); pthread_mutex_unlock(&lock);
    until_asleep();
}

static long round_number, seen_stack, seen_register, seen_tls;
static unsigned char *tls;
/* The fake game code, alone in its section: the only "guest code". */
static ABI __attribute__((section(".gtext"),noinline)) void *game_thread(void *unused) {
    uint64_t size; tls=runtime_thread_tls(&size);
    for (;;) {
        volatile long on_stack=round_number;
        long in_register=round_number*3;
        __asm__ volatile("" : "+r"(in_register));
        *(long *)(void *)tls=round_number*5;
        game_wait();
        __asm__ volatile("" : "+r"(in_register));
        seen_stack=on_stack; seen_register=in_register; seen_tls=*(long *)(void *)tls;
        ++round_number;
    }
    return unused;
}
typedef int32_t (*ABI Create)(void **, void *, void *(*ABI)(void *), void *, const char *);

int main(void) {
    static unsigned char template_[64];
    runtime_set_main_tls(template_,sizeof(template_),sizeof(template_),16);
    unsigned char *page=(unsigned char *)((uintptr_t)game_thread&~(uintptr_t)4095);
    runtime_set_guest_code(page,0,4096);
    void *t=NULL;
    Create create=(Create)runtime_thread_resolve("6UgtwV+0zb4#libkernel");
    assert(create && !create(&t,NULL,game_thread,NULL,"TEST_DRAW_THREAD"));
    until_asleep();
    wake_up(); wake_up();                       /* round 2 */
    assert(round_number==2 && seen_stack==1 && seen_register==3);
    assert(runtime_threads_save(0)==1);
    wake_up(); wake_up(); wake_up();            /* round 5 */
    assert(seen_stack==4 && seen_register==12);
    int lost=-1;
    assert(runtime_threads_restore(0,&lost)==1 && lost==0);
    wake_up();                                  /* wakes with the values of round 2 */
    printf("woke with stack %ld, register %ld\n",seen_stack,seen_register);
    assert(seen_stack==2 && seen_register==6 && seen_tls==10);
    wake_up();                                  /* and runs on normally */
    assert(seen_stack==6 && seen_register==18);
    puts("PASS: R2 sleeping threads (a thread wakes up with the stack and registers it was saved with)");
    fflush(stdout);
    _Exit(0);
}
