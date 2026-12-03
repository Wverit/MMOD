#include "mmod/decompiler/decompiler.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <regex>
#include <tuple>
#include <sstream>

// Ghidra's headers (types.h) define their own integer names; keep them in their namespace.
#include "funcdata.hh"
#include "grammar.hh"
#include "loadimage.hh"
#include "sleigh_arch.hh"

namespace mmod::decompiler {
namespace {

std::string hex(std::uint64_t v) {
    char text[24];
    std::snprintf(text, sizeof(text), "%llX", static_cast<unsigned long long>(v));
    return text;
}

// A C identifier from any name: "Game.exe+1A2B0" -> "Game_exe_1A2B0".
std::string identifier(const std::string& name) {
    std::string out;
    for (char c : name) out += std::isalnum(static_cast<unsigned char>(c)) || c == '_' ? c : '_';
    if (out.empty() || std::isdigit(static_cast<unsigned char>(out[0]))) out = "_" + out;
    return out;
}

ghidra::Funcdata* renameFunction(ghidra::Architecture& arch, ghidra::Funcdata* fd, const std::string& name,
                                 bool keepSignature = true);

// The decompiler's view of memory: whatever the CodeSource reads.
class SourceImage final : public ghidra::LoadImage {
public:
    explicit SourceImage(CodeSource source) : ghidra::LoadImage("mmod"), source_(std::move(source)) {}
    void loadFill(ghidra::uint1* ptr, ghidra::int4 size, const ghidra::Address& addr) override {
        const std::size_t got = source_.read(addr.getOffset(), ptr, static_cast<std::size_t>(size));
        if (got == 0) {
            throw ghidra::DataUnavailError("Unable to read memory at 0x" + hex(addr.getOffset()));
        }
        if (got < static_cast<std::size_t>(size)) std::memset(ptr + got, 0, static_cast<std::size_t>(size) - got);
    }
    std::string getArchType() const override { return "mmod"; }
    void adjustVma(long) override {}

    CodeSource source_;
};

// An x86-64 Windows program whose bytes come from a SourceImage.
class SourceArchitecture final : public ghidra::SleighArchitecture {
public:
    SourceArchitecture(CodeSource source, std::ostream* errors, bool x86)
        : ghidra::SleighArchitecture("mmod", x86 ? "x86:LE:32:default:windows" : "x86:LE:64:default:windows", errors),
          source_(std::move(source)) {}

    void nameFunction(const ghidra::Address& addr, std::string& name) const override {
        const std::string known = source_.name ? source_.name(addr.getOffset()) : std::string();
        name = known.empty() ? "FUN_" + hex(addr.getOffset()) : identifier(known);
    }

protected:
    void buildLoader(ghidra::DocumentStorage&) override {
        collectSpecFiles(*errorstream);
        loader = new SourceImage(source_);
    }
    // The type names Ghidra's own window uses (int, uint, undefined8, ...), not its internal
    // ones (int4, uint4, xunknown8).
    void buildCoreTypes(ghidra::DocumentStorage&) override {
        using namespace ghidra;
        types->setCoreType("void", 1, TYPE_VOID, false);
        types->setCoreType("bool", 1, TYPE_BOOL, false);
        types->setCoreType("byte", 1, TYPE_UINT, false);
        types->setCoreType("ushort", 2, TYPE_UINT, false);
        types->setCoreType("uint", 4, TYPE_UINT, false);
        types->setCoreType("ulonglong", 8, TYPE_UINT, false);
        types->setCoreType("sbyte", 1, TYPE_INT, false);
        types->setCoreType("short", 2, TYPE_INT, false);
        types->setCoreType("int", 4, TYPE_INT, false);
        types->setCoreType("longlong", 8, TYPE_INT, false);
        types->setCoreType("float", 4, TYPE_FLOAT, false);
        types->setCoreType("double", 8, TYPE_FLOAT, false);
        types->setCoreType("float10", 10, TYPE_FLOAT, false);
        types->setCoreType("float16", 16, TYPE_FLOAT, false);
        types->setCoreType("undefined", 1, TYPE_UNKNOWN, false);
        types->setCoreType("undefined2", 2, TYPE_UNKNOWN, false);
        types->setCoreType("undefined4", 4, TYPE_UNKNOWN, false);
        types->setCoreType("undefined8", 8, TYPE_UNKNOWN, false);
        types->setCoreType("code", 1, TYPE_CODE, false);
        types->setCoreType("char", 1, TYPE_INT, true);
        types->setCoreType("wchar_t", 2, TYPE_INT, true);
        types->setCoreType("char32_t", 4, TYPE_INT, true);
        types->cacheCoreTypes();
    }
    void resolveArchitecture() override {
        archid = getTarget();
        ghidra::SleighArchitecture::resolveArchitecture();
    }

private:
    CodeSource source_;
};

std::once_flag g_started;
std::mutex g_lock;  // Ghidra keeps some state in statics (the loaded languages): one at a time

}  // namespace

CodeSource process_source(const Process& process, const ModuleMap& modules) {
    CodeSource s;
    s.read = [&process](Address at, void* out, std::size_t size) { return process.read(at, out, size); };
    s.name = [modules](Address at) -> std::string {
        if (const auto* m = modules.find(at)) {
            std::string name(m->name.begin(), m->name.end());
            return name + "+" + hex(at - m->base);
        }
        return {};
    };
    return s;
}

std::filesystem::path default_language_dir() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::filesystem::path(path).parent_path() / "ghidra";
}

struct Decompiler::Impl {
    std::ostringstream errors;
    std::unique_ptr<SourceArchitecture> arch;
    std::set<std::pair<const void*, Address>> tail_calls;  // (function, jump) already marked as calls
};

Decompiler::Decompiler(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Decompiler::~Decompiler() {
    std::lock_guard lock(g_lock);
    impl_.reset();
}

std::unique_ptr<Decompiler> Decompiler::create(CodeSource source, const std::filesystem::path& language_dir,
                                               std::string* error, bool x86) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    const auto sla = language_dir / "x86" / (x86 ? "x86.sla" : "x86-64.sla");
    std::error_code ec;
    if (!std::filesystem::exists(sla, ec)) {
        problem = std::string("The decompiler's ") + (x86 ? "32-bit x86" : "x86-64") + " language file is missing (expected at " +
                  sla.string() + ").";
        return nullptr;
    }
    std::lock_guard lock(g_lock);
    try {
        std::call_once(g_started, [&] {
            ghidra::AttributeId::initialize();
            ghidra::ElementId::initialize();
            ghidra::CapabilityPoint::initializeAll();
            ghidra::ArchitectureCapability::sortCapabilities();
            ghidra::SleighArchitecture::specpaths.addDir2Path((language_dir / "x86").string());
        });
        auto impl = std::make_unique<Impl>();
        impl->arch = std::make_unique<SourceArchitecture>(std::move(source), &impl->errors, x86);
        ghidra::DocumentStorage store;
        impl->arch->init(store);
        impl->arch->print->setMaxLineSize(110);
        impl->arch->print->setIndentIncrement(4);
        return std::unique_ptr<Decompiler>(new Decompiler(std::move(impl)));
    } catch (const ghidra::LowlevelError& e) {
        problem = "The decompiler couldn't start: " + e.explain;
    } catch (const std::exception& e) {
        problem = std::string("The decompiler couldn't start: ") + e.what();
    }
    return nullptr;
}

void Decompiler::name_code_pointer(Address slot, const std::string& name) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        const ghidra::Address addr(arch.getDefaultCodeSpace(), slot);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        const auto pointer = static_cast<ghidra::int4>(arch.getDefaultCodeSpace()->getAddrSize());  // 8, or 4 (32-bit)
        if (scope->findContainer(addr, pointer, ghidra::Address())) return;
        // "KERNEL32.dll!Sleep" -> "Sleep": the function's own name reads best in code.
        const auto bang = name.find('!');
        const std::string label = identifier(bang == std::string::npos ? name : name.substr(bang + 1));
        ghidra::Datatype* type = arch.types->getTypePointer(pointer, arch.types->getTypeCode(),
                                                            arch.getDefaultCodeSpace()->getWordSize());
        scope->addSymbol(label, type, addr, ghidra::Address());
    } catch (const ghidra::LowlevelError& e) {
        // A name clash or similar: leave it unnamed.
        impl_->errors << "Couldn't name " << name << ": " << e.explain << '\n';
    }
}

void Decompiler::name_function(Address entry, const std::string& name, bool keep_signature) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        const ghidra::Address addr(arch.getDefaultCodeSpace(), entry);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        if (ghidra::Funcdata* fd = scope->findFunction(addr)) {
            // Known already: renamed if the name changed (e.g. you renamed it).
            const bool signed_ = fd->getFuncProto().isInputLocked();
            if (fd->getName() != identifier(name) || (!keep_signature && signed_)) {
                renameFunction(arch, fd, identifier(name), keep_signature);
            }
            return;
        }
        scope->addFunction(addr, identifier(name));
    } catch (const ghidra::LowlevelError& e) {
        impl_->errors << "Couldn't name " << name << ": " << e.explain << '\n';
    }
}

namespace {

// The struct called `name`: the existing one, or a new (empty, incomplete) one.
ghidra::TypeStruct* structNamed(ghidra::Architecture& arch, const std::string& name) {
    if (ghidra::Datatype* t = arch.types->findByName(name); t && t->getMetatype() == ghidra::TYPE_STRUCT) {
        return static_cast<ghidra::TypeStruct*>(t);
    }
    return arch.types->getTypeStruct(name);
}

// A function's name can't change in place: it's removed and added again under the new name,
// keeping a signature that was set (set_signature).
ghidra::Funcdata* renameFunction(ghidra::Architecture& arch, ghidra::Funcdata* fd, const std::string& name,
                                 bool keepSignature) {
    ghidra::Scope* scope = arch.symboltab->getGlobalScope();
    const ghidra::Address addr = fd->getAddress();
    const bool locked = keepSignature && fd->getFuncProto().isInputLocked();
    ghidra::PrototypePieces pieces;
    if (locked) fd->getFuncProto().getPieces(pieces);
    scope->removeSymbol(fd->getSymbol());
    ghidra::Funcdata* renamed = scope->addFunction(addr, name)->getFunction();
    if (locked) {
        pieces.name = name;
        renamed->getFuncProto().setPieces(pieces);
    }
    return renamed;
}

ghidra::Datatype* typeFrom(ghidra::Architecture& arch, const std::string& text) {
    auto& types = *arch.types;
    const ghidra::uint4 word = arch.getDefaultCodeSpace()->getWordSize();
    const auto pointer = static_cast<ghidra::int4>(arch.getDefaultCodeSpace()->getAddrSize());  // 8, or 4 (32-bit)
    if (text.rfind("ptr:", 0) == 0) return types.getTypePointer(pointer, structNamed(arch, identifier(text.substr(4))), word);
    if (text == "ptr") return types.getTypePointer(pointer, types.getBase(1, ghidra::TYPE_UNKNOWN), word);
    if (text.rfind("struct:", 0) == 0) {
        ghidra::TypeStruct* s = structNamed(arch, identifier(text.substr(7)));
        if (!s->isIncomplete() && s->getSize() > 0) return s;
        return nullptr;  // not defined (yet): the caller uses bytes instead
    }
    if (text.rfind("bytes:", 0) == 0) {
        const int n = std::max(1, std::atoi(text.c_str() + 6));
        if (n == 1 || n == 2 || n == 4 || n == 8) return types.getBase(n, ghidra::TYPE_UNKNOWN);
        return types.getTypeArray(n, types.getBase(1, ghidra::TYPE_UNKNOWN));
    }
    if (text == "void") return types.getTypeVoid();
    if (ghidra::Datatype* t = types.findByName(text)) return t;
    return types.getBase(8, ghidra::TYPE_UNKNOWN);
}

}  // namespace

bool Decompiler::has_struct(const std::string& name) {
    std::lock_guard lock(g_lock);
    ghidra::Datatype* t = impl_->arch->types->findByName(identifier(name));
    return t && !t->isIncomplete();
}

void Decompiler::define_struct(const std::string& name, std::uint32_t size, const std::vector<StructField>& fields) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        ghidra::TypeStruct* st = structNamed(arch, identifier(name));
        if (!st->isIncomplete() || size == 0) return;
        std::vector<StructField> sorted = fields;
        std::sort(sorted.begin(), sorted.end(), [](const StructField& a, const StructField& b) { return a.offset < b.offset; });
        // Ghidra lays fields out one after another (each at its natural alignment), so the gaps
        // between them become explicit padding; then every field lands on its real offset.
        std::vector<ghidra::TypeField> list;
        std::vector<ghidra::TypeBitField> bits;
        std::uint32_t next = 0;  // the first byte not covered yet
        std::set<std::string> names;
        auto pad = [&](std::uint32_t upTo) {
            if (upTo <= next) return;
            ghidra::Datatype* bytes = arch.types->getTypeArray(static_cast<ghidra::int4>(upTo - next),
                                                               arch.types->getBase(1, ghidra::TYPE_UNKNOWN));
            list.emplace_back(-1, -1, "_pad_" + hex(next), bytes);
            next = upTo;
        };
        for (const auto& f : sorted) {
            if (f.offset < next) continue;
            ghidra::Datatype* type = typeFrom(arch, f.type);
            if (!type || type == st) type = arch.types->getBase(1, ghidra::TYPE_UNKNOWN);
            const auto bytes = static_cast<std::uint32_t>(type->getSize());
            const auto align = static_cast<std::uint32_t>(std::max(1, type->getAlignment()));
            if (bytes == 0 || f.offset + bytes > size || f.offset % align != 0) continue;
            std::string label = identifier(f.name);
            while (!names.insert(label).second) label += "_";
            pad(f.offset);
            list.emplace_back(-1, -1, label, type);
            next = f.offset + bytes;
        }
        pad(size);
        arch.types->assignRawFields(st, list, bits);
    } catch (const ghidra::LowlevelError& e) {
        impl_->errors << "Couldn't define " << name << ": " << e.explain << '\n';
    }
}

void Decompiler::set_signature(Address entry, const std::string& name, const std::string& return_type,
                               const std::vector<Parameter>& params) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        const ghidra::Address addr(arch.getDefaultCodeSpace(), entry);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        ghidra::Funcdata* fd = scope->findFunction(addr);
        if (!fd) fd = scope->addFunction(addr, identifier(name))->getFunction();
        ghidra::PrototypePieces pieces;
        pieces.model = arch.defaultfp;
        pieces.name = fd->getName();
        pieces.outtype = typeFrom(arch, return_type);
        if (!pieces.outtype) pieces.outtype = arch.types->getBase(8, ghidra::TYPE_UNKNOWN);
        std::set<std::string> names;
        for (const auto& p : params) {
            ghidra::Datatype* t = typeFrom(arch, p.type);
            if (!t) t = arch.types->getBase(8, ghidra::TYPE_UNKNOWN);
            pieces.intypes.push_back(t);
            std::string label = identifier(p.name);
            while (!names.insert(label).second) label += "_";
            pieces.innames.push_back(label);
        }
        pieces.firstVarArgSlot = -1;
        fd->getFuncProto().setPieces(pieces);
    } catch (const ghidra::LowlevelError& e) {
        impl_->errors << "Couldn't set the signature of " << name << ": " << e.explain << '\n';
    }
}

namespace {

// C as people write it, in the type names Ghidra's parser knows here.
std::string plainC(std::string c, bool x86) {
    static const std::vector<std::pair<std::regex, std::string>> spellings = [] {
        std::vector<std::pair<std::regex, std::string>> v;
        auto add = [&](const char* re, const char* to) { v.emplace_back(std::regex(re), to); };
        add(R"(\bunsigned\s+long\s+long(\s+int)?\b)", "ulonglong");
        add(R"(\b(signed\s+)?long\s+long(\s+int)?\b)", "longlong");
        add(R"(\bunsigned\s+short(\s+int)?\b)", "ushort");
        add(R"(\b(signed\s+)?short\s+int\b)", "short");
        add(R"(\bunsigned\s+char\b)", "byte");
        add(R"(\bsigned\s+char\b)", "sbyte");
        add(R"(\bunsigned\s+(long|int)(\s+int)?\b)", "uint");
        add(R"(\b(signed\s+)?long(\s+int)?\b)", "int");
        add(R"(\bunsigned\b)", "uint");
        add(R"(\bsigned\b)", "int");
        add(R"(\b(int8_t|INT8|CHAR)\b)", "sbyte");
        add(R"(\b(uint8_t|UINT8|BYTE|UCHAR|BOOLEAN)\b)", "byte");
        add(R"(\b(int16_t|INT16|SHORT)\b)", "short");
        add(R"(\b(uint16_t|UINT16|WORD|USHORT|WCHAR)\b)", "ushort");
        add(R"(\b(int32_t|INT32|INT|LONG|BOOL)\b)", "int");
        add(R"(\b(uint32_t|UINT32|DWORD|UINT|ULONG)\b)", "uint");
        add(R"(\b(int64_t|INT64|LONGLONG|__int64)\b)", "longlong");
        add(R"(\b(uint64_t|UINT64|QWORD|ULONGLONG|DWORD64)\b)", "ulonglong");
        add(R"(\b_Bool\b)", "bool");
        return v;
    }();
    for (const auto& [re, to] : spellings) c = std::regex_replace(c, re, to);
    // Pointer-sized integers.
    c = std::regex_replace(c, std::regex(R"(\b(size_t|uintptr_t|SIZE_T|ULONG_PTR|DWORD_PTR)\b)"), x86 ? "uint" : "ulonglong");
    c = std::regex_replace(c, std::regex(R"(\b(ptrdiff_t|intptr_t|ssize_t|LONG_PTR|INT_PTR)\b)"), x86 ? "int" : "longlong");
    return c;
}

std::string withoutBlockComments(const std::string& c) {
    return std::regex_replace(c, std::regex(R"(/\*[\s\S]*?\*/)"), " ");
}
std::string withoutLineComments(const std::string& c) {
    return std::regex_replace(c, std::regex(R"(//[^\n]*)"), "");
}

// The top-level declarations (each up to its ';' outside braces), comments kept.
std::vector<std::string> declarations(const std::string& c) {
    std::vector<std::string> out;
    std::string current;
    int depth = 0;
    bool lineComment = false;
    for (std::size_t i = 0; i < c.size(); ++i) {
        const char ch = c[i];
        current += ch;
        if (lineComment) {
            if (ch == '\n') lineComment = false;
            continue;
        }
        if (ch == '/' && i + 1 < c.size() && c[i + 1] == '/') {
            lineComment = true;
            continue;
        }
        if (ch == '{') ++depth;
        if (ch == '}') --depth;
        if (ch == ';' && depth <= 0) {
            // A comment after the ';' on the same line belongs to it.
            while (i + 1 < c.size() && c[i + 1] != '\n' && std::isspace(static_cast<unsigned char>(c[i + 1]))) current += c[++i];
            if (i + 2 < c.size() && c[i + 1] == '/' && c[i + 2] == '/') {
                while (i + 1 < c.size() && c[i + 1] != '\n') current += c[++i];
            }
            out.push_back(current);
            current.clear();
            depth = 0;
        }
    }
    if (current.find_first_not_of(" \t\r\n") != std::string::npos) {
        if (withoutLineComments(current).find_first_not_of(" \t\r\n") != std::string::npos) out.push_back(current);
    }
    return out;
}

std::string firstLine(const std::string& text) {
    std::string t = withoutLineComments(text);
    const auto start = t.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return {};
    t = t.substr(start);
    const auto end = t.find_first_of("{\n");
    t = t.substr(0, end);
    while (!t.empty() && std::isspace(static_cast<unsigned char>(t.back()))) t.pop_back();
    return t;
}

}  // namespace

bool Decompiler::define_types(const std::string& text, std::string* error) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    const bool x86 = arch.getDefaultCodeSpace()->getAddrSize() == 4;
    static const std::regex structHead(R"(^\s*struct\s+([A-Za-z_]\w*)\s*\{)");
    static const std::regex placedField(R"(([A-Za-z_]\w*)\s*(\[[^\]]*\]\s*)*;[ \t]*//[ \t]*(?:at[ \t]+|offset[ \t]+)?(0[xX][0-9A-Fa-f]+)\b)");
    std::string all = plainC(withoutBlockComments(text), x86);
    // typedef struct Tag { ... } Name;  ->  struct Name { ... };  (and typedef Name Tag;)
    {
        static const std::regex typedefStruct(R"(\btypedef\s+struct\s*([A-Za-z_]\w*)?\s*\{([^{}]*)\}\s*([A-Za-z_]\w*)\s*;)");
        std::string out;
        auto from = all.cbegin();
        for (std::sregex_iterator it(all.begin(), all.end(), typedefStruct), end; it != end; ++it) {
            const auto& m = *it;
            out.append(from, m[0].first);
            const std::string tag = m[1].str(), name = m[3].str();
            out += "struct " + name + " {" + m[2].str() + "};";
            if (!tag.empty() && tag != name) out += "\ntypedef " + name + " " + tag + ";";
            from = m[0].second;
        }
        out.append(from, all.cend());
        all = out;
    }
    // struct Name;  (declared, defined later or never): its name is known, nothing to read.
    static const std::regex forward(R"(\bstruct\s+([A-Za-z_]\w*)\s*;)");
    for (std::sregex_iterator it(all.begin(), all.end(), forward), end; it != end; ++it) structNamed(arch, identifier((*it)[1].str()));
    all = std::regex_replace(all, forward, "");
    // Every struct's name is known before any is read, so they can point to each other and to
    // themselves (Player* next), in any order.
    static const std::regex anyStructHead(R"(\bstruct\s+([A-Za-z_]\w*)\s*\{)");
    for (std::sregex_iterator it(all.begin(), all.end(), anyStructHead), end; it != end; ++it) {
        structNamed(arch, identifier((*it)[1].str()));
    }
    // "struct Health" / "enum State" where a type is used: Ghidra's parser wants just the name.
    static const std::regex keywordUse(R"(\b(struct|union|enum)\s+([A-Za-z_]\w*)\b(?!\s*\{))");
    for (const auto& raw : declarations(all)) {
        std::string decl = raw;
        // A struct is read under a stand-in name, then laid out under its own: each field at the
        // offset its "// 0x9E8" comment gives, else just after the field before it.
        std::map<std::string, std::uint32_t> placed;
        std::smatch head;
        std::string structName;
        if (std::regex_search(decl, head, structHead)) {
            structName = head[1].str();
            const std::string body = decl.substr(static_cast<std::size_t>(head.position(0) + head.length(0)));
            for (std::sregex_iterator it(body.begin(), body.end(), placedField), end; it != end; ++it) {
                placed[(*it)[1].str()] = static_cast<std::uint32_t>(std::stoul((*it)[3].str(), nullptr, 16));
            }
        }
        const std::string standIn = structName + "__mmod_layout";
        std::string parsed = withoutLineComments(decl);
        if (!structName.empty()) {
            parsed = std::regex_replace(parsed, std::regex("^(\\s*struct\\s+)" + structName + "\\b"), "$1" + standIn,
                                        std::regex_constants::format_first_only);
        }
        parsed = std::regex_replace(parsed, keywordUse, "$2");
        try {
            std::istringstream in(parsed);
            ghidra::parse_C(&arch, in);
            if (!structName.empty()) {
                auto* laid = dynamic_cast<ghidra::TypeStruct*>(arch.types->findByName(standIn));
                if (!laid) throw ghidra::LowlevelError("the struct didn't come out as a struct");
                // Each field at its offset: the one given, else just after the field before it.
                std::vector<std::tuple<std::uint32_t, std::string, ghidra::Datatype*>> fields;
                std::uint32_t next = 0;
                for (auto f = laid->beginField(); f != laid->endField(); ++f) {
                    const auto align = static_cast<std::uint32_t>(std::max(1, f->type->getAlignment()));
                    std::uint32_t at = (next + align - 1) / align * align;
                    if (const auto p = placed.find(f->name); p != placed.end()) at = p->second;
                    if (at < next) throw ghidra::LowlevelError(f->name + " at 0x" + hex(at) + " overlaps the field before it");
                    fields.emplace_back(at, f->name, f->type);
                    next = at + static_cast<std::uint32_t>(f->type->getSize());
                }
                ghidra::TypeStruct* real = structNamed(arch, identifier(structName));
                if (!real->isIncomplete()) throw ghidra::LowlevelError("struct " + structName + " is defined twice");
                std::vector<ghidra::TypeField> list;
                std::vector<ghidra::TypeBitField> bits;
                std::uint32_t covered = 0;
                auto pad = [&](std::uint32_t upTo) {
                    if (upTo <= covered) return;
                    list.emplace_back(-1, -1, "_pad_" + hex(covered),
                                      arch.types->getTypeArray(static_cast<ghidra::int4>(upTo - covered), arch.types->getBase(1, ghidra::TYPE_UNKNOWN)));
                    covered = upTo;
                };
                std::uint32_t alignment = 1;
                for (const auto& [at, name, type] : fields) {
                    pad(at);
                    list.emplace_back(-1, -1, name, type);
                    covered = at + static_cast<std::uint32_t>(type->getSize());
                    alignment = std::max(alignment, static_cast<std::uint32_t>(std::max(1, type->getAlignment())));
                }
                if (fields.empty()) throw ghidra::LowlevelError("struct " + structName + " has no fields");
                pad((covered + alignment - 1) / alignment * alignment);
                arch.types->assignRawFields(real, list, bits);
            }
        } catch (const ghidra::LowlevelError& e) {
            if (error) *error = "In \"" + firstLine(decl) + "\": " + e.explain;
            return false;
        }
    }
    return true;
}

bool Decompiler::set_prototype(Address entry, const std::string& prototype, std::string* error) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        std::string text = plainC(withoutLineComments(withoutBlockComments(prototype)), arch.getDefaultCodeSpace()->getAddrSize() == 4);
        while (!text.empty() && (std::isspace(static_cast<unsigned char>(text.back())) || text.back() == ';')) text.pop_back();
        std::istringstream in(text + ";");
        ghidra::PrototypePieces pieces;
        ghidra::parse_protopieces(pieces, in, &arch);
        if (!pieces.model) pieces.model = arch.defaultfp;
        const ghidra::Address addr(arch.getDefaultCodeSpace(), entry);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        ghidra::Funcdata* fd = scope->findFunction(addr);
        if (!fd) {
            fd = scope->addFunction(addr, pieces.name.empty() ? "FUN_" + hex(entry) : pieces.name)->getFunction();
        } else if (!pieces.name.empty() && fd->getName() != pieces.name) {
            fd = renameFunction(arch, fd, pieces.name, false);
        }
        pieces.name = fd->getName();
        for (std::size_t i = 0; i < pieces.innames.size(); ++i) {
            if (pieces.innames[i].empty()) pieces.innames[i] = "param_" + std::to_string(i + 1);
        }
        fd->getFuncProto().setPieces(pieces);
        return true;
    } catch (const ghidra::LowlevelError& e) {
        if (error) *error = e.explain;
        return false;
    }
}

Result Decompiler::decompile(Address entry, const std::string& name, const std::vector<Address>& tail_calls) {
    std::lock_guard lock(g_lock);
    Result r;
    auto& arch = *impl_->arch;
    try {
        const ghidra::Address addr(arch.getDefaultCodeSpace(), entry);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        ghidra::Funcdata* fd = scope->findFunction(addr);
        if (!fd) {
            std::string label = name.empty() ? std::string() : identifier(name);
            if (label.empty()) arch.nameFunction(addr, label);
            fd = scope->addFunction(addr, label)->getFunction();
        } else {
            if (!name.empty() && fd->getName() != identifier(name)) {
                fd = renameFunction(arch, fd, identifier(name));
            } else if (fd->isProcStarted()) {
                arch.clearAnalysis(fd);
            }
        }
        for (const Address jump : tail_calls) {
            if (impl_->tail_calls.insert({fd, jump}).second) {
                fd->getOverride().insertFlowOverride(ghidra::Address(arch.getDefaultCodeSpace(), jump),
                                                     ghidra::Override::CallReturn::NAME);
            }
        }
        auto* action = arch.allacts.getCurrent();
        action->reset(*fd);
        if (action->perform(*fd) < 0) {
            r.error = "The decompiler stopped partway.";
            return r;
        }
        std::ostringstream out;
        arch.print->setOutputStream(&out);
        arch.print->docFunction(fd);
        r.code = out.str();
        r.ok = true;
        // Its notes ("WARNING: ...") are in the code as comments; list them too.
        std::istringstream lines(r.code);
        for (std::string line; std::getline(lines, line);) {
            if (const auto at = line.find("WARNING: "); at != std::string::npos) {
                std::string note = line.substr(at + 9);
                if (const auto end = note.find("*/"); end != std::string::npos) note.resize(end);
                while (!note.empty() && note.back() == ' ') note.pop_back();
                r.warnings.push_back(note);
            }
        }
    } catch (const ghidra::LowlevelError& e) {
        r.error = e.explain;
    } catch (const std::exception& e) {
        r.error = e.what();
    }
    return r;
}

}  // namespace mmod::decompiler
