#include "mmod/core/assembler.hpp"

#include <asmjit/x86.h>
#include <asmtk/asmtk.h>

namespace mmod {
namespace {

// Collects AsmJit's error message (more specific than the error code alone).
class ErrorCollector final : public asmjit::ErrorHandler {
public:
    void handle_error(asmjit::Error, const char* message, asmjit::BaseEmitter*) override {
        if (text.empty() && message) text = message;
    }
    std::string text;
};

}  // namespace

std::optional<std::vector<std::uint8_t>> assemble(std::string_view text, Address address, std::string* error, bool x86) {
    using namespace asmjit;
    auto fail = [&](const std::string& message) -> std::optional<std::vector<std::uint8_t>> {
        if (error) *error = message;
        return std::nullopt;
    };
    CodeHolder code;
    if (const Error err = code.init(Environment(x86 ? Arch::kX86 : Arch::kX64), address); err != Error::kOk) {
        return fail(DebugUtils::error_as_string(err));
    }
    ErrorCollector errors;
    code.set_error_handler(&errors);
    x86::Assembler assembler(&code);
    asmtk::AsmParser parser(&assembler);
    const std::string source(text);
    if (const Error err = parser.parse(source.c_str(), source.size()); err != Error::kOk) {
        return fail(errors.text.empty() ? std::string(DebugUtils::error_as_string(err)) : errors.text);
    }
    if (code.flatten() != Error::kOk || code.resolve_cross_section_fixups() != Error::kOk ||
        code.relocate_to_base(address) != Error::kOk) {
        return fail(errors.text.empty() ? std::string("Couldn't place the code at that address.") : errors.text);
    }
    std::vector<std::uint8_t> bytes(code.code_size());
    if (!bytes.empty() && code.copy_flattened_data(bytes.data(), bytes.size(), CopySectionFlags::kPadSectionBuffer) != Error::kOk) {
        return fail("Couldn't copy the assembled code.");
    }
    return bytes;
}

}  // namespace mmod
