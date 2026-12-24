// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.

#include "StructMarshaler.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

#include "gc/WriteBarrier.h"
#include "metadata/FieldLayout.h"
#include "os/Mutex.h"
#include "utils/StringUtils.h"
#include "vm/Array.h"
#include "vm/Class.h"
#include "vm/Exception.h"
#include "vm/MarshalAlloc.h"
#include "vm/MetadataLock.h"
#include "vm/String.h"
#include "vm/Type.h"

#include "InterpreterImage.h"
#include "MetadataModule.h"
#include "MetadataUtil.h"

namespace hybridclr
{
namespace metadata
{
// ECMA-335 II.23.4 and System.Runtime.InteropServices.UnmanagedType
enum NativeType : uint32_t
{
    NATIVE_BOOL = 0x02,
    NATIVE_I1 = 0x03,
    NATIVE_U1 = 0x04,
    NATIVE_I2 = 0x05,
    NATIVE_U2 = 0x06,
    NATIVE_LPSTR = 0x14,
    NATIVE_LPWSTR = 0x15,
    NATIVE_LPTSTR = 0x16,
    NATIVE_BYVALTSTR = 0x17,
    NATIVE_BYVALARRAY = 0x1e,
    NATIVE_VARIANTBOOL = 0x25,
    NATIVE_LPUTF8STR = 0x30,
    NATIVE_NONE = 0x50, // (also what an array without an element type records)
};

struct MarshalSpec
{
    uint32_t type = NATIVE_NONE;
    uint32_t count = 0;
    uint32_t element = NATIVE_NONE;
};

struct Layout;

struct Shape
{
    enum Kind : uint8_t
    {
        COPY,        // the same bytes on both sides
        BOOL,        // managed 1 byte, native size bytes, true = 1
        VARIANTBOOL, // true = -1
        CHAR8,       // a char as one byte
        STRUCT,      // another table
        COMPILED,    // a struct of a compiled assembly, with IL2CPP's own functions
        FIXEDSTRING,
        STRINGPTR,
        FIXEDARRAY,
    };
    Kind kind = COPY;
    bool wide = false; // UTF-16 characters
    int32_t size = 0;  // native bytes, of the whole field
    int32_t align = 1;
    int32_t managedSize = 0;
    int32_t count = 0; // elements or characters
    Il2CppClass* klass = nullptr;
    const Layout* layout = nullptr;
    Shape* element = nullptr;
};

struct FieldShape
{
    int32_t managed;
    int32_t native;
    Shape shape;
};

struct Layout
{
    bool valid = false;
    bool sameBytes = false; // a plain copy does it
    int32_t size = 0;
    int32_t align = 1;
    std::vector<FieldShape> fields;
};

static std::unordered_map<const Il2CppClass*, Layout*> s_layouts;

static const Layout* GetLayout(Il2CppClass* klass);

static MarshalSpec ReadSpec(const FieldInfo* field)
{
    MarshalSpec spec;
    InterpreterImage* image = MetadataModule::GetImage(field->parent);
    uint32_t blob = image ? image->GetFieldMarshalBlob(field->token) : 0;
    if (!blob)
    {
        return spec;
    }
    BlobReader reader = image->GetBlobReaderByRawIndex(blob);
    uint32_t end = reader.GetLength();
    if (end == 0)
    {
        return spec;
    }
    spec.type = reader.ReadCompressedUint32();
    if ((spec.type == NATIVE_BYVALTSTR || spec.type == NATIVE_BYVALARRAY) && !reader.IsEmpty())
    {
        spec.count = reader.ReadCompressedUint32();
        if (!reader.IsEmpty())
        {
            spec.element = reader.ReadCompressedUint32();
        }
    }
    return spec;
}

static bool MakeShape(const Il2CppType* type, uint32_t native, const MarshalSpec* spec, bool wide, Shape& shape)
{
    using il2cpp::metadata::FieldLayout;
    if (type->byref)
    {
        return false;
    }
    Il2CppClass* klass = il2cpp::vm::Class::FromIl2CppType(type);
    shape.klass = klass;
    if (klass->enumtype)
    {
        type = il2cpp::vm::Class::GetEnumBaseType(klass);
    }
    switch (type->type)
    {
    case IL2CPP_TYPE_BOOLEAN:
        shape.managedSize = 1;
        shape.kind = native == NATIVE_VARIANTBOOL ? Shape::VARIANTBOOL : Shape::BOOL;
        shape.size = shape.align = native == NATIVE_I1 || native == NATIVE_U1 ? 1 : (native == NATIVE_VARIANTBOOL ? 2 : 4);
        return native == NATIVE_NONE || native == NATIVE_BOOL || native == NATIVE_I1 || native == NATIVE_U1 || native == NATIVE_VARIANTBOOL;
    case IL2CPP_TYPE_CHAR:
        shape.managedSize = 2;
        if (native == NATIVE_I1 || native == NATIVE_U1 || (native == NATIVE_NONE && !wide))
        {
            shape.kind = Shape::CHAR8;
            shape.size = shape.align = 1;
            return true;
        }
        shape.size = shape.align = 2;
        return true;
    case IL2CPP_TYPE_I1:
    case IL2CPP_TYPE_U1:
    case IL2CPP_TYPE_I2:
    case IL2CPP_TYPE_U2:
    case IL2CPP_TYPE_I4:
    case IL2CPP_TYPE_U4:
    case IL2CPP_TYPE_I8:
    case IL2CPP_TYPE_U8:
    case IL2CPP_TYPE_R4:
    case IL2CPP_TYPE_R8:
    case IL2CPP_TYPE_I:
    case IL2CPP_TYPE_U:
    case IL2CPP_TYPE_PTR:
    case IL2CPP_TYPE_FNPTR:
    {
        il2cpp::metadata::SizeAndAlignment sa = FieldLayout::GetTypeSizeAndAlignment(type);
        shape.size = shape.align = shape.managedSize = (int32_t)sa.size;
        return true;
    }
    case IL2CPP_TYPE_STRING:
        shape.managedSize = PTR_SIZE;
        shape.wide = wide;
        if (native == NATIVE_BYVALTSTR)
        {
            shape.kind = Shape::FIXEDSTRING;
            shape.count = spec ? (int32_t)spec->count : 0;
            shape.align = wide ? 2 : 1;
            shape.size = shape.count * shape.align;
            return shape.count > 0;
        }
        shape.kind = Shape::STRINGPTR;
        shape.size = shape.align = PTR_SIZE;
        if (native == NATIVE_LPWSTR || native == NATIVE_LPSTR || native == NATIVE_LPUTF8STR)
        {
            shape.wide = native == NATIVE_LPWSTR;
        }
        else if (native != NATIVE_NONE && native != NATIVE_LPTSTR)
        {
            return false;
        }
        return true;
    case IL2CPP_TYPE_SZARRAY:
    {
        if (native != NATIVE_BYVALARRAY || !spec)
        {
            return false;
        }
        shape.kind = Shape::FIXEDARRAY;
        shape.managedSize = PTR_SIZE;
        shape.count = spec->count ? (int32_t)spec->count : 1;
        shape.element = new (HYBRIDCLR_MALLOC_ZERO(sizeof(Shape))) Shape();
        if (!MakeShape(type->data.type, spec->element, nullptr, wide, *shape.element))
        {
            return false;
        }
        shape.align = shape.element->align;
        shape.size = shape.element->size * shape.count;
        return true;
    }
    case IL2CPP_TYPE_VALUETYPE:
    {
        il2cpp::vm::Class::Init(klass);
        shape.managedSize = (int32_t)(klass->instance_size - sizeof(Il2CppObject));
        if (IsInterpreterType(klass))
        {
            const Layout* layout = GetLayout(klass);
            if (!layout || !layout->valid)
            {
                return false;
            }
            shape.kind = layout->sameBytes ? Shape::COPY : Shape::STRUCT;
            shape.layout = layout;
            shape.size = layout->size;
            shape.align = layout->align;
            return true;
        }
        if (klass->native_size <= 0)
        {
            return false;
        }
        shape.size = klass->native_size;
        shape.align = klass->minimumAlignment;
        if (klass->interopData && klass->interopData->pinvokeMarshalToNativeFunction && klass->interopData->pinvokeMarshalFromNativeFunction)
        {
            shape.kind = Shape::COMPILED;
            return true;
        }
        return klass->is_blittable;
    }
    default:
        return false; // an object, a class, a delegate, a generic instance
    }
}

static bool FillLayout(Il2CppClass* klass, Layout& layout)
{
    if (!(klass->flags & (TYPE_ATTRIBUTE_SEQUENTIAL_LAYOUT | TYPE_ATTRIBUTE_EXPLICIT_LAYOUT)))
    {
        return false;
    }
    bool isExplicit = (klass->flags & TYPE_ATTRIBUTE_EXPLICIT_LAYOUT) != 0;
    InterpreterImage* image = MetadataModule::GetImage(klass);
    TbClassLayout classLayout = image->GetClassLayout((Il2CppMetadataTypeHandle)klass->typeMetadataHandle);
    int32_t pack = classLayout.packingSize ? classLayout.packingSize : 8;
    bool wide = (klass->flags & TYPE_ATTRIBUTE_STRING_FORMAT_MASK) == TYPE_ATTRIBUTE_UNICODE_CLASS;
    int32_t end = 0;
    bool isValueType = IS_CLASS_VALUE_TYPE(klass);
    if (!isValueType && klass->parent && klass->parent != il2cpp_defaults.object_class)
    {
        if (!IsInterpreterType(klass->parent))
        {
            return false;
        }
        const Layout* parent = GetLayout(klass->parent);
        if (!parent || !parent->valid)
        {
            return false;
        }
        layout.fields = parent->fields;
        layout.align = parent->align;
        end = parent->size;
    }
    void* iter = nullptr;
    bool same = isValueType;
    while (FieldInfo* field = il2cpp::vm::Class::GetFields(klass, &iter))
    {
        if (!IsInstanceField(field->type))
        {
            continue;
        }
        MarshalSpec spec = ReadSpec(field);
        FieldShape out = {};
        if (!MakeShape(field->type, spec.type, &spec, wide, out.shape))
        {
            return false;
        }
        out.managed = field->offset - (isValueType ? (int32_t)sizeof(Il2CppObject) : 0);
        int32_t align = std::min(out.shape.align, pack);
        out.native = isExplicit ? field->offset - (int32_t)sizeof(Il2CppObject) : (end + align - 1) / align * align;
        end = std::max(end, out.native + out.shape.size);
        layout.align = std::max(layout.align, align);
        same &= out.shape.kind == Shape::COPY && out.shape.size == out.shape.managedSize && out.managed == out.native;
        layout.fields.push_back(out);
    }
    layout.size = (std::max(end, 1) + layout.align - 1) / layout.align * layout.align;
    layout.size = std::max(layout.size, (int32_t)classLayout.classSize);
    int32_t inlineLength = image->GetInlineArrayLength((Il2CppMetadataTypeHandle)klass->typeMetadataHandle);
    if (inlineLength > 0)
    {
        if (!same)
        {
            return false;
        }
        layout.size *= inlineLength;
    }
    layout.sameBytes = same && layout.size == (int32_t)(klass->instance_size - sizeof(Il2CppObject));
    return layout.sameBytes || inlineLength <= 0;
}

static const Layout* GetLayout(Il2CppClass* klass)
{
    il2cpp::os::FastAutoLock lock(&il2cpp::vm::g_MetadataLock);
    auto it = s_layouts.find(klass);
    if (it != s_layouts.end())
    {
        return it->second;
    }
    il2cpp::vm::Class::Init(klass);
    Layout* layout = new (HYBRIDCLR_MALLOC_ZERO(sizeof(Layout))) Layout();
    s_layouts[klass] = layout; // (a struct cannot contain itself; a second look finds "not valid")
    layout->valid = FillLayout(klass, *layout);
    return layout;
}

static void Store(void* managed, Il2CppObject* value)
{
    il2cpp::gc::WriteBarrier::GenericStore((void**)managed, (void*)value);
}

static void LayoutToNative(const Layout& layout, const uint8_t* managed, uint8_t* native);
static void LayoutFromNative(const Layout& layout, const uint8_t* native, uint8_t* managed);
static void LayoutFree(const Layout& layout, uint8_t* native);

static void ToNative(const Shape& s, const uint8_t* managed, uint8_t* native)
{
    switch (s.kind)
    {
    case Shape::COPY:
        std::memcpy(native, managed, s.size);
        break;
    case Shape::BOOL:
        if (s.size == 4)
        {
            int32_t v = *managed != 0;
            std::memcpy(native, &v, 4);
        }
        else
        {
            *native = *managed != 0;
        }
        break;
    case Shape::VARIANTBOOL:
    {
        int16_t v = *managed ? -1 : 0;
        std::memcpy(native, &v, 2);
        break;
    }
    case Shape::CHAR8:
    {
        Il2CppChar c;
        std::memcpy(&c, managed, 2);
        *native = c < 0x80 ? (uint8_t)c : (uint8_t)'?';
        break;
    }
    case Shape::STRUCT:
        LayoutToNative(*s.layout, managed, native);
        break;
    case Shape::COMPILED:
        s.klass->interopData->pinvokeMarshalToNativeFunction((void*)managed, native);
        break;
    case Shape::FIXEDSTRING:
    {
        Il2CppString* str = *(Il2CppString* const*)managed;
        if (!str)
        {
            break;
        }
        if (s.wide)
        {
            std::memcpy(native, str->chars, std::min(str->length, s.count - 1) * 2);
        }
        else
        {
            std::string utf8 = il2cpp::utils::StringUtils::Utf16ToUtf8Exact(str->chars, (size_t)str->length);
            size_t n = std::min(utf8.size(), (size_t)s.count - 1);
            while (n > 0 && n < utf8.size() && ((uint8_t)utf8[n] & 0xc0) == 0x80)
            {
                n--; // (no half character)
            }
            std::memcpy(native, utf8.data(), n);
        }
        break;
    }
    case Shape::STRINGPTR:
    {
        Il2CppString* str = *(Il2CppString* const*)managed;
        void* copy = nullptr;
        if (str)
        {
            int32_t length = str->length;
            if (s.wide)
            {
                copy = il2cpp::vm::MarshalAlloc::Allocate((length + 1) * 2);
                std::memcpy(copy, str->chars, length * 2);
                ((Il2CppChar*)copy)[length] = 0;
            }
            else
            {
                std::string utf8 = il2cpp::utils::StringUtils::Utf16ToUtf8Exact(str->chars, (size_t)length);
                copy = il2cpp::vm::MarshalAlloc::Allocate(utf8.size() + 1);
                std::memcpy(copy, utf8.c_str(), utf8.size() + 1);
            }
        }
        std::memcpy(native, &copy, sizeof(copy));
        break;
    }
    case Shape::FIXEDARRAY:
    {
        Il2CppArray* array = *(Il2CppArray* const*)managed;
        if (!array)
        {
            break; // (zeros)
        }
        if ((int32_t)il2cpp::vm::Array::GetLength(array) < s.count)
        {
            il2cpp::vm::Exception::Raise(il2cpp::vm::Exception::GetArgumentException(
                nullptr, "Type could not be marshaled because the length of an embedded array instance does not match the declared length in the layout."));
        }
        const Shape& e = *s.element;
        int32_t stride = il2cpp::vm::Array::GetElementSize(((Il2CppObject*)array)->klass);
        const uint8_t* from = (const uint8_t*)il2cpp::vm::Array::GetFirstElementAddress(array);
        if (e.kind == Shape::COPY && stride == e.size)
        {
            std::memcpy(native, from, (size_t)s.size);
            break;
        }
        for (int32_t i = 0; i < s.count; i++)
        {
            ToNative(e, from + (size_t)i * stride, native + (size_t)i * e.size);
        }
        break;
    }
    }
}

static void FromNative(const Shape& s, const uint8_t* native, uint8_t* managed)
{
    switch (s.kind)
    {
    case Shape::COPY:
        std::memcpy(managed, native, s.size);
        break;
    case Shape::BOOL:
    case Shape::VARIANTBOOL:
    {
        uint8_t v = 0;
        for (int32_t i = 0; i < s.size; i++)
        {
            v |= native[i];
        }
        *managed = v != 0;
        break;
    }
    case Shape::CHAR8:
    {
        Il2CppChar c = *native < 0x80 ? *native : 0xfffd;
        std::memcpy(managed, &c, 2);
        break;
    }
    case Shape::STRUCT:
        LayoutFromNative(*s.layout, native, managed);
        break;
    case Shape::COMPILED:
        s.klass->interopData->pinvokeMarshalFromNativeFunction((void*)native, managed);
        break;
    case Shape::FIXEDSTRING:
    {
        int32_t n = 0;
        if (s.wide)
        {
            std::vector<Il2CppChar> chars((size_t)s.count); // (the source may lie at an odd address)
            std::memcpy(chars.data(), native, (size_t)s.size);
            while (n < s.count && chars[n])
            {
                n++;
            }
            Store(managed, (Il2CppObject*)il2cpp::vm::String::NewUtf16(chars.data(), n));
        }
        else
        {
            while (n < s.count && native[n])
            {
                n++;
            }
            Store(managed, (Il2CppObject*)il2cpp::vm::String::NewLen((const char*)native, n));
        }
        break;
    }
    case Shape::STRINGPTR:
    {
        void* from;
        std::memcpy(&from, native, sizeof(from));
        Il2CppString* str = nullptr;
        if (from && s.wide)
        {
            str = il2cpp::vm::String::NewUtf16((const Il2CppChar*)from, (int32_t)il2cpp::utils::StringUtils::StrLen((const Il2CppChar*)from));
        }
        else if (from)
        {
            str = il2cpp::vm::String::New((const char*)from);
        }
        Store(managed, (Il2CppObject*)str);
        break;
    }
    case Shape::FIXEDARRAY:
    {
        const Shape& e = *s.element;
        Il2CppArray* array = il2cpp::vm::Array::NewSpecific(s.klass, s.count);
        Store(managed, (Il2CppObject*)array); // (first: from here on the collector sees it)
        int32_t stride = il2cpp::vm::Array::GetElementSize(s.klass);
        uint8_t* to = (uint8_t*)il2cpp::vm::Array::GetFirstElementAddress(array);
        if (e.kind == Shape::COPY && stride == e.size)
        {
            std::memcpy(to, native, (size_t)s.size);
            break;
        }
        for (int32_t i = 0; i < s.count; i++)
        {
            FromNative(e, native + (size_t)i * e.size, to + (size_t)i * stride);
        }
        break;
    }
    }
}

static void Free(const Shape& s, uint8_t* native)
{
    switch (s.kind)
    {
    case Shape::STRUCT:
        LayoutFree(*s.layout, native);
        break;
    case Shape::COMPILED:
        if (s.klass->interopData->pinvokeMarshalCleanupFunction)
        {
            s.klass->interopData->pinvokeMarshalCleanupFunction(native);
        }
        break;
    case Shape::STRINGPTR:
    {
        void* p;
        std::memcpy(&p, native, sizeof(p));
        il2cpp::vm::MarshalAlloc::Free(p);
        std::memset(native, 0, sizeof(p));
        break;
    }
    case Shape::FIXEDARRAY:
        if (s.element->kind == Shape::STRUCT || s.element->kind == Shape::COMPILED || s.element->kind == Shape::STRINGPTR)
        {
            for (int32_t i = 0; i < s.count; i++)
            {
                Free(*s.element, native + (size_t)i * s.element->size);
            }
        }
        break;
    default:
        break;
    }
}

static void LayoutToNative(const Layout& layout, const uint8_t* managed, uint8_t* native)
{
    if (layout.sameBytes)
    {
        std::memcpy(native, managed, (size_t)layout.size);
        return;
    }
    for (const FieldShape& f : layout.fields)
    {
        ToNative(f.shape, managed + f.managed, native + f.native);
    }
}

static void LayoutFromNative(const Layout& layout, const uint8_t* native, uint8_t* managed)
{
    if (layout.sameBytes)
    {
        std::memcpy(managed, native, (size_t)layout.size);
        return;
    }
    for (const FieldShape& f : layout.fields)
    {
        FromNative(f.shape, native + f.native, managed + f.managed);
    }
}

static void LayoutFree(const Layout& layout, uint8_t* native)
{
    for (const FieldShape& f : layout.fields)
    {
        Free(f.shape, native + f.native);
    }
}

bool StructMarshaler::Handles(const Il2CppClass* klass)
{
    return IsInterpreterType(klass) && !klass->enumtype && !klass->generic_class && !klass->is_generic &&
           (klass->byval_arg.type == IL2CPP_TYPE_VALUETYPE || klass->byval_arg.type == IL2CPP_TYPE_CLASS);
}

int32_t StructMarshaler::SizeOf(Il2CppClass* klass)
{
    const Layout* layout = GetLayout(klass);
    return layout->valid ? layout->size : -1;
}

bool StructMarshaler::ToNative(Il2CppClass* klass, const void* managed, void* native)
{
    const Layout* layout = GetLayout(klass);
    if (!layout->valid)
    {
        return false;
    }
    std::memset(native, 0, (size_t)layout->size);
    LayoutToNative(*layout, (const uint8_t*)managed, (uint8_t*)native);
    return true;
}

bool StructMarshaler::FromNative(Il2CppClass* klass, const void* native, void* managed)
{
    const Layout* layout = GetLayout(klass);
    if (!layout->valid)
    {
        return false;
    }
    LayoutFromNative(*layout, (const uint8_t*)native, (uint8_t*)managed);
    return true;
}

bool StructMarshaler::Free(Il2CppClass* klass, void* native)
{
    const Layout* layout = GetLayout(klass);
    if (!layout->valid)
    {
        return false;
    }
    LayoutFree(*layout, (uint8_t*)native);
    return true;
}
} // namespace metadata
} // namespace hybridclr
