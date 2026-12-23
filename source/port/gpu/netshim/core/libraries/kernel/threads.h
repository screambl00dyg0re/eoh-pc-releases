// spartanport: libkernel thread functions used by shadPS4's network code (see threads/pthread.h).
#pragma once
#include "core/libraries/kernel/threads/pthread.h"
#include "core/tls.h"

namespace Libraries::Kernel {
int PS4_SYSV_ABI posix_pthread_attr_init(PthreadAttrT* attr);
int PS4_SYSV_ABI posix_pthread_attr_destroy(PthreadAttrT* attr);
int PS4_SYSV_ABI posix_pthread_attr_setstacksize(PthreadAttrT* attr, size_t stacksize);
int PS4_SYSV_ABI posix_pthread_attr_setinheritsched(PthreadAttrT* attr, int sched_inherit);
int PS4_SYSV_ABI posix_pthread_attr_setschedpolicy(PthreadAttrT* attr, SchedPolicy policy);
int PS4_SYSV_ABI posix_pthread_attr_setschedparam(PthreadAttrT* attr, SchedParam* param);
int PS4_SYSV_ABI scePthreadAttrSetaffinity(PthreadAttrT* attr, const u64 mask);
int PS4_SYSV_ABI posix_pthread_create_name_np(PthreadT* thread, const PthreadAttrT* attr,
                                              PthreadEntryFunc start_routine, void* arg,
                                              const char* name);
int PS4_SYSV_ABI posix_pthread_join(PthreadT pthread, void** thread_return);
[[noreturn]] void PS4_SYSV_ABI posix_pthread_exit(void* status);

int PS4_SYSV_ABI posix_pthread_mutexattr_init(PthreadMutexAttrT* attr);
int PS4_SYSV_ABI posix_pthread_mutexattr_settype(PthreadMutexAttrT* attr, PthreadMutexType type);
int PS4_SYSV_ABI posix_pthread_mutexattr_destroy(PthreadMutexAttrT* attr);
int PS4_SYSV_ABI scePthreadMutexInit(PthreadMutexT* mutex, const PthreadMutexAttrT* mutex_attr,
                                     const char* name);
int PS4_SYSV_ABI posix_pthread_mutex_lock(PthreadMutexT* mutex);
int PS4_SYSV_ABI posix_pthread_mutex_unlock(PthreadMutexT* mutex);
int PS4_SYSV_ABI posix_pthread_mutex_destroy(PthreadMutexT* mutex);
s32 PS4_SYSV_ABI posix_pthread_mutex_trylock(PthreadMutexT* mutex);

int PS4_SYSV_ABI posix_pthread_condattr_init(PthreadCondAttrT* attr);
int PS4_SYSV_ABI posix_pthread_condattr_destroy(PthreadCondAttrT* attr);
int PS4_SYSV_ABI scePthreadCondInit(PthreadCondT* cond, const PthreadCondAttrT* cond_attr,
                                    const char* name);
int PS4_SYSV_ABI posix_pthread_cond_destroy(PthreadCondT* cond);
int PS4_SYSV_ABI posix_pthread_cond_signal(PthreadCondT* cond);
int PS4_SYSV_ABI posix_pthread_cond_broadcast(PthreadCondT* cond);
int PS4_SYSV_ABI posix_pthread_cond_wait(PthreadCondT* cond, PthreadMutexT* mutex);
int PS4_SYSV_ABI posix_pthread_cond_reltimedwait_np(PthreadCondT* cond, PthreadMutexT* mutex,
                                                    u64 usec);
} // namespace Libraries::Kernel
