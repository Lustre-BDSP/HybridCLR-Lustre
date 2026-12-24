// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.

#include "SampleProfiler.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <dlfcn.h>
#include <pthread.h>
#include <string>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#include <unordered_map>

#include "InterpreterModule.h"

namespace hybridclr
{
namespace interpreter
{
volatile int SampleProfiler::s_translating = 0;

struct Sample
{
    int64_t ms;
    uintptr_t rip;
    int32_t depth;
    int32_t translating;
    const MethodInfo* methods[40]; // the innermost ones
};

static const uint32_t kRing = 1 << 14; // 16 s
static Sample* s_ring;
static std::atomic<uint32_t> s_written;
static MachineState* s_state;
static FILE* s_file;
static uintptr_t s_base;

static int64_t Now()
{
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

static void OnSample(int, siginfo_t*, void* context)
{
    uint32_t n = s_written.load(std::memory_order_relaxed);
    Sample& s = s_ring[n % kRing];
    s.ms = Now();
#if defined(__x86_64__)
    s.rip = (uintptr_t)((ucontext_t*)context)->uc_mcontext.gregs[REG_RIP];
#else
    s.rip = 0;
#endif
    s.translating = SampleProfiler::s_translating;
    int32_t top = s_state->GetFrameTopIdx();
    s.depth = top;
    int32_t keep = top < 40 ? top : 40;
    for (int32_t i = 0; i < keep; i++)
    {
        s.methods[i] = s_state->GetFrameAt(top - keep + i)->method;
    }
    s_written.store(n + 1, std::memory_order_release);
}

static void* Writer(void*)
{
    std::unordered_map<const MethodInfo*, std::string> names;
    uint32_t done = 0;
    for (;;)
    {
        usleep(500000);
        uint32_t n = s_written.load(std::memory_order_acquire);
        for (; done != n; done++)
        {
            const Sample& s = s_ring[done % kRing];
            std::fprintf(s_file, "%lld %c %llx", (long long)s.ms, s.translating ? 'T' : '-', (unsigned long long)(s.rip - s_base));
            int32_t keep = s.depth < 40 ? s.depth : 40;
            for (int32_t i = 0; i < keep; i++)
            {
                const MethodInfo* m = s.methods[i];
                std::string& name = names[m];
                if (name.empty() && m)
                {
                    const Il2CppClass* k = m->klass;
                    name = std::string(k->declaringType ? k->declaringType->name : "") + (k->declaringType ? "/" : "") + k->name + "::" + m->name;
                    for (char& c : name)
                    {
                        c = c == ' ' || c == ';' ? '_' : c;
                    }
                }
                std::fprintf(s_file, "%c%s", i ? ';' : ' ', name.c_str());
            }
            std::fputc('\n', s_file);
        }
        std::fflush(s_file);
    }
    return nullptr;
}

void SampleProfiler::Memory(const char* step)
{
    const char* path = std::getenv("HYBRIDCLR_PROFILE");
    if (!path)
    {
        return;
    }
    long kb = 0;
    if (FILE* f = std::fopen("/proc/self/smaps_rollup", "r"))
    {
        char line[256];
        while (std::fgets(line, sizeof(line), f))
        {
            if (std::sscanf(line, "Anonymous: %ld kB", &kb) == 1)
            {
                break;
            }
        }
        std::fclose(f);
    }
    if (FILE* f = std::fopen((std::string(path) + ".mem").c_str(), "a"))
    {
        std::fprintf(f, "%s %.1f MB\n", step, kb / 1024.0);
        std::fclose(f);
    }
}

void SampleProfiler::Start()
{
    const char* path = std::getenv("HYBRIDCLR_PROFILE");
    if (!path || s_file || syscall(SYS_gettid) != getpid())
    {
        return;
    }
    s_file = std::fopen(path, "w");
    if (!s_file)
    {
        return;
    }
    Dl_info info;
    s_base = dladdr((void*)&SampleProfiler::Start, &info) ? (uintptr_t)info.dli_fbase : 0;
    s_ring = (Sample*)std::calloc(kRing, sizeof(Sample));
    s_state = &InterpreterModule::GetCurrentThreadMachineState();
    struct sigaction sa = {};
    sa.sa_sigaction = OnSample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
    sigaction(SIGPROF, &sa, nullptr);
    pthread_t thread;
    pthread_create(&thread, nullptr, Writer, nullptr);
    sigevent ev = {};
    ev.sigev_notify = SIGEV_THREAD_ID;
    ev.sigev_signo = SIGPROF;
    ev._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    timer_t timer;
    itimerspec every = {{0, 1000000}, {0, 1000000}};
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == 0)
    {
        timer_settime(timer, 0, &every, nullptr);
    }
}
} // namespace interpreter
} // namespace hybridclr
#endif
