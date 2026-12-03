#include "mmod/decompiler/decompiler.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <set>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sstream>

// Ghidra's headers (types.h) define their own integer names; keep them in their namespace.
#include "funcdata.hh"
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
