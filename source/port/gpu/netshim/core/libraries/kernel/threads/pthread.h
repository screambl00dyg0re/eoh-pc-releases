// spartanport: the libkernel thread types shadPS4's network code uses for its own threads and
// locks (Matching2/signaling dispatch threads, NP lightweight mutexes). The game never passes its
// own objects to these, so they are host objects here (spartanport_net_kernel.cpp); guest threads
// and locks stay with the port's runtime (runtime_thread.c, runtime_mutex.c).
#pragma once
#include "common/types.h"

namespace Libraries::Kernel {

constexpr int PthreadInheritSched = 4;
constexpr int ORBIS_KERNEL_PRIO_FIFO_DEFAULT = 700;
constexpr int ORBIS_KERNEL_PRIO_FIFO_LOWEST = 256;
constexpr int ORBIS_KERNEL_PRIO_FIFO_HIGHEST = 767;

enum class PthreadMutexType : u32 { ErrorCheck = 1, Recursive = 2, Normal = 3, AdaptiveNp = 4, Max };
enum class SchedPolicy : u32 { Fifo = 1, Other = 2, RoundRobin = 3 };
struct SchedParam {
    int sched_priority;
};

struct Pthread;
struct PthreadAttr;
struct PthreadMutex;
struct PthreadMutexAttr;
struct PthreadCond;
struct PthreadCondAttr;
using PthreadT = Pthread*;
using PthreadAttrT = PthreadAttr*;
using PthreadMutexT = PthreadMutex*;
using PthreadMutexAttrT = PthreadMutexAttr*;
using PthreadCondT = PthreadCond*;
using PthreadCondAttrT = PthreadCondAttr*;
using PthreadEntryFunc = void* PS4_SYSV_ABI (*)(void*);

} // namespace Libraries::Kernel
