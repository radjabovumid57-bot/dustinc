#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace dust {

enum class TypeKind { Void, Bool, Int, Float, Str, Array, Struct, Enum, List, Pointer, Task, Channel, Function };

struct Type;
using Fields = std::vector<std::pair<std::string, const Type*>>;

struct Type {
    TypeKind kind = TypeKind::Void;
    int bits = 0;                  // Int and Float
    bool is_signed = false;        // Int
    const Type* elem = nullptr;    // Array
    std::uint64_t length = 0;      // Array
    std::uint64_t size = 0;        // estimated size in bytes
    std::string name;              // name as shown in messages
    std::string cname;             // C spelling
    Fields fields;                 // Struct
    bool owns = false;             // may hold heap memory, which has to be freed
    std::vector<const Type*> params;  // Function; elem is the result
    bool unique = false;            // holds a Task, which cannot be duplicated
    bool copies = false;           // owns, but "b = a" makes a copy instead of moving
    std::vector<std::pair<std::string, Fields>> variants;  // Enum; the index is the tag

    // The C spelling made fit to be part of a name.
    std::string cname_identifier() const {
        std::string s = cname;
        for (char& c : s)
            if (c == '*') c = 'p';
        return s;
    }

    bool is_int() const { return kind == TypeKind::Int; }
    bool is_number() const { return kind == TypeKind::Int || kind == TypeKind::Float; }
    bool is_aggregate() const {
        return kind == TypeKind::Array || kind == TypeKind::Struct || kind == TypeKind::Enum ||
               kind == TypeKind::List || kind == TypeKind::Task ||
               kind == TypeKind::Channel || kind == TypeKind::Function;
    }
    bool has_payload() const {
        for (const auto& v : variants)
            if (!v.second.empty()) return true;
        return false;
    }
};

}  // namespace dust
