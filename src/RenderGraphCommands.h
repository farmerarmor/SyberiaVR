#pragma once
#include "Il2Cpp.h"

namespace rendergraph {
inline constexpr auto Namespace = "UnityEngine.Experimental.Rendering.RenderGraphModule";
inline constexpr auto CommandType = "UnityEngine.Rendering.CommandBuffer";
using Callback = void(__stdcall*)(int);
using IssueEvent = void(*)(void*, Callback, int);

inline bool FieldAt(void* cls, const char* name, size_t offset, const char* type) {
    auto field = cls ? il::class_get_field_from_name(cls, name) : nullptr;
    return field && !(il::field_get_flags(field) & 0x10) && il::field_get_offset(field) == offset &&
        il::Type(il::field_get_type(field)) == type;
}

inline void* ReferenceAt(const void* object, size_t offset) {
    void* reference{};
    std::memcpy(&reference, static_cast<const char*>(object) + offset, sizeof(reference));
    return reference;
}

// Shared by VRS and GPU timing. The retail managed wrapper is stripped,
// but UnityPlayer still exposes the verified instance icall.
class CommandEvents {
    static constexpr size_t CommandOffset = 0x18, NativeCommandOffset = 0x10;
    void* contextClass{};
    void* commandClass{};
    IssueEvent issue{};

public:
    bool Bind() {
        if (issue)
            return true;
        contextClass = il::Class(Namespace, "RenderGraphContext");
        commandClass = il::Class("UnityEngine.Rendering", "CommandBuffer");
        if (!FieldAt(contextClass, "cmd", CommandOffset, CommandType) ||
            !FieldAt(commandClass, "m_Ptr", NativeCommandOffset, "System.IntPtr"))
            return false;
        const auto unity = reinterpret_cast<uintptr_t>(GetModuleHandleW(L"UnityPlayer.dll"));
        auto target = il::resolve_icall("UnityEngine.Rendering.CommandBuffer::IssuePluginEventInternal");
        constexpr unsigned char entry[]{0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
            0x57, 0x48, 0x83, 0xec, 0x40, 0x41, 0x8b, 0xf8, 0x48, 0x8b, 0xf2};
        if (!unity || !target || reinterpret_cast<uintptr_t>(target) != unity + 0x1383E0 ||
            std::memcmp(target, entry, sizeof(entry)))
            return false;
        issue = reinterpret_cast<IssueEvent>(target);
        return true;
    }

    void* CommandBuffer(void* context) const {
        if (!issue || !context || static_cast<il::Object*>(context)->klass != contextClass)
            return nullptr;
        auto command = ReferenceAt(context, CommandOffset);
        return command && static_cast<il::Object*>(command)->klass == commandClass &&
            ReferenceAt(command, NativeCommandOffset) ? command : nullptr;
    }

    void Enqueue(void* command, Callback callback, int id) const { issue(command, callback, id); }
};

inline CommandEvents events;
}
