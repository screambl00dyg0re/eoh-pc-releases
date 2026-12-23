// spartanport: libkernel pieces shadPS4's network code calls for its own use (see
// core/libraries/kernel/threads/pthread.h). posix_* return POSIX error numbers like libkernel's
// posix_ functions; sce* return ORBIS_KERNEL_ERROR_* codes.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/mman.h>
#endif
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/memory.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/threads.h"
#include "core/libraries/kernel/time.h"

// The port's runtime makes a host thread able to run guest code (TLS, FPU state). Tests link a
// no-op (spartanport_net_test_support.cpp).
extern "C" void runtime_thread_attach_host(const char* name);

namespace Libraries::Kernel {

namespace {
constexpr int kEINVAL = 22, kEBUSY = 16, kEDEADLK = 11, kEPERM = 1, kETIMEDOUT = 60, kESRCH = 3;
struct ThreadExit {
    void* status;
};
} // namespace

struct PthreadAttr {
    size_t stack_size = 0;
    int priority = 0;
    u64 affinity = 0;
};
struct Pthread {
    std::thread thread;
    void* result = nullptr;
    std::string name;
};
struct PthreadMutexAttr {
    PthreadMutexType type = PthreadMutexType::ErrorCheck;
};
struct PthreadCondAttr {};

// Recursive or not, with an owner so unlock by another thread and relocking are reported like
// libkernel does (EPERM, EDEADLK).
struct PthreadMutex {
    std::mutex mutex;
    std::condition_variable_any freed;
    std::atomic<std::thread::id> owner{};
    int count = 0;
    PthreadMutexType type = PthreadMutexType::ErrorCheck;
    std::string name;

    int Lock() {
        const auto self = std::this_thread::get_id();
        if (owner.load() == self) {
            if (type != PthreadMutexType::Recursive) return kEDEADLK;
            ++count;
            return 0;
        }
        std::unique_lock lock{mutex};
        freed.wait(lock, [&] { return count == 0; });
        owner = self;
        count = 1;
        return 0;
    }
    int TryLock() {
        const auto self = std::this_thread::get_id();
        if (owner.load() == self) {
            if (type != PthreadMutexType::Recursive) return kEBUSY;
            ++count;
            return 0;
        }
        std::unique_lock lock{mutex};
        if (count != 0) return kEBUSY;
        owner = self;
        count = 1;
        return 0;
    }
    int Unlock() {
        if (owner.load() != std::this_thread::get_id()) return kEPERM;
        std::unique_lock lock{mutex};
        if (--count == 0) {
            owner = std::thread::id{};
            freed.notify_one();
        }
        return 0;
    }
    // BasicLockable for condition_variable_any: one level, which is all a wait releases.
    void lock() { Lock(); }
    void unlock() { Unlock(); }
};
struct PthreadCond {
    std::condition_variable_any cond;
    std::string name;
};

int PS4_SYSV_ABI posix_pthread_attr_init(PthreadAttrT* attr) {
    if (!attr) return kEINVAL;
    *attr = new PthreadAttr{};
    return 0;
}
int PS4_SYSV_ABI posix_pthread_attr_destroy(PthreadAttrT* attr) {
    if (!attr || !*attr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int PS4_SYSV_ABI posix_pthread_attr_setstacksize(PthreadAttrT* attr, size_t stacksize) {
    if (!attr || !*attr) return kEINVAL;
    (*attr)->stack_size = stacksize;
    return 0;
}
int PS4_SYSV_ABI posix_pthread_attr_setinheritsched(PthreadAttrT* attr, int) {
    return attr && *attr ? 0 : kEINVAL;
}
int PS4_SYSV_ABI posix_pthread_attr_setschedpolicy(PthreadAttrT* attr, SchedPolicy) {
    return attr && *attr ? 0 : kEINVAL;
}
int PS4_SYSV_ABI posix_pthread_attr_setschedparam(PthreadAttrT* attr, SchedParam* param) {
    if (!attr || !*attr || !param) return kEINVAL;
    (*attr)->priority = param->sched_priority;
    return 0;
}
int PS4_SYSV_ABI scePthreadAttrSetaffinity(PthreadAttrT* attr, const u64 mask) {
    if (!attr || !*attr) return ORBIS_KERNEL_ERROR_EINVAL;
    (*attr)->affinity = mask;
    return ORBIS_OK;
}

int PS4_SYSV_ABI posix_pthread_create_name_np(PthreadT* thread, const PthreadAttrT*,
                                              PthreadEntryFunc start_routine, void* arg,
                                              const char* name) {
    if (!thread || !start_routine) return kEINVAL;
    auto* t = new Pthread{};
    t->name = name ? name : "NetThread";
    t->thread = std::thread([t, start_routine, arg] {
        runtime_thread_attach_host(t->name.c_str());
        try {
            t->result = start_routine(arg);
        } catch (const ThreadExit& exit) {
            t->result = exit.status;
        }
    });
    *thread = t;
    return 0;
}
int PS4_SYSV_ABI posix_pthread_join(PthreadT pthread, void** thread_return) {
    if (!pthread) return kESRCH;
    if (pthread->thread.get_id() == std::this_thread::get_id()) return kEDEADLK;
    if (pthread->thread.joinable()) pthread->thread.join();
    if (thread_return) *thread_return = pthread->result;
    delete pthread;
    return 0;
}
[[noreturn]] void PS4_SYSV_ABI posix_pthread_exit(void* status) {
    throw ThreadExit{status};
}

int PS4_SYSV_ABI posix_pthread_mutexattr_init(PthreadMutexAttrT* attr) {
    if (!attr) return kEINVAL;
    *attr = new PthreadMutexAttr{};
    return 0;
}
int PS4_SYSV_ABI posix_pthread_mutexattr_settype(PthreadMutexAttrT* attr, PthreadMutexType type) {
    if (!attr || !*attr || type < PthreadMutexType::ErrorCheck || type >= PthreadMutexType::Max)
        return kEINVAL;
    (*attr)->type = type;
    return 0;
}
int PS4_SYSV_ABI posix_pthread_mutexattr_destroy(PthreadMutexAttrT* attr) {
    if (!attr || !*attr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int PS4_SYSV_ABI scePthreadMutexInit(PthreadMutexT* mutex, const PthreadMutexAttrT* mutex_attr,
                                     const char* name) {
    if (!mutex) return ORBIS_KERNEL_ERROR_EINVAL;
    auto* m = new PthreadMutex{};
    if (mutex_attr && *mutex_attr) m->type = (*mutex_attr)->type;
    if (name) m->name = name;
    *mutex = m;
    return ORBIS_OK;
}
int PS4_SYSV_ABI posix_pthread_mutex_lock(PthreadMutexT* mutex) {
    return mutex && *mutex ? (*mutex)->Lock() : kEINVAL;
}
int PS4_SYSV_ABI posix_pthread_mutex_unlock(PthreadMutexT* mutex) {
    return mutex && *mutex ? (*mutex)->Unlock() : kEINVAL;
}
s32 PS4_SYSV_ABI posix_pthread_mutex_trylock(PthreadMutexT* mutex) {
    return mutex && *mutex ? (*mutex)->TryLock() : kEINVAL;
}
int PS4_SYSV_ABI posix_pthread_mutex_destroy(PthreadMutexT* mutex) {
    if (!mutex || !*mutex) return kEINVAL;
    if ((*mutex)->count != 0) return kEBUSY;
    delete *mutex;
    *mutex = nullptr;
    return 0;
}

int PS4_SYSV_ABI posix_pthread_condattr_init(PthreadCondAttrT* attr) {
    if (!attr) return kEINVAL;
    *attr = new PthreadCondAttr{};
    return 0;
}
int PS4_SYSV_ABI posix_pthread_condattr_destroy(PthreadCondAttrT* attr) {
    if (!attr || !*attr) return kEINVAL;
    delete *attr;
    *attr = nullptr;
    return 0;
}
int PS4_SYSV_ABI scePthreadCondInit(PthreadCondT* cond, const PthreadCondAttrT*, const char* name) {
    if (!cond) return ORBIS_KERNEL_ERROR_EINVAL;
    auto* c = new PthreadCond{};
    if (name) c->name = name;
    *cond = c;
    return ORBIS_OK;
}
int PS4_SYSV_ABI posix_pthread_cond_destroy(PthreadCondT* cond) {
    if (!cond || !*cond) return kEINVAL;
    delete *cond;
    *cond = nullptr;
    return 0;
}
int PS4_SYSV_ABI posix_pthread_cond_signal(PthreadCondT* cond) {
    if (!cond || !*cond) return kEINVAL;
    (*cond)->cond.notify_one();
    return 0;
}
int PS4_SYSV_ABI posix_pthread_cond_broadcast(PthreadCondT* cond) {
    if (!cond || !*cond) return kEINVAL;
    (*cond)->cond.notify_all();
    return 0;
}
int PS4_SYSV_ABI posix_pthread_cond_wait(PthreadCondT* cond, PthreadMutexT* mutex) {
    if (!cond || !*cond || !mutex || !*mutex) return kEINVAL;
    if ((*mutex)->owner.load() != std::this_thread::get_id()) return kEPERM;
    (*cond)->cond.wait(**mutex);
    return 0;
}
int PS4_SYSV_ABI posix_pthread_cond_reltimedwait_np(PthreadCondT* cond, PthreadMutexT* mutex,
                                                    u64 usec) {
    if (!cond || !*cond || !mutex || !*mutex) return kEINVAL;
    if ((*mutex)->owner.load() != std::this_thread::get_id()) return kEPERM;
    const auto status = (*cond)->cond.wait_for(**mutex, std::chrono::microseconds(usec));
    return status == std::cv_status::timeout ? kETIMEDOUT : 0;
}

s32 ErrnoToSceKernelError(s32 error) {
    return error + ORBIS_KERNEL_ERROR_UNKNOWN;
}

s32 PS4_SYSV_ABI sceKernelGetSystemSwVersion(SwVersionStruct* ret) {
    if (!ret) return ORBIS_OK;
    const u32 fw = CURRENT_FIRMWARE_VERSION;
    ret->hex_representation = fw;
    std::snprintf(ret->text_representation, sizeof(ret->text_representation), "%2x.%03x.%03x",
                  fw >> 0x18, fw >> 0xc & 0xfff, fw & 0xfff);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelClockGettime(u32 clock_id, OrbisKernelTimespec* tp) {
    if (!tp) return ORBIS_KERNEL_ERROR_EFAULT;
    using namespace std::chrono;
    const auto since = clock_id == ORBIS_CLOCK_REALTIME
                           ? duration_cast<nanoseconds>(system_clock::now().time_since_epoch())
                           : duration_cast<nanoseconds>(steady_clock::now().time_since_epoch());
    tp->tv_sec = since.count() / 1'000'000'000;
    tp->tv_nsec = since.count() % 1'000'000'000;
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelMapNamedFlexibleMemory(void** addr_in_out, u64 len, s32, s32,
                                                 const char*) {
    if (!addr_in_out || len == 0) return ORBIS_KERNEL_ERROR_EINVAL;
#ifdef _WIN32
    void* memory = VirtualAlloc(nullptr, len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory) return ORBIS_KERNEL_ERROR_ENOMEM;
#else
    void* memory = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) return ORBIS_KERNEL_ERROR_ENOMEM;
#endif
    *addr_in_out = memory;
    return ORBIS_OK;
}
s32 PS4_SYSV_ABI sceKernelMunmap(void* addr, u64 len) {
    if (!addr) return ORBIS_KERNEL_ERROR_EINVAL;
#ifdef _WIN32
    (void)len;
    VirtualFree(addr, 0, MEM_RELEASE);
#else
    munmap(addr, len);
#endif
    return ORBIS_OK;
}

} // namespace Libraries::Kernel
