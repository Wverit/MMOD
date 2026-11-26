#include "mmod/decompiler/decompiler.hpp"

#include <windows.h>

#include <cctype>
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
    SourceArchitecture(CodeSource source, std::ostream* errors)
        : ghidra::SleighArchitecture("mmod", "x86:LE:64:default:windows", errors), source_(std::move(source)) {}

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
};

Decompiler::Decompiler(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Decompiler::~Decompiler() {
    std::lock_guard lock(g_lock);
    impl_.reset();
}

std::unique_ptr<Decompiler> Decompiler::create(CodeSource source, const std::filesystem::path& language_dir,
                                               std::string* error) {
    std::string ignored;
    std::string& problem = error ? *error : ignored;
    const auto sla = language_dir / "x86" / "x86-64.sla";
    std::error_code ec;
    if (!std::filesystem::exists(sla, ec)) {
        problem = "The decompiler's x86-64 language file is missing (expected at " + sla.string() + ").";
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
        impl->arch = std::make_unique<SourceArchitecture>(std::move(source), &impl->errors);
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
        if (scope->findContainer(addr, 8, ghidra::Address())) return;
        // "KERNEL32.dll!Sleep" -> "Sleep": the function's own name reads best in code.
        const auto bang = name.find('!');
        const std::string label = identifier(bang == std::string::npos ? name : name.substr(bang + 1));
        ghidra::Datatype* type = arch.types->getTypePointer(8, arch.types->getTypeCode(),
                                                            arch.getDefaultCodeSpace()->getWordSize());
        scope->addSymbol(label, type, addr, ghidra::Address());
    } catch (const ghidra::LowlevelError& e) {
        // A name clash or similar: leave it unnamed.
        impl_->errors << "Couldn't name " << name << ": " << e.explain << '\n';
    }
}

void Decompiler::name_function(Address entry, const std::string& name) {
    std::lock_guard lock(g_lock);
    auto& arch = *impl_->arch;
    try {
        const ghidra::Address addr(arch.getDefaultCodeSpace(), entry);
        ghidra::Scope* scope = arch.symboltab->getGlobalScope();
        if (scope->findFunction(addr)) return;
        scope->addFunction(addr, identifier(name));
    } catch (const ghidra::LowlevelError& e) {
        impl_->errors << "Couldn't name " << name << ": " << e.explain << '\n';
    }
}

Result Decompiler::decompile(Address entry, const std::string& name) {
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
        } else if (fd->isProcStarted()) {
            arch.clearAnalysis(fd);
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
