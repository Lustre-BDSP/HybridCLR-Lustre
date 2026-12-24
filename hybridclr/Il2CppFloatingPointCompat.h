// Copyright (c) 2026 mmm1h. Licensed under the MIT license in the repository root.
#pragma once

#include <limits>
#include <type_traits>
#include "codegen/il2cpp-codegen.h"

#if HYBRIDCLR_UNITY_VERSION >= 70000000
// Floating point to integer as .NET 9 and later do it on every processor, because the interpreted assemblies are the ones that run on .NET on the
// desktop: not a number gives 0, a value out of range the nearest one, and types below 32 bits go through int32. IL2CPP's own rule for compiled
// code differs between x64 (the smallest value) and ARM.
template<typename T>
inline T HybridClrSaturate(double value)
{
    static_assert(sizeof(T) >= sizeof(int32_t), "through int32_t");
    const double limit = std::is_signed<T>::value ? (sizeof(T) == 8 ? 9223372036854775808.0 : 2147483648.0) : (sizeof(T) == 8 ? 18446744073709551616.0 : 4294967296.0);
    if (value >= limit)
    {
        return std::numeric_limits<T>::max();
    }
    if (std::is_signed<T>::value)
    {
        return value > -limit - 1.0 ? (T)value : value == value ? std::numeric_limits<T>::min() : 0;
    }
    return value > 0.0 ? (T)value : 0;
}

template<typename T>
inline T il2cpp_codegen_cast_double_to_int(double value)
{
    typedef typename std::conditional<(sizeof(T) < sizeof(int32_t)), int32_t, T>::type Wide;
    return (T)HybridClrSaturate<Wide>(value);
}

template<typename TInput, typename TOutput, typename TFloat>
inline TOutput il2cpp_codegen_cast_floating_point(TFloat value)
{
    return (TOutput)il2cpp_codegen_cast_double_to_int<TInput>((double)value);
}
#endif
