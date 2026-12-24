// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.
#pragma once

#include "../CommonDef.h"

namespace hybridclr
{
namespace interpreter
{
// Linux test players only: HYBRIDCLR_PROFILE=<file> writes a sample of the main thread's interpreted call stack every millisecond, one per line:
// milliseconds, what the runtime was doing (T = translating a method, - = running), the native address, the methods from the outermost inwards.
class SampleProfiler
{
  public:
#if defined(__linux__) && !defined(__ANDROID__)
    static void Start();
    // a line with the process's own memory (Linux: Anonymous of smaps_rollup), to see what a step of loading costs
    static void Memory(const char* step);
    static volatile int s_translating;
    struct Translating
    {
        Translating() { ++s_translating; }
        ~Translating() { --s_translating; }
    };
#else
    static void Start() {}
    static void Memory(const char*) {}
    struct Translating
    {
        Translating() {}
    };
#endif
};
} // namespace interpreter
} // namespace hybridclr
