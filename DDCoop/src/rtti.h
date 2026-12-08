#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ddc {

// One vtable belonging to one class. `slots` are absolute function addresses.
struct VTable {
    void** table = nullptr;      // address of slot 0 (what an object's vptr holds)
    uint32_t this_offset = 0;    // offset of this subobject within the complete object
    std::vector<void*> slots;
};

struct ClassInfo {
    std::string name;            // demangled, e.g. "Battle::GameControlMessageProcessor"
    std::string mangled;         // e.g. ".?AVGameControlMessageProcessor@Battle@@"
    std::vector<VTable> vtables;
};

// Scans the main module's RTTI at runtime and builds a name -> class map.
// This is deliberately done at runtime rather than baking in RVAs: Darkest.exe
// gets patched (the Aug 2026 build moved everything when OpenSSL was upgraded),
// and class names are stable where addresses are not.
class RttiIndex {
public:
    bool Build();

    const ClassInfo* Find(const std::string& name) const;
    // Primary vtable (this_offset == 0) of a class, or nullptr.
    const VTable* PrimaryVTable(const std::string& name) const;

    size_t class_count() const { return classes_.size(); }
    size_t vtable_count() const { return vtable_count_; }
    uintptr_t module_base() const { return base_; }

    // Every class whose name contains `needle` (case sensitive).
    std::vector<const ClassInfo*> Search(const std::string& needle) const;

private:
    uintptr_t base_ = 0;
    size_t vtable_count_ = 0;
    std::unordered_map<std::string, ClassInfo> classes_;
};

// ".?AVGameControlMessageProcessor@Battle@@" -> "Battle::GameControlMessageProcessor"
std::string DemangleRttiName(const char* mangled);

} // namespace ddc
