#include "mmod/core/autoassembler.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <functional>
#include <set>
#include <stdexcept>
#include <thread>

#include "mmod/core/assembler.hpp"
#include "mmod/core/disasm.hpp"
#include "mmod/core/scanner.hpp"
#include "mmod/core/value.hpp"

namespace mmod {
namespace {

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string trim(std::string_view s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return std::string(s.substr(a, b - a));
}

std::string hex(std::uint64_t v) {
    char buffer[24];
    std::snprintf(buffer, sizeof(buffer), "%llX", static_cast<unsigned long long>(v));
    return buffer;
}

std::string narrow(const std::wstring& w) {
    std::string out;
    for (wchar_t c : w) out += c < 128 ? static_cast<char>(c) : '?';
    return out;
}

bool is_hex_text(std::string_view s) {
    if (s.empty() || s.size() > 16) return false;
    return std::all_of(s.begin(), s.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) != 0; });
}

bool is_ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '@' || c == '$';
}
bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '@' || c == '$' || c == '.';
}

// Words in instructions that are never symbols or numbers.
const std::set<std::string>& reserved_words() {
    static const std::set<std::string> words = [] {
        std::set<std::string> w{"byte", "word", "dword", "qword", "tword", "oword", "xmmword", "ymmword", "zmmword",
                                "ptr", "short", "near", "far", "rel", "abs", "rip", "lock", "rep", "repe", "repz",
                                "repne", "repnz", "cs", "ds", "es", "fs", "gs", "ss", "ah", "bh", "ch", "dh",
                                "spl", "bpl", "sil", "dil", "st", "dq", "dd", "dw", "db"};
        for (const char* r : {"ax", "bx", "cx", "dx", "si", "di", "sp", "bp"}) {
            w.insert(std::string("r") + r);
            w.insert(std::string("e") + r);
            w.insert(r);
        }
        for (const char* r : {"al", "bl", "cl", "dl"}) w.insert(r);
        for (int i = 8; i <= 15; ++i) {
            const std::string r = "r" + std::to_string(i);
            for (const char* s : {"", "d", "w", "b"}) w.insert(r + s);
        }
        for (int i = 0; i < 32; ++i) {
            for (const char* p : {"xmm", "ymm", "zmm"}) w.insert(p + std::to_string(i));
        }
        for (int i = 0; i < 8; ++i) {
            for (const char* p : {"k", "mm", "st", "cr", "dr"}) w.insert(p + std::to_string(i));
        }
        return w;
    }();
    return words;
}

struct Line {
    int number = 0;
    std::string text;
};

// Removes // and { } comments (keeping line numbers) and returns the lines of one section.
std::vector<Line> section_lines(std::string_view script, ScriptSection section) {
    std::string clean;
    clean.reserve(script.size());
    bool brace = false, quote = false;
    char quoteChar = 0;
    for (std::size_t i = 0; i < script.size(); ++i) {
        const char c = script[i];
        if (brace) {
            if (c == '}') brace = false;
            if (c == '\n') clean += '\n';
            continue;
        }
        if (quote) {
            clean += c;
            if (c == quoteChar) quote = false;
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = true;
            quoteChar = c;
            clean += c;
            continue;
        }
        if (c == '{') {
            brace = true;
            continue;
        }
        if (c == '/' && i + 1 < script.size() && script[i + 1] == '/') {
            while (i < script.size() && script[i] != '\n') ++i;
            clean += '\n';
            continue;
        }
        if (c == '\n') quote = false;
        clean += c;
    }
    std::vector<Line> enable, disable;
    bool hasSections = false;
    int current = 0;  // 0: before any section (counts as enable when there are none), 1 enable, 2 disable
    int number = 0;
    std::size_t start = 0;
    while (start <= clean.size()) {
        std::size_t end = clean.find('\n', start);
        if (end == std::string::npos) end = clean.size();
        ++number;
        const std::string text = trim(std::string_view(clean).substr(start, end - start));
        const std::string l = lower(text);
        if (l == "[enable]") {
            hasSections = true;
            current = 1;
        } else if (l == "[disable]") {
            hasSections = true;
            current = 2;
        } else if (!text.empty()) {
            if (current == 2) {
                disable.push_back({number, text});
            } else if (current == 1 || current == 0) {
                enable.push_back({number, text});
            }
        }
        start = end + 1;
    }
    (void)hasSections;
    return section == ScriptSection::Enable ? enable : disable;
}

// Splits "a, b(c, d), 'e,f'" at top-level commas.
std::vector<std::string> split_args(std::string_view text) {
    std::vector<std::string> out;
    int depth = 0;
    char quote = 0;
    std::string current;
    for (const char c : text) {
        if (quote) {
            current += c;
            if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        if (c == '(' || c == '[') ++depth;
        if (c == ')' || c == ']') --depth;
        if (c == ',' && depth == 0) {
            out.push_back(trim(current));
            current.clear();
            continue;
        }
        current += c;
    }
    if (!trim(current).empty() || !out.empty()) out.push_back(trim(current));
    return out;
}

// Runs `action` while every thread of the game is suspended and none of them is stopped inside
// [start, end): patching code a thread is halfway through would make it run half-old, half-new
// bytes. Retries for up to ~1 s if a thread keeps landing inside. (A thread stopped exactly at
// `start` is fine: it will run whatever is there when it resumes.)
bool with_threads_clear(std::uint32_t pid, Address start, Address end, bool allowAtStart, const std::function<bool()>& action) {
    for (int attempt = 0; attempt < 500; ++attempt) {
        std::vector<HANDLE> threads;
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snapshot != INVALID_HANDLE_VALUE) {
            THREADENTRY32 entry{};
            entry.dwSize = sizeof(entry);
            for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) {
                if (entry.th32OwnerProcessID != pid) continue;
                HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, entry.th32ThreadID);
                if (!t) continue;
                if (SuspendThread(t) == static_cast<DWORD>(-1)) {
                    CloseHandle(t);
                    continue;
                }
                threads.push_back(t);
            }
            CloseHandle(snapshot);
        }
        bool busy = false;
        for (HANDLE t : threads) {
            alignas(16) CONTEXT context{};
            context.ContextFlags = CONTEXT_CONTROL;
            if (!GetThreadContext(t, &context)) continue;
            const Address rip = context.Rip;
            if (rip >= start && rip < end && !(allowAtStart && rip == start)) busy = true;
        }
        bool done = false;
        if (!busy) done = action();
        for (HANDLE t : threads) {
            ResumeThread(t);
            CloseHandle(t);
        }
        if (!busy) return done;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}

struct ScriptError : std::runtime_error {
    ScriptError(int l, const std::string& m) : std::runtime_error(m), line(l) {}
    int line;
};

}  // namespace

bool write_code(Process& process, Address address, const void* bytes, std::size_t size) {
    return with_threads_clear(process.pid(), address, address + size, true, [&] { return process.write(address, bytes, size); });
}

// ---- Pattern search -------------------------------------------------------------------------

std::vector<Address> find_pattern(const Process& process, Address start, Address end, std::string_view pattern,
                                  std::size_t max, std::string* error) {
    std::vector<Address> out;
    ParsedValue value;
    try {
        value = parse_value(ValueType::Bytes, pattern);
    } catch (const std::invalid_argument& e) {
        if (error) *error = e.what();
        return out;
    }
    const std::size_t n = value.bytes.size();
    if (n == 0) return out;
    std::vector<std::uint8_t> buffer;
    for (const auto& region : process.regions()) {
        if (out.size() >= max) break;
        if (!region.readable()) continue;
        const Address from = std::max(region.base, start);
        const Address to = std::min<Address>(region.base + region.size, end);
        if (from >= to || to - from < n) continue;
        buffer.resize(static_cast<std::size_t>(to - from));
        if (process.read(from, buffer.data(), buffer.size()) != buffer.size()) continue;
        for (std::size_t i = 0; i + n <= buffer.size() && out.size() < max; ++i) {
            bool match = true;
            for (std::size_t k = 0; k < n && match; ++k) {
                match = !value.mask[k] || buffer[i + k] == std::to_integer<std::uint8_t>(value.bytes[k]);
            }
            if (match) out.push_back(from + i);
        }
    }
    return out;
}

// ---- Running scripts ------------------------------------------------------------------------

class ScriptRunner {
public:
    ScriptRunner(AutoAssembler& aa, const std::string& owner, bool dry) : aa_(aa), owner_(owner), dry_(dry) {
        // Known module names (longest first), to recognise them unquoted in the text.
        for (const auto& m : aa_.modules_.modules()) moduleNames_.push_back(narrow(m.name));
        std::sort(moduleNames_.begin(), moduleNames_.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
    }

    ScriptResult run(std::string_view script, ScriptSection section);

private:
    enum class Kind { Instruction, Label, Data, Nop, Readmem };
    struct Statement {
        int line = 0;
        Kind kind = Kind::Instruction;
        std::string text;  // instruction, label name, data text, or readmem args
    };
    struct Block {
        int line = 0;
        std::string start;  // address expression
        std::vector<Statement> statements;
    };

    std::string quote_modules(const std::string& text) const;
    std::string apply_defines(const std::string& text) const;
    std::optional<std::int64_t> lookup(const std::string& name) const;
    std::int64_t eval(const std::string& text, int line) const;
    std::string substitute(const std::string& instruction, int line) const;
    std::vector<std::uint8_t> encode(const Statement& s, Address at) const;
    void directive(const std::string& name, const std::vector<std::string>& args, int line);

    AutoAssembler& aa_;
    std::string owner_;
    bool dry_;
    std::vector<std::string> moduleNames_;
    std::map<std::string, std::string> defines_;          // lower name -> text
    std::set<std::string> declaredLabels_;                // lower
    std::map<std::string, Address> labels_;               // lower -> current estimate
    std::map<std::string, Address> found_;                // aobscan results (lower)
    std::map<std::string, AutoAssembler::Allocation> newAllocs_;  // lower -> made in this run
    std::vector<std::pair<std::string, int>> deallocs_, registers_, unregisters_;
    std::vector<std::pair<std::string, std::string>> asserts_;  // address expr, pattern
    std::vector<int> assertLines_;
    ScriptResult result_;
};

std::string ScriptRunner::quote_modules(const std::string& text) const {
    // Put quotes around module names that aren't quoted yet, so "Game-Win64.exe+10" isn't read as
    // a subtraction.
    std::string out = text;
    for (const auto& name : moduleNames_) {
        const std::string lname = lower(name);
        std::size_t pos = 0;
        while (true) {
            const std::string lo = lower(out);
            pos = lo.find(lname, pos);
            if (pos == std::string::npos) break;
            const bool quoted = pos > 0 && out[pos - 1] == '"';
            const bool partOfWord = (pos > 0 && (is_ident_char(out[pos - 1]) || out[pos - 1] == '-')) ||
                                    (pos + name.size() < out.size() && is_ident_char(out[pos + name.size()]));
            if (quoted || partOfWord) {
                pos += name.size();
                continue;
            }
            out.insert(pos + name.size(), "\"");
            out.insert(pos, "\"");
            pos += name.size() + 2;
        }
    }
    return out;
}

std::string ScriptRunner::apply_defines(const std::string& text) const {
    if (defines_.empty()) return text;
    std::string current = text;
    for (int round = 0; round < 8; ++round) {
        std::string out;
        bool changed = false;
        for (std::size_t i = 0; i < current.size();) {
            if (current[i] == '"' || current[i] == '\'') {
                const char q = current[i];
                const std::size_t end = current.find(q, i + 1);
                const std::size_t stop = end == std::string::npos ? current.size() : end + 1;
                out += current.substr(i, stop - i);
                i = stop;
            } else if (is_ident_start(current[i])) {
                std::size_t j = i;
                while (j < current.size() && is_ident_char(current[j])) ++j;
                const std::string word = current.substr(i, j - i);
                const auto it = defines_.find(lower(word));
                if (it != defines_.end()) {
                    out += it->second;
                    changed = true;
                } else {
                    out += word;
                }
                i = j;
            } else {
                out += current[i++];
            }
        }
        current = out;
        if (!changed) break;
    }
    return current;
}

std::optional<std::int64_t> ScriptRunner::lookup(const std::string& raw) const {
    std::string name = raw;
    if (name.size() >= 2 && name.front() == '"' && name.back() == '"') name = name.substr(1, name.size() - 2);
    const std::string l = lower(name);
    if (auto it = labels_.find(l); it != labels_.end()) return static_cast<std::int64_t>(it->second);
    if (auto it = newAllocs_.find(l); it != newAllocs_.end()) return static_cast<std::int64_t>(it->second.address);
    if (auto o = aa_.allocations_.find(owner_); o != aa_.allocations_.end()) {
        if (auto it = o->second.find(l); it != o->second.end()) return static_cast<std::int64_t>(it->second.address);
    }
    if (auto it = found_.find(l); it != found_.end()) return static_cast<std::int64_t>(it->second);
    if (auto it = aa_.registered_.find(l); it != aa_.registered_.end()) return static_cast<std::int64_t>(it->second);
    for (const auto& m : aa_.modules_.modules()) {
        if (lower(narrow(m.name)) == l) return static_cast<std::int64_t>(m.base);
    }
    if (aa_.resolver_) {
        if (const auto at = aa_.resolver_(name)) return static_cast<std::int64_t>(*at);
    }
    return std::nullopt;
}

// Address expressions: hex numbers (0x optional), #decimal, symbols, "Module.exe", [pointer],
// ( ), + - *.
std::int64_t ScriptRunner::eval(const std::string& input, int line) const {
    const std::string text = quote_modules(apply_defines(input));
    std::size_t i = 0;
    auto skip = [&] {
        while (i < text.size() && std::isspace(static_cast<unsigned char>(text[i]))) ++i;
    };
    std::function<std::int64_t()> expr;
    std::function<std::int64_t()> factor = [&]() -> std::int64_t {
        skip();
        if (i >= text.size()) throw ScriptError(line, "Missing a value in '" + input + "'.");
        const char c = text[i];
        if (c == '-') {
            ++i;
            return -factor();
        }
        if (c == '(' || c == '[') {
            ++i;
            const std::int64_t v = expr();
            skip();
            const char close = c == '(' ? ')' : ']';
            if (i >= text.size() || text[i] != close) throw ScriptError(line, std::string("Missing '") + close + "' in '" + input + "'.");
            ++i;
            if (c == '[') {
                const auto p = aa_.process_.read_pointer(static_cast<Address>(v));
                if (!p) throw ScriptError(line, "Can't read the pointer at " + hex(static_cast<std::uint64_t>(v)) + ".");
                return static_cast<std::int64_t>(*p);
            }
            return v;
        }
        if (c == '"') {
            const std::size_t end = text.find('"', i + 1);
            if (end == std::string::npos) throw ScriptError(line, "Missing a closing quote in '" + input + "'.");
            const std::string name = text.substr(i, end - i + 1);
            i = end + 1;
            if (auto v = lookup(name)) return *v;
            throw ScriptError(line, "'" + name.substr(1, name.size() - 2) + "' isn't a loaded module or a known symbol.");
        }
        if (c == '#') {
            std::size_t j = ++i;
            while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j]))) ++j;
            if (j == i) throw ScriptError(line, "'#' must be followed by a decimal number.");
            const std::int64_t v = std::stoll(text.substr(i, j - i));
            i = j;
            return v;
        }
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '@' || c == '$') {
            std::size_t j = i;
            while (j < text.size() && is_ident_char(text[j])) ++j;
            std::string word = text.substr(i, j - i);
            i = j;
            if (auto v = lookup(word)) return *v;
            std::string h = word;
            if (h.size() > 2 && h[0] == '0' && (h[1] == 'x' || h[1] == 'X')) h = h.substr(2);
            if (is_hex_text(h)) return static_cast<std::int64_t>(std::stoull(h, nullptr, 16));
            throw ScriptError(line, "Unknown symbol '" + word + "'.");
        }
        throw ScriptError(line, std::string("Unexpected '") + c + "' in '" + input + "'.");
    };
    std::function<std::int64_t()> term = [&]() -> std::int64_t {
        std::int64_t v = factor();
        for (skip(); i < text.size() && text[i] == '*'; skip()) {
            ++i;
            v *= factor();
        }
        return v;
    };
    expr = [&]() -> std::int64_t {
        std::int64_t v = term();
        for (skip(); i < text.size() && (text[i] == '+' || text[i] == '-'); skip()) {
            const char op = text[i++];
            const std::int64_t r = term();
            v = op == '+' ? v + r : v - r;
        }
        return v;
    };
    const std::int64_t v = expr();
    skip();
    if (i != text.size()) throw ScriptError(line, "Unexpected '" + text.substr(i) + "' in '" + input + "'.");
    return v;
}

// Turns an instruction written the Auto Assembler way (hex numbers, symbols, module names) into
// plain assembly with 0x numbers for the assembler.
std::string ScriptRunner::substitute(const std::string& input, int line) const {
    const std::string text = quote_modules(apply_defines(input));
    struct Token {
        enum Type { Word, Value, Other } type;
        std::string text;
    };
    std::vector<Token> tokens;
    bool mnemonicSeen = false;
    for (std::size_t i = 0; i < text.size();) {
        const char c = text[i];
        if (c == '"') {
            const std::size_t end = text.find('"', i + 1);
            if (end == std::string::npos) throw ScriptError(line, "Missing a closing quote.");
            tokens.push_back({Token::Value, text.substr(i, end - i + 1)});
            i = end + 1;
        } else if (c == '#' || std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t j = i + 1;
            while (j < text.size() && is_ident_char(text[j])) ++j;
            tokens.push_back({Token::Value, text.substr(i, j - i)});
            i = j;
        } else if (is_ident_start(c)) {
            std::size_t j = i;
            while (j < text.size() && is_ident_char(text[j])) ++j;
            const std::string word = text.substr(i, j - i);
            const std::string l = lower(word);
            const bool prefix = l == "lock" || l == "rep" || l == "repe" || l == "repz" || l == "repne" || l == "repnz";
            if (!mnemonicSeen) {
                tokens.push_back({Token::Word, word});
                if (!prefix) mnemonicSeen = true;
            } else if (reserved_words().count(l)) {
                tokens.push_back({Token::Word, word});
            } else {
                tokens.push_back({Token::Value, word});
            }
            i = j;
        } else {
            tokens.push_back({Token::Other, std::string(1, c)});
            ++i;
        }
    }
    // Fold runs of values joined by + and - into one number: "newmem+10" -> 0x1234010.
    std::string out;
    for (std::size_t k = 0; k < tokens.size();) {
        if (tokens[k].type != Token::Value) {
            out += tokens[k].text;
            ++k;
            continue;
        }
        // A '-' just before the run belongs to it ("rcx-8+4" is rcx-4).
        std::size_t back = out.size();
        while (back > 0 && out[back - 1] == ' ') --back;
        bool negative = false;
        bool signedRun = false;
        if (back > 0 && (out[back - 1] == '-' || out[back - 1] == '+')) {
            negative = out[back - 1] == '-';
            signedRun = true;
            out.resize(back - 1);
        }
        std::string run = (negative ? "-" : "") + tokens[k].text;
        std::size_t m = k + 1;
        while (true) {
            std::size_t n = m;
            std::string spaces;
            while (n < tokens.size() && tokens[n].type == Token::Other && tokens[n].text == " ") spaces += tokens[n++].text;
            if (n + 1 < tokens.size() && tokens[n].type == Token::Other && (tokens[n].text == "+" || tokens[n].text == "-")) {
                std::size_t v = n + 1;
                while (v < tokens.size() && tokens[v].type == Token::Other && tokens[v].text == " ") ++v;
                if (v < tokens.size() && tokens[v].type == Token::Value) {
                    run += tokens[n].text + tokens[v].text;
                    m = v + 1;
                    continue;
                }
            }
            break;
        }
        const std::int64_t value = eval(run, line);
        if (signedRun) {
            out += value < 0 ? "-0x" + hex(static_cast<std::uint64_t>(-value)) : "+0x" + hex(static_cast<std::uint64_t>(value));
        } else {
            out += value < 0 ? "-0x" + hex(static_cast<std::uint64_t>(-value)) : "0x" + hex(static_cast<std::uint64_t>(value));
        }
        k = m;
    }
    return out;
}

std::vector<std::uint8_t> ScriptRunner::encode(const Statement& s, Address at) const {
    std::vector<std::uint8_t> out;
    switch (s.kind) {
        case Kind::Label:
            return out;
        case Kind::Nop: {
            const std::int64_t n = s.text.empty() ? 1 : eval(s.text, s.line);
            if (n < 0 || n > 0x10000) throw ScriptError(s.line, "nop count out of range.");
            out.assign(static_cast<std::size_t>(n), 0x90);
            return out;
        }
        case Kind::Readmem: {
            const auto args = split_args(s.text);
            if (args.size() != 2) throw ScriptError(s.line, "readmem needs an address and a size.");
            const auto from = static_cast<Address>(eval(args[0], s.line));
            const auto size = eval(args[1], s.line);
            if (size <= 0 || size > 0x10000) throw ScriptError(s.line, "readmem size out of range.");
            out.resize(static_cast<std::size_t>(size));
            if (aa_.process_.read(from, out.data(), out.size()) != out.size()) {
                throw ScriptError(s.line, "Can't read " + std::to_string(size) + " bytes at " + hex(from) + ".");
            }
            return out;
        }
        case Kind::Data: {
            const std::string kind = lower(s.text.substr(0, 2));
            const std::string rest = trim(std::string_view(s.text).substr(2));
            if (kind == "db") {
                // Hex bytes and 'text' / "text".
                for (std::size_t i = 0; i < rest.size();) {
                    const char c = rest[i];
                    if (c == '\'' || c == '"') {
                        const std::size_t end = rest.find(c, i + 1);
                        if (end == std::string::npos) throw ScriptError(s.line, "Missing a closing quote.");
                        for (std::size_t k = i + 1; k < end; ++k) out.push_back(static_cast<std::uint8_t>(rest[k]));
                        i = end + 1;
                    } else if (std::isspace(static_cast<unsigned char>(c)) || c == ',') {
                        ++i;
                    } else {
                        std::size_t j = i;
                        while (j < rest.size() && !std::isspace(static_cast<unsigned char>(rest[j])) && rest[j] != ',') ++j;
                        const std::int64_t v = eval(rest.substr(i, j - i), s.line);
                        if (v < -128 || v > 0xFF) throw ScriptError(s.line, "'" + rest.substr(i, j - i) + "' doesn't fit in a byte.");
                        out.push_back(static_cast<std::uint8_t>(v));
                        i = j;
                    }
                }
                return out;
            }
            const std::size_t width = kind == "dw" ? 2 : kind == "dd" ? 4 : 8;
            for (const auto& item : split_args(rest)) {
                std::string v = trim(item);
                std::uint64_t bits = 0;
                const std::string lv = lower(v);
                if (lv.rfind("(float)", 0) == 0) {
                    const float f = std::stof(v.substr(7));
                    std::uint32_t b;
                    std::memcpy(&b, &f, 4);
                    bits = b;
                } else if (lv.rfind("(double)", 0) == 0) {
                    const double d = std::stod(v.substr(8));
                    std::memcpy(&bits, &d, 8);
                } else {
                    bits = static_cast<std::uint64_t>(eval(v, s.line));
                }
                for (std::size_t b = 0; b < width; ++b) out.push_back(static_cast<std::uint8_t>(bits >> (8 * b)));
            }
            return out;
        }
        case Kind::Instruction: {
            std::string error;
            const std::string code = substitute(s.text, s.line);
            auto bytes = assemble(code, at, &error);
            if (!bytes) throw ScriptError(s.line, "Can't assemble '" + s.text + "': " + error);
            return *bytes;
        }
    }
    return out;
}

void ScriptRunner::directive(const std::string& name, const std::vector<std::string>& args, int line) {
    auto need = [&](std::size_t lo, std::size_t hi) {
        if (args.size() < lo || args.size() > hi) {
            throw ScriptError(line, name + " takes " + (lo == hi ? std::to_string(lo) : std::to_string(lo) + " to " + std::to_string(hi)) +
                                        " argument(s).");
        }
    };
    if (name == "define") {
        need(2, 2);
        defines_[lower(args[0])] = args[1];
    } else if (name == "label") {
        need(1, 64);
        for (const auto& a : args) declaredLabels_.insert(lower(a));
    } else if (name == "alloc") {
        need(2, 3);
        const std::string key = lower(args[0]);
        if (aa_.allocations_.count(owner_) && aa_.allocations_.at(owner_).count(key)) {
            throw ScriptError(line, "'" + args[0] + "' is already allocated by this script; disable it first.");
        }
        const std::int64_t size = eval(args[1], line);
        if (size <= 0 || size > 0x1000000) throw ScriptError(line, "alloc size out of range.");
        Address nearby = 0;
        if (args.size() == 3) {
            nearby = static_cast<Address>(eval(args[2], line));
        } else if (!aa_.modules_.modules().empty()) {
            nearby = aa_.modules_.modules().front().base;
        }
        AutoAssembler::Allocation a{0, static_cast<std::size_t>(size)};
        if (dry_) {
            // A stand-in address near where it would go (sizes of jumps come out the same).
            a.address = (nearby ? nearby : 0x10000000) - 0x10000000 - 0x100000 * (newAllocs_.size() + 1);
        } else {
            const auto p = aa_.process_.allocate(a.size, nearby);
            if (!p) throw ScriptError(line, "Couldn't allocate " + hex(a.size) + " bytes" + (nearby ? " near " + hex(nearby) : "") + ".");
            a.address = *p;
            result_.log.push_back("Allocated " + args[0] + " (" + hex(a.size) + " bytes) at " + hex(a.address) + ".");
        }
        newAllocs_[key] = a;
    } else if (name == "dealloc") {
        need(1, 1);
        deallocs_.push_back({lower(args[0]), line});
    } else if (name == "registersymbol") {
        need(1, 64);
        for (const auto& a : args) registers_.push_back({lower(a), line});
    } else if (name == "unregistersymbol") {
        need(1, 64);
        for (const auto& a : args) unregisters_.push_back({lower(a), line});
    } else if (name == "aobscan" || name == "aobscanmodule") {
        const bool inModule = name == "aobscanmodule";
        need(inModule ? 3 : 2, inModule ? 3 : 2);
        const std::string& pattern = args[inModule ? 2 : 1];
        Address start = 0, end = ~Address{0};
        if (inModule) {
            std::string module = args[1];
            if (module.size() >= 2 && module.front() == '"') module = module.substr(1, module.size() - 2);
            const ModuleInfo* found = nullptr;
            for (const auto& m : aa_.modules_.modules()) {
                if (lower(narrow(m.name)) == lower(module)) found = &m;
            }
            if (!found) throw ScriptError(line, "Module '" + module + "' isn't loaded.");
            start = found->base;
            end = found->base + found->size;
        }
        std::string error;
        const auto hits = find_pattern(aa_.process_, start, end, pattern, 2, &error);
        if (!error.empty()) throw ScriptError(line, "Bad pattern: " + error);
        if (hits.empty()) throw ScriptError(line, "The pattern for '" + args[0] + "' wasn't found (did the game update?).");
        if (hits.size() > 1) result_.log.push_back("Note: the pattern for " + args[0] + " matches more than once; using the first.");
        found_[lower(args[0])] = hits.front();
        result_.log.push_back("Found " + args[0] + " at " + hex(hits.front()) + ".");
    } else if (name == "assert") {
        need(2, 2);
        asserts_.push_back({args[0], args[1]});
        assertLines_.push_back(line);
    } else {
        throw ScriptError(line, "Unknown directive '" + name + "'.");
    }
}

ScriptResult ScriptRunner::run(std::string_view script, ScriptSection section) {
    const auto lines = section_lines(script, section);
    std::vector<Block> blocks;
    try {
        // 1. Directives, in order; everything else goes into blocks.
        static const std::set<std::string> directives{"alloc", "dealloc", "label", "define", "registersymbol",
                                                      "unregistersymbol", "aobscan", "aobscanmodule", "assert"};
        std::vector<Line> code;
        for (const auto& l : lines) {
            const auto open = l.text.find('(');
            if (open != std::string::npos && l.text.back() == ')') {
                const std::string name = lower(trim(std::string_view(l.text).substr(0, open)));
                if (directives.count(name)) {
                    directive(name, split_args(std::string_view(l.text).substr(open + 1, l.text.size() - open - 2)), l.number);
                    continue;
                }
            }
            code.push_back(l);
        }
        for (const auto& l : code) {
            const std::string low = lower(l.text);
            if (l.text.back() == ':' && l.text.find(' ') == std::string::npos || (l.text.back() == ':' && l.text.front() == '"')) {
                const std::string target = trim(std::string_view(l.text).substr(0, l.text.size() - 1));
                if (declaredLabels_.count(lower(target))) {
                    if (blocks.empty()) throw ScriptError(l.number, "Label '" + target + "' comes before any address line (like newmem:).");
                    blocks.back().statements.push_back({l.number, Kind::Label, lower(target)});
                } else {
                    blocks.push_back({l.number, target, {}});
                }
                continue;
            }
            if (blocks.empty()) throw ScriptError(l.number, "Code comes before any address line (like newmem: or \"Game.exe\"+1234:).");
            Statement s{l.number, Kind::Instruction, l.text};
            if (low.rfind("db ", 0) == 0 || low.rfind("dw ", 0) == 0 || low.rfind("dd ", 0) == 0 || low.rfind("dq ", 0) == 0) {
                s.kind = Kind::Data;
            } else if (low == "nop" || (low.rfind("nop ", 0) == 0 && low.find(',') == std::string::npos)) {
                s.kind = Kind::Nop;
                s.text = trim(std::string_view(l.text).substr(3));
            } else if (low.rfind("readmem(", 0) == 0 && low.back() == ')') {
                s.kind = Kind::Readmem;
                s.text = l.text.substr(8, l.text.size() - 9);
            }
            blocks.back().statements.push_back(s);
        }

        // 2. Asserts: check the game's bytes before anything is changed.
        for (std::size_t k = 0; k < asserts_.size(); ++k) {
            const auto at = static_cast<Address>(eval(asserts_[k].first, assertLines_[k]));
            const auto hits = find_pattern(aa_.process_, at, at + 64, asserts_[k].second, 1);
            if (hits.empty() || hits.front() != at) {
                throw ScriptError(assertLines_[k], "The bytes at " + asserts_[k].first + " aren't " + asserts_[k].second +
                                                       " (wrong game version, or the script is already enabled).");
            }
        }

        // 3. Lay out the code. Labels' addresses depend on instruction sizes and the other way
        //    round, so repeat until they settle (starting with each label at its block's start).
        for (const auto& b : blocks) {
            Address start = 0;
            try {
                start = static_cast<Address>(eval(b.start, b.line));
            } catch (const ScriptError&) {
            }
            for (const auto& s : b.statements) {
                if (s.kind == Kind::Label) labels_[s.text] = start;
            }
        }
        for (const auto& l : declaredLabels_) {
            if (!labels_.count(l)) throw ScriptError(0, "Label '" + l + "' is declared but never placed (add a line '" + l + ":').");
        }
        std::vector<ScriptWrite> writes;
        bool settled = false;
        for (int pass = 0; pass < 12 && !settled; ++pass) {
            writes.clear();
            std::map<std::string, Address> placed;
            for (const auto& b : blocks) {
                const auto start = static_cast<Address>(eval(b.start, b.line));
                Address pos = start;
                ScriptWrite w{start, {}};
                for (const auto& s : b.statements) {
                    if (s.kind == Kind::Label) {
                        placed[s.text] = pos;
                        continue;
                    }
                    const auto bytes = encode(s, pos);
                    w.bytes.insert(w.bytes.end(), bytes.begin(), bytes.end());
                    pos += bytes.size();
                }
                writes.push_back(std::move(w));
            }
            settled = placed == labels_;
            labels_ = placed;
        }
        if (!settled) throw ScriptError(0, "The labels' addresses didn't settle; simplify the jumps between blocks.");

        // Blocks in our own new memory are written first, so jumps from the game land on finished code.
        auto inNewMemory = [&](Address at) {
            for (const auto& [n, a] : newAllocs_) {
                if (at >= a.address && at < a.address + a.size) return true;
            }
            return false;
        };
        std::stable_partition(writes.begin(), writes.end(), [&](const ScriptWrite& w) { return inNewMemory(w.address); });
        for (const auto& w : writes) {
            for (const auto& [n, a] : newAllocs_) {
                if (w.address >= a.address && w.address < a.address + a.size && w.address + w.bytes.size() > a.address + a.size) {
                    throw ScriptError(0, "The code for " + n + " is bigger than its alloc (" + hex(a.size) + " bytes).");
                }
            }
        }
        result_.writes = writes;

        // 4. Write, keeping the original bytes so a failure can be undone.
        if (!dry_) {
            std::vector<ScriptWrite> originals;
            for (const auto& w : writes) {
                if (w.bytes.empty()) continue;
                ScriptWrite before{w.address, std::vector<std::uint8_t>(w.bytes.size())};
                const bool readable = aa_.process_.read(w.address, before.bytes.data(), before.bytes.size()) == before.bytes.size();
                const bool fresh = inNewMemory(w.address);
                bool written = false;
                if (readable) {
                    if (fresh) {
                        written = aa_.process_.write(w.address, w.bytes.data(), w.bytes.size());
                    } else {
                        written = with_threads_clear(aa_.process_.pid(), w.address, w.address + w.bytes.size(), true, [&] {
                            return aa_.process_.write(w.address, w.bytes.data(), w.bytes.size());
                        });
                    }
                }
                if (!written) {
                    for (auto it = originals.rbegin(); it != originals.rend(); ++it) {
                        aa_.process_.write(it->address, it->bytes.data(), it->bytes.size());
                    }
                    throw ScriptError(0, "Couldn't write " + std::to_string(w.bytes.size()) + " bytes at " + hex(w.address) + ".");
                }
                originals.push_back(std::move(before));
                result_.log.push_back("Wrote " + std::to_string(w.bytes.size()) + " bytes at " + hex(w.address) + ".");
            }
        }
    } catch (const ScriptError& e) {
        if (!dry_) {
            for (const auto& [n, a] : newAllocs_) aa_.process_.free(a.address);
        }
        result_.ok = false;
        result_.error = e.what();
        result_.line = e.line;
        return result_;
    }

    // 5. Remember allocations and symbols; free what the script deallocates.
    if (!dry_) {
        auto& mine = aa_.allocations_[owner_];
        for (const auto& [n, a] : newAllocs_) mine[n] = a;
        for (const auto& [name, line] : registers_) {
            if (auto v = lookup(name)) aa_.registered_[name] = static_cast<Address>(*v);
        }
        for (const auto& [name, line] : unregisters_) aa_.registered_.erase(name);
        if (!deallocs_.empty() && !result_.writes.empty()) {
            // Give threads that were running the injected code a moment to leave it.
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
        }
        for (const auto& [name, line] : deallocs_) {
            const auto it = mine.find(name);
            if (it == mine.end()) {
                result_.log.push_back("Note: nothing allocated as " + name + " to free.");
                continue;
            }
            // Only free it when no thread is running inside it.
            const Address base = it->second.address;
            const bool freed = with_threads_clear(aa_.process_.pid(), base, base + it->second.size, false,
                                                  [&] { return aa_.process_.free(base); });
            if (!freed) {
                result_.log.push_back("Note: " + name + " is still in use by the game, so it wasn't freed.");
                mine.erase(it);
                continue;
            }
            result_.log.push_back("Freed " + name + ".");
            mine.erase(it);
        }
        if (mine.empty()) aa_.allocations_.erase(owner_);
    }
    result_.ok = true;
    return result_;
}

// ---- AutoAssembler --------------------------------------------------------------------------

AutoAssembler::AutoAssembler(Process& process) : process_(process), modules_(process.modules()) {}

ScriptResult AutoAssembler::run(std::string_view script, ScriptSection section, const std::string& owner, bool dry_run) {
    // The assembler makes 64-bit code: in a 32-bit game it would crash it.
    if (process_.pointer_size() == 4) {
        ScriptResult refused;
        refused.error = "Auto Assembler scripts make 64-bit code, and this is a 32-bit game: they don't work in 32-bit games yet.";
        return refused;
    }
    ScriptRunner runner(*this, owner, dry_run);
    return runner.run(script, section);
}

std::optional<Address> AutoAssembler::symbol(std::string_view name) const {
    const auto it = registered_.find(lower(name));
    if (it == registered_.end()) return std::nullopt;
    return it->second;
}

std::map<std::string, Address> AutoAssembler::allocations(const std::string& owner) const {
    std::map<std::string, Address> out;
    if (const auto it = allocations_.find(owner); it != allocations_.end()) {
        for (const auto& [n, a] : it->second) out[n] = a.address;
    }
    return out;
}

void AutoAssembler::forget(const std::string& owner) {
    allocations_.erase(owner);
}

// ---- Templates ------------------------------------------------------------------------------

std::optional<std::string> injection_template(const Process& process, const ModuleMap& modules, Address address, bool aob,
                                              std::string* error) {
    auto fail = [&](const std::string& message) -> std::optional<std::string> {
        if (error) *error = message;
        return std::nullopt;
    };
    if (process.pointer_size() == 4) return fail("Code injection makes 64-bit code; it doesn't work in 32-bit games yet.");
    // Enough whole instructions to make room for a 5-byte jump.
    const auto code = disassemble(process, address, 8);
    std::vector<Instruction> taken;
    std::size_t covered = 0;
    for (const auto& i : code) {
        if (covered >= 5) break;
        taken.push_back(i);
        covered += i.length;
    }
    if (covered < 5) return fail("There isn't enough valid code at " + hex(address) + " to place a jump.");

    const ModuleInfo* module = modules.find(address);
    std::string where = module ? "\"" + narrow(module->name) + "\"+" + hex(address - module->base) : hex(address);
    std::string original;
    for (const auto& i : taken) {
        for (std::size_t b = 0; b < i.length; ++b) {
            char byte[4];
            std::snprintf(byte, sizeof(byte), "%02X", i.bytes[b]);
            original += (original.empty() ? "" : " ") + std::string(byte);
        }
    }

    std::string symbol = "newmem";
    std::string target = where;
    std::string aobLine;
    if (aob) {
        if (!module) return fail("AOB injection needs the code to be inside a module (Game.exe).");
        // Grow the pattern until it's unique in the module.
        std::vector<std::uint8_t> bytes(96);
        if (process.read(address, bytes.data(), bytes.size()) != bytes.size()) return fail("Can't read the code.");
        std::string pattern;
        bool unique = false;
        for (std::size_t n = std::max<std::size_t>(covered, 8); n <= bytes.size() && !unique; n += 4) {
            pattern.clear();
            for (std::size_t b = 0; b < n; ++b) {
                char byte[4];
                std::snprintf(byte, sizeof(byte), "%02X", bytes[b]);
                pattern += (pattern.empty() ? "" : " ") + std::string(byte);
            }
            const auto hits = find_pattern(process, module->base, module->base + module->size, pattern, 2);
            unique = hits.size() == 1;
        }
        if (!unique) return fail("Couldn't find a unique byte pattern here; use the address version instead.");
        symbol = "INJECT_" + hex(address - module->base);
        target = symbol;
        aobLine = "aobscanmodule(" + symbol + ", " + narrow(module->name) + ", " + pattern + ")\n";
    }

    std::string text;
    text += "{ MMOD code injection at " + where + "\n";
    text += "  Original code:\n";
    for (const auto& i : taken) text += "    " + i.text + "\n";
    text += "}\n";
    text += "[ENABLE]\n";
    text += aobLine;
    text += "alloc(newmem, 1000, " + target + ")\n";
    text += "label(code)\nlabel(return)\n";
    if (aob) text += "registersymbol(" + symbol + ")\n";
    text += "\nnewmem:\n  // Your code here: it runs before the original code.\n\n";
    text += "code:\n";
    for (const auto& i : taken) text += "  " + i.text + "\n";
    text += "  jmp return\n\n";
    text += target + ":\n  jmp newmem\n";
    if (covered > 5) text += "  nop " + hex(covered - 5) + "\n";  // script numbers are hex
    text += "return:\n\n";
    text += "[DISABLE]\n";
    text += target + ":\n  db " + original + "\n\n";
    if (aob) text += "unregistersymbol(" + symbol + ")\n";
    text += "dealloc(newmem)\n";
    return text;
}

}  // namespace mmod
