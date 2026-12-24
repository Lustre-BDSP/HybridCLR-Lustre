// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.
#pragma once

#include "../CommonDef.h"

namespace hybridclr
{
namespace metadata
{
// Marshal.SizeOf, StructureToPtr, PtrToStructure and DestroyStructure for structs and classes of interpreted assemblies. IL2CPP writes this code
// while it compiles; here a table per type, made from the assembly's metadata, says what each field looks like outside.
class StructMarshaler
{
  public:
    // whether the type is this class's business (enums and generic instances are not: the caller's own errors apply)
    static bool Handles(const Il2CppClass* klass);
    // -1: the type has a field that cannot be marshaled, or no fixed layout
    static int32_t SizeOf(Il2CppClass* klass);
    static bool ToNative(Il2CppClass* klass, const void* managed, void* native);
    static bool FromNative(Il2CppClass* klass, const void* native, void* managed);
    static bool Free(Il2CppClass* klass, void* native);
};
} // namespace metadata
} // namespace hybridclr
