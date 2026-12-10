#include <mmod/core/unreal_usmap.hpp>

#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <unordered_map>

namespace mmod::unreal {
namespace {

constexpr std::uint16_t kMagic = 0x30C4;
constexpr std::uint8_t kLargeEnums = 3;          // names up to 65535 bytes, enums up to 65535 entries
constexpr std::uint8_t kExplicitEnumValues = 4;  // each enum entry has its value

// The property types a .usmap names (EPropertyType in the tools that read it).
enum : std::uint8_t {
    kByte = 0, kBool, kInt, kFloat, kObject, kName, kDelegate, kDouble, kArray, kStruct, kStr, kText, kInterface,
    kMulticastDelegate, kWeakObject, kLazyObject, kAssetObject, kSoftObject, kUInt64, kUInt32, kUInt16, kInt64,
    kInt16, kInt8, kMap, kSet, kEnum, kFieldPath, kOptional, kUtf8Str, kAnsiStr, kUnknown = 0xFF,
};

std::uint8_t typeCode(const std::string& type) {
    static const std::unordered_map<std::string, std::uint8_t> codes{
        {"ByteProperty", kByte}, {"BoolProperty", kBool}, {"IntProperty", kInt}, {"FloatProperty", kFloat},
        {"ObjectProperty", kObject}, {"ClassProperty", kObject}, {"ObjectPtrProperty", kObject},
        {"ClassPtrProperty", kObject}, {"NameProperty", kName}, {"DelegateProperty", kDelegate},
        {"DoubleProperty", kDouble}, {"ArrayProperty", kArray}, {"StructProperty", kStruct}, {"StrProperty", kStr},
        {"TextProperty", kText}, {"InterfaceProperty", kInterface},
        {"MulticastDelegateProperty", kMulticastDelegate}, {"MulticastInlineDelegateProperty", kMulticastDelegate},
        {"MulticastSparseDelegateProperty", kMulticastDelegate}, {"WeakObjectProperty", kWeakObject},
        {"LazyObjectProperty", kLazyObject}, {"AssetObjectProperty", kAssetObject},
        {"SoftObjectProperty", kSoftObject}, {"SoftClassProperty", kSoftObject}, {"UInt64Property", kUInt64},
        {"UInt32Property", kUInt32}, {"UInt16Property", kUInt16}, {"Int64Property", kInt64},
        {"Int16Property", kInt16}, {"Int8Property", kInt8}, {"MapProperty", kMap}, {"SetProperty", kSet},
        {"EnumProperty", kEnum}, {"FieldPathProperty", kFieldPath}, {"OptionalProperty", kOptional},
        {"Utf8StrProperty", kUtf8Str}, {"AnsiStrProperty", kAnsiStr},
    };
    const auto it = codes.find(type);
    return it == codes.end() ? kUnknown : it->second;
}

const char* typeName(std::uint8_t code) {
    static const char* names[] = {"ByteProperty", "BoolProperty", "IntProperty", "FloatProperty", "ObjectProperty",
                                  "NameProperty", "DelegateProperty", "DoubleProperty", "ArrayProperty",
                                  "StructProperty", "StrProperty", "TextProperty", "InterfaceProperty",
                                  "MulticastDelegateProperty", "WeakObjectProperty", "LazyObjectProperty",
                                  "AssetObjectProperty", "SoftObjectProperty", "UInt64Property", "UInt32Property",
                                  "UInt16Property", "Int64Property", "Int16Property", "Int8Property", "MapProperty",
                                  "SetProperty", "EnumProperty", "FieldPathProperty", "OptionalProperty",
                                  "Utf8StrProperty", "AnsiStrProperty"};
    return code < std::size(names) ? names[code] : "Unknown";
}

std::string shortEnumName(const std::string& name) {
    const auto colons = name.rfind("::");
    return colons == std::string::npos ? name : name.substr(colons + 2);
}

class Writer {
public:
    std::vector<std::uint8_t> body;
    std::vector<std::string> names;

    std::int32_t nameIndex(const std::string& name) {
        const auto [it, added] = index_.emplace(name, static_cast<std::int32_t>(names.size()));
        if (added) names.push_back(name);
        return it->second;
    }
    void u8(std::uint8_t v) { body.push_back(v); }
    void u16(std::uint16_t v) { raw(&v, 2); }
    void i32(std::int32_t v) { raw(&v, 4); }
    void i64(std::int64_t v) { raw(&v, 8); }
    void name(const std::string& n) { i32(nameIndex(n)); }
    void raw(const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        body.insert(body.end(), b, b + n);
    }

private:
    std::unordered_map<std::string, std::int32_t> index_;
};

// One property's type, with what's inside it (an array's elements, a map's keys and values).
void writeType(const Reader& reader, Writer& w, const Property& p, int depth) {
    if (depth > 8) {
        w.u8(kUnknown);
        return;
    }
    if (p.type == "ByteProperty" && p.enum_type) {
        // A byte holding an enum: written as an enum over a byte, so tools show its names.
        w.u8(kEnum);
        w.u8(kByte);
        w.name(reader.object_name(p.enum_type));
        return;
    }
    const std::uint8_t code = typeCode(p.type);
    w.u8(code);
    auto inner = [&](Address field) {
        if (field && reader.looks_like_property(field)) {
            writeType(reader, w, reader.read_property(field), depth + 1);
        } else {
            w.u8(kUnknown);
        }
    };
    switch (code) {
    case kEnum: {
        // FEnumProperty: { FNumericProperty* UnderlyingProp; UEnum* Enum }: the number it's kept in.
        inner(p.underlying);
        w.name(p.enum_type ? reader.object_name(p.enum_type) : std::string());
        break;
    }
    case kStruct: w.name(p.struct_type ? reader.object_name(p.struct_type) : std::string()); break;
    case kArray:
    case kSet:
    case kOptional: inner(p.inner); break;
    case kMap:
        inner(p.map_key);
        inner(p.map_value);
        break;
    default: break;
    }
}

bool isStructClass(const std::string& c) {
    return c == "Class" || c == "ScriptStruct" || c == "UserDefinedStruct" || c.ends_with("GeneratedClass");
}

}  // namespace

std::vector<std::uint8_t> make_usmap(const Reader& reader, UsmapSummary* summary,
                                     const std::function<bool(std::int32_t, std::int32_t)>& progress) {
    // Find the classes, structs and enums first (one name each: the first one found).
    std::vector<Address> structs;
    std::vector<Address> enums;
    std::set<std::string> seenStructs;
    std::set<std::string> seenEnums;
    const std::int32_t count = reader.object_count();
    for (std::int32_t i = 0; i < count; ++i) {
        if (progress && i % 4096 == 0 && !progress(i, count)) return {};
        const Address object = reader.object_at(i);
        if (!object) continue;
        const std::string c = reader.class_name(object);
        const bool structLike = isStructClass(c);
        const bool enumLike = c == "Enum" || c == "UserDefinedEnum";
        if (!structLike && !enumLike) continue;
        std::string name = reader.object_name(object);
        if (name.empty() || name.starts_with("Default__")) continue;  // a class's default object
        if (structLike && seenStructs.insert(std::move(name)).second) structs.push_back(object);
        if (enumLike && seenEnums.insert(std::move(name)).second) enums.push_back(object);
    }

    Writer w;
    // Enums: values in order 0, 1, 2... need no values (version 3); otherwise each is written.
    std::vector<std::vector<std::pair<std::string, std::int64_t>>> entries;
    entries.reserve(enums.size());
    bool explicitValues = false;
    for (const Address e : enums) {
        auto list = reader.enum_entries(e);
        for (std::size_t k = 0; k < list.size(); ++k) explicitValues = explicitValues || list[k].second != static_cast<std::int64_t>(k);
        entries.push_back(std::move(list));
    }
    const std::uint8_t version = explicitValues ? kExplicitEnumValues : kLargeEnums;
    w.i32(static_cast<std::int32_t>(enums.size()));
    for (std::size_t e = 0; e < enums.size(); ++e) {
        w.name(reader.object_name(enums[e]));
        w.u16(static_cast<std::uint16_t>(std::min<std::size_t>(entries[e].size(), 0xFFFF)));
        for (std::size_t k = 0; k < entries[e].size() && k < 0xFFFF; ++k) {
            if (version >= kExplicitEnumValues) w.i64(entries[e][k].second);
            w.name(shortEnumName(entries[e][k].first));
        }
    }
    w.i32(static_cast<std::int32_t>(structs.size()));
    for (std::size_t s = 0; s < structs.size(); ++s) {
        if (progress && s % 512 == 0 && !progress(count, count)) return {};
        const Address strukt = structs[s];
        w.name(reader.object_name(strukt));
        const Address super = reader.super_of(strukt);
        if (super) {
            w.name(reader.object_name(super));
        } else {
            w.i32(-1);
        }
        const auto properties = reader.own_properties(strukt);
        std::uint32_t total = 0;
        for (const auto& p : properties) total += static_cast<std::uint32_t>(std::clamp(p.array_dim, 1, 255));
        w.u16(static_cast<std::uint16_t>(std::min<std::uint32_t>(total, 0xFFFF)));
        w.u16(static_cast<std::uint16_t>(std::min<std::size_t>(properties.size(), 0xFFFF)));
        std::uint32_t index = 0;
        for (const auto& p : properties) {
            const auto dim = static_cast<std::uint8_t>(std::clamp(p.array_dim, 1, 255));
            w.u16(static_cast<std::uint16_t>(index));
            w.u8(dim);
            w.name(p.name);
            writeType(reader, w, p, 0);
            index += dim;
        }
    }

    // The file: the header, then the names and the rest (not compressed).
    std::vector<std::uint8_t> data;
    {
        Writer names;
        names.i32(static_cast<std::int32_t>(w.names.size()));
        for (const auto& n : w.names) {
            const auto length = static_cast<std::uint16_t>(std::min<std::size_t>(n.size(), 0xFFFF));
            names.u16(length);
            names.raw(n.data(), length);
        }
        data = std::move(names.body);
        data.insert(data.end(), w.body.begin(), w.body.end());
    }
    Writer head;
    head.u16(kMagic);
    head.u8(version);
    head.i32(0);  // no package versions
    head.u8(0);   // not compressed
    head.i32(static_cast<std::int32_t>(data.size()));
    head.i32(static_cast<std::int32_t>(data.size()));
    head.body.insert(head.body.end(), data.begin(), data.end());
    if (summary) {
        summary->structs = structs.size();
        summary->enums = enums.size();
        summary->names = w.names.size();
        summary->version = version;
    }
    return std::move(head.body);
}

bool read_usmap(const std::vector<std::uint8_t>& data, UsmapContents* out, std::string* error) {
    std::size_t p = 0;
    auto fail = [error](const char* why) {
        if (error) *error = why;
        return false;
    };
    auto need = [&](std::size_t n) { return p + n <= data.size(); };
    auto get = [&](auto& v) {
        if (!need(sizeof v)) return false;
        std::memcpy(&v, data.data() + p, sizeof v);
        p += sizeof v;
        return true;
    };
    std::uint16_t magic = 0;
    std::uint8_t version = 0;
    if (!get(magic) || magic != kMagic) return fail("This isn't a .usmap file.");
    if (!get(version) || version < 1 || version > kExplicitEnumValues) return fail("This .usmap version isn't one MMOD reads.");
    std::int32_t versioning = 0;
    std::uint8_t compression = 0;
    std::uint32_t packed = 0, size = 0;
    if (!get(versioning) || versioning != 0) return fail("This .usmap has package versions (not read).");
    if (!get(compression) || compression != 0) return fail("This .usmap is compressed (not read).");
    if (!get(packed) || !get(size) || packed != size || !need(size)) return fail("The .usmap is cut short.");
    std::vector<std::string> names;
    std::uint32_t nameCount = 0;
    if (!get(nameCount)) return fail("The .usmap is cut short.");
    for (std::uint32_t i = 0; i < nameCount; ++i) {
        std::uint16_t length = 0;
        if (!get(length) || !need(length)) return fail("The .usmap is cut short.");
        names.emplace_back(reinterpret_cast<const char*>(data.data() + p), length);
        p += length;
    }
    auto name = [&](std::string& s) {
        std::int32_t i = 0;
        if (!get(i)) return false;
        if (i == -1) {
            s.clear();
            return true;
        }
        if (i < 0 || static_cast<std::size_t>(i) >= names.size()) return false;
        s = names[static_cast<std::size_t>(i)];
        return true;
    };
    std::function<bool(std::string&, int)> type = [&](std::string& t, int depth) {
        std::uint8_t code = 0;
        if (depth > 16 || !get(code)) return false;
        t = typeName(code);
        std::string a, b;
        switch (code) {
        case kEnum:
            if (!type(a, depth + 1) || !name(b)) return false;
            t += "<" + b + ":" + a + ">";
            break;
        case kStruct:
            if (!name(a)) return false;
            t += "<" + a + ">";
            break;
        case kArray:
        case kSet:
        case kOptional:
            if (!type(a, depth + 1)) return false;
            t += "<" + a + ">";
            break;
        case kMap:
            if (!type(a, depth + 1) || !type(b, depth + 1)) return false;
            t += "<" + a + "," + b + ">";
            break;
        default: break;
        }
        return true;
    };
    UsmapContents c;
    c.version = version;
    std::uint32_t enumCount = 0;
    if (!get(enumCount)) return fail("The .usmap is cut short.");
    for (std::uint32_t i = 0; i < enumCount; ++i) {
        UsmapContents::Enum e;
        std::uint16_t n = 0;
        if (!name(e.name) || !get(n)) return fail("The .usmap's enums are cut short.");
        for (std::uint16_t k = 0; k < n; ++k) {
            std::int64_t value = k;
            std::string entry;
            if ((version >= kExplicitEnumValues && !get(value)) || !name(entry)) return fail("The .usmap's enums are cut short.");
            e.entries.emplace_back(value, entry);
        }
        c.enums.push_back(std::move(e));
    }
    std::uint32_t structCount = 0;
    if (!get(structCount)) return fail("The .usmap is cut short.");
    for (std::uint32_t i = 0; i < structCount; ++i) {
        UsmapContents::Struct s;
        std::uint16_t serialized = 0;
        if (!name(s.name) || !name(s.super) || !get(s.property_count) || !get(serialized)) return fail("The .usmap's structs are cut short.");
        for (std::uint16_t k = 0; k < serialized; ++k) {
            UsmapContents::Property prop;
            if (!get(prop.index) || !get(prop.array_dim) || !name(prop.name) || !type(prop.type, 0)) {
                return fail("The .usmap's properties are cut short.");
            }
            s.properties.push_back(std::move(prop));
        }
        c.structs.push_back(std::move(s));
    }
    if (p != data.size()) return fail("The .usmap has bytes after its structs.");
    if (out) *out = std::move(c);
    return true;
}

}  // namespace mmod::unreal
