// Copyright 2026 Code Philosophy
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

#include "Transform.h"

#include <unordered_set>

#include "TransformContext.h"

#include "../metadata/MethodBodyCache.h"

namespace hybridclr
{
namespace transform
{

// A delegate's Invoke has no IL. It is run as a method when it is itself the target of another delegate (new D2(d1), or a delegate of
// compiled code over an interpreted one). Its body is then: load the arguments, call this delegate's Invoke (kDelegateInvokeSelfToken),
// return. One body for each number of parameters, kept for good like every loaded body.
metadata::MethodBody* GetMethodBodyOrDelegateInvoke(metadata::Image* image, const MethodInfo* methodInfo)
{
    if (!metadata::IsChildTypeOfMulticastDelegate(methodInfo->klass) || std::strcmp(methodInfo->name, "Invoke") != 0)
    {
        return metadata::MethodBodyCache::GetMethodBody(image, methodInfo->token);
    }
    // (transforming holds g_MetadataLock)
    static metadata::MethodBody* s_bodies[256] = {};
    uint32_t argCount = (uint32_t)methodInfo->parameters_count + 1;
    if (argCount > 255)
    {
        return nullptr;
    }
    metadata::MethodBody*& body = s_bodies[argCount];
    if (!body)
    {
        uint32_t codeSize = argCount * 2 + 6;
        byte* code = (byte*)HYBRIDCLR_METADATA_MALLOC(codeSize);
        uint32_t pos = 0;
        for (uint32_t i = 0; i < argCount; i++)
        {
            code[pos++] = 0x0E; // ldarg.s
            code[pos++] = (byte)i;
        }
        code[pos++] = 0x6F; // callvirt
        for (int32_t i = 0; i < 4; i++)
        {
            code[pos++] = (byte)(kDelegateInvokeSelfToken >> (i * 8));
        }
        code[pos++] = 0x2A; // ret
        metadata::MethodBody* newBody = new (HYBRIDCLR_METADATA_MALLOC(sizeof(metadata::MethodBody))) metadata::MethodBody();
        newBody->ilcodes = code;
        newBody->codeSize = codeSize;
        newBody->maxStack = argCount + 1;
        body = newBody;
    }
    return body;
}

InterpMethodInfo* HiTransform::Transform(const MethodInfo* methodInfo)
{
    TemporaryMemoryArena pool;

    metadata::Image* image = metadata::MetadataModule::GetUnderlyingInterpreterImage(methodInfo);
    IL2CPP_ASSERT(image);

    metadata::MethodBodyCache::EnableShrinkMethodBodyCache(false);
    metadata::MethodBody* methodBody = GetMethodBodyOrDelegateInvoke(image, methodInfo);
    if (methodBody == nullptr || methodBody->ilcodes == nullptr)
    {
        TEMP_FORMAT(errMsg, "Method body is null. %s.%s::%s", methodInfo->klass->namespaze, methodInfo->klass->name, methodInfo->name);
        il2cpp::vm::Exception::Raise(il2cpp::vm::Exception::GetExecutionEngineException(errMsg));
    }
    InterpMethodInfo* result = new (HYBRIDCLR_METADATA_MALLOC(sizeof(InterpMethodInfo))) InterpMethodInfo();
    il2cpp::utils::dynamic_array<uint64_t> resolveDatas;
    TransformContext ctx(image, methodInfo, *methodBody, pool, resolveDatas);

    ctx.TransformBody(0, 0, *result);
    metadata::MethodBodyCache::EnableShrinkMethodBodyCache(true);
    return result;
}
} // namespace transform

} // namespace hybridclr
