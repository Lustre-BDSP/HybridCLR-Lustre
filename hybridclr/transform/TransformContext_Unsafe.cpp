// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.

// Methods whose body in the class library is only "throw new PlatformNotSupportedException()" or a call of itself: every .NET runtime puts
// its own code there. C# compiles inline arrays, `params` spans, collection expressions and much of the library's generic code into them.

#include "TransformContext.h"
#include "Transform.h"
#include "CopyRemover.h"

#include "metadata/GenericMetadata.h"
#include "vm/Class.h"
#include "vm/Exception.h"
#include "vm/String.h"
#include "vm/Field.h"
#include "vm/PlatformInvoke.h"
#include "vm/Reflection.h"
#include "vm/Image.h"
#include "vm/Type.h"
#include "vm/GenericClass.h"
#include "utils/StringUtils.h"
#include "utils/StringView.h"

#include "../metadata/MethodBodyCache.h"
#include "../interpreter/InterpreterUtil.h"

using namespace hybridclr::interpreter;
using namespace hybridclr::metadata;

namespace hybridclr
{
namespace transform
{

#define UnsafeAddIR(varName, typeName)                                       \
    IR##typeName* varName = GetPool().AllocIR<IR##typeName>();               \
    varName->type = HiOpcodeEnum::typeName;                                  \
    AddInst(varName);

// the address on top of the stack -> what it points to
void TransformContext::AddLoadObject(Il2CppClass* klass)
{
    uint16_t slot = (uint16_t)GetEvalStackTopOffset();
    LocationDescInfo desc = ComputLocationDescInfo(&klass->byval_arg);
    HiOpcodeEnum op;
    switch (desc.type)
    {
    case LocationDescType::I1:
        op = HiOpcodeEnum::LdindVarVar_i1;
        break;
    case LocationDescType::U1:
        op = HiOpcodeEnum::LdindVarVar_u1;
        break;
    case LocationDescType::I2:
        op = HiOpcodeEnum::LdindVarVar_i2;
        break;
    case LocationDescType::U2:
        op = HiOpcodeEnum::LdindVarVar_u2;
        break;
    case LocationDescType::I4:
        op = HiOpcodeEnum::LdindVarVar_i4;
        break;
    case LocationDescType::I8:
        op = HiOpcodeEnum::LdindVarVar_i8;
        break;
    case LocationDescType::Ref:
        op = HiOpcodeEnum::LdobjVarVar_ref;
        break;
    default:
        op = HiOpcodeEnum::LdobjVarVar_n_4;
        break;
    }
    if (op == HiOpcodeEnum::LdobjVarVar_n_4)
    {
        UnsafeAddIR(ir, LdobjVarVar_n_4);
        ir->dst = ir->src = slot;
        ir->size = GetTypeValueSize(klass);
    }
    else
    {
        UnsafeAddIR(ir, LdindVarVar_i4);
        ir->type = op;
        ir->dst = ir->src = slot;
    }
    PopStack();
    PushStackByType(&klass->byval_arg);
}

// address, value -> nothing
void TransformContext::AddStoreObject(Il2CppClass* klass)
{
    uint16_t dst = (uint16_t)GetEvalStackOffset_2();
    uint16_t src = (uint16_t)GetEvalStackOffset_1();
    if (!IS_CLASS_VALUE_TYPE(klass))
    {
        UnsafeAddIR(ir, StobjVarVar_ref);
        ir->dst = dst;
        ir->src = src;
    }
    else if (HYBRIDCLR_ENABLE_WRITE_BARRIERS && klass->has_references)
    {
        UnsafeAddIR(ir, StobjVarVar_WriteBarrier_n_4);
        ir->dst = dst;
        ir->src = src;
        ir->size = GetTypeValueSize(klass);
    }
    else
    {
        UnsafeAddIR(ir, StobjVarVar_n_4);
        ir->dst = dst;
        ir->src = src;
        ir->size = GetTypeValueSize(klass);
    }
    PopStackN(2);
}

bool TransformContext::TryAddUnsafeInstruments(const MethodInfo* method)
{
    Il2CppClass* declaring = method->klass;
    if (std::strcmp(declaring->namespaze, "System.Runtime.CompilerServices"))
    {
        return false;
    }
    bool isUnsafe = !std::strcmp(declaring->name, "Unsafe");
    if (!isUnsafe && std::strcmp(declaring->name, "RuntimeHelpers"))
    {
        return false;
    }
    const char* name = method->name;
    const Il2CppGenericInst* inst = method->genericMethod ? method->genericMethod->context.method_inst : nullptr;
    Il2CppClass* type = inst && inst->type_argc > 0 ? il2cpp::vm::Class::FromIl2CppType(inst->type_argv[inst->type_argc - 1]) : nullptr;
    if (type)
    {
        il2cpp::vm::Class::Init(type);
    }
    auto is = [name](const char* s) { return !std::strcmp(name, s); };

    if (!isUnsafe)
    {
        if (type && is("IsReferenceOrContainsReferences"))
        {
            CreateAddInst_ldc4(!IS_CLASS_VALUE_TYPE(type) || type->has_references, EvalStackReduceDataType::I4);
            return true;
        }
        if (type && is("IsBitwiseEquatable"))
        {
            // (only allows a faster way)
            CreateAddInst_ldc4(0, EvalStackReduceDataType::I4);
            return true;
        }
        return false;
    }

    // Add_binop steps over its own IL instruction
    auto arithmetic = [this](HiOpcodeEnum op)
    {
        Add_binop((HiOpcodeEnum)0, op, (HiOpcodeEnum)0, (HiOpcodeEnum)0);
        ip--;
    };
    auto compare = [this](HiOpcodeEnum op)
    {
        Add_compare((HiOpcodeEnum)0, op, (HiOpcodeEnum)0, (HiOpcodeEnum)0);
    };
    auto asPointer = [this]
    {
        PopStack();
        PushStackByReduceType(NATIVE_INT_REDUCE_TYPE);
    };

    if (is("As") || is("AsRef") || is("AsPointer"))
    {
        // a reference stays the reference it was; only its type changes
        if (method->parameters_count != 1)
        {
            return false;
        }
        asPointer();
        return true;
    }
    if (is("Add") || is("Subtract"))
    {
        CreateAddInst_ldc8(IS_CLASS_VALUE_TYPE(type) ? GetTypeValueSize(type) : PTR_SIZE, EvalStackReduceDataType::I8);
        arithmetic(HiOpcodeEnum::BinOpVarVarVar_Mul_i8);
        arithmetic(name[0] == 'A' ? HiOpcodeEnum::BinOpVarVarVar_Add_i8 : HiOpcodeEnum::BinOpVarVarVar_Sub_i8);
        return true;
    }
    if (is("AddByteOffset"))
    {
        arithmetic(HiOpcodeEnum::BinOpVarVarVar_Add_i8);
        return true;
    }
    if (is("SubtractByteOffset"))
    {
        arithmetic(HiOpcodeEnum::BinOpVarVarVar_Sub_i8);
        return true;
    }
    if (is("ByteOffset"))
    {
        // target - origin
        arithmetic(HiOpcodeEnum::BinOpVarVarVar_Sub_i8);
        UnsafeAddIR(ir, UnaryOpVarVar_Neg_i8);
        ir->dst = ir->src = GetEvalStackTopOffset();
        return true;
    }
    if (is("AreSame"))
    {
        compare(HiOpcodeEnum::CompOpVarVarVar_Ceq_i8);
        return true;
    }
    if (is("IsAddressGreaterThan"))
    {
        compare(HiOpcodeEnum::CompOpVarVarVar_CgtUn_i8);
        return true;
    }
    if (is("IsAddressLessThan"))
    {
        compare(HiOpcodeEnum::CompOpVarVarVar_CltUn_i8);
        return true;
    }
    if (is("IsNullRef"))
    {
        CreateAddInst_ldc8(0, EvalStackReduceDataType::I8);
        compare(HiOpcodeEnum::CompOpVarVarVar_Ceq_i8);
        return true;
    }
    if (is("NullRef"))
    {
        CreateAddInst_ldc8(0, NATIVE_INT_REDUCE_TYPE);
        return true;
    }
    if (is("SizeOf"))
    {
        CreateAddInst_ldc4(IS_CLASS_VALUE_TYPE(type) ? GetTypeValueSize(type) : PTR_SIZE, EvalStackReduceDataType::I4);
        return true;
    }
    if (is("SkipInit"))
    {
        PopStack();
        return true;
    }
    if (is("Read") || is("ReadUnaligned"))
    {
        AddLoadObject(type);
        return true;
    }
    if (is("Write") || is("WriteUnaligned"))
    {
        AddStoreObject(type);
        return true;
    }
    if (is("Copy") && method->parameters_count == 2)
    {
        AddLoadObject(type);
        AddStoreObject(type);
        return true;
    }
    if (is("BitCast"))
    {
        Il2CppClass* from = il2cpp::vm::Class::FromIl2CppType(inst->type_argv[0]);
        uint32_t size = GetTypeValueSize(type);
        if ((uint32_t)GetTypeValueSize(from) != size || (size != 4 && size != 8))
        {
            return false;
        }
        // (the same bits in the same slot)
        PopStack();
        PushStackByType(&type->byval_arg);
        return true;
    }
    return false;
}

#undef UnsafeAddIR
} // namespace transform
} // namespace hybridclr
