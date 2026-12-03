#include "mmod/core/trainer.hpp"

#include <windows.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <system_error>

namespace mmod::trainer {
namespace {

// The end of a trainer: [spec][spec size: 8 bytes][kMagic: 16 bytes].
constexpr char kMagic[16] = {'M', 'M', 'O', 'D', '-', 'T', 'R', 'A', 'I', 'N', 'E', 'R', '-', 'v', '1', '\0'};
// 1: one value per Value cheat. 2: a list of values, each with "restore". 3: values have a label and
// "editable", and cheats have choices. 4: Call cheats (a method and arguments; choices with
// arguments). 5: values have backup chains. 6: Call cheats have the object to call on. 7: chains
// have code signatures (they survive game updates). 8: values have a bit mask (true/false values in
// some bits of a byte). All are read.
constexpr std::uint32_t kFormat = 8;
constexpr std::size_t kMaxSpec = std::size_t{64} << 20;

std::string utf8(const std::wstring& text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring wide(const std::string& text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n);
    return out;
}

class Writer {
public:
    void u8(std::uint8_t v) { out.push_back(v); }
    void u32(std::uint32_t v) { raw(&v, sizeof v); }
    void u64(std::uint64_t v) { raw(&v, sizeof v); }
    void text(const std::string& s) {
        u32(static_cast<std::uint32_t>(s.size()));
        raw(s.data(), s.size());
    }
    void bytes(const std::vector<std::uint8_t>& b) {
        u32(static_cast<std::uint32_t>(b.size()));
        raw(b.data(), b.size());
    }
    std::vector<std::uint8_t> out;

private:
    void raw(const void* p, std::size_t n) {
        const auto* b = static_cast<const std::uint8_t*>(p);
        out.insert(out.end(), b, b + n);
    }
};

class Reader {
public:
    explicit Reader(const std::vector<std::uint8_t>& in) : in_(in) {}
    bool ok() const { return ok_; }
    std::uint8_t u8() {
        std::uint8_t v = 0;
        raw(&v, sizeof v);
        return v;
    }
    std::uint32_t u32() {
        std::uint32_t v = 0;
        raw(&v, sizeof v);
        return v;
    }
    std::uint64_t u64() {
        std::uint64_t v = 0;
        raw(&v, sizeof v);
        return v;
    }
    std::string text() {
        const std::uint32_t n = u32();
        if (!fits(n)) return {};
        std::string s(reinterpret_cast<const char*>(in_.data() + at_), n);
        at_ += n;
        return s;
    }
    std::vector<std::uint8_t> bytes() {
        const std::uint32_t n = u32();
        if (!fits(n)) return {};
        std::vector<std::uint8_t> b(in_.begin() + static_cast<std::ptrdiff_t>(at_),
                                    in_.begin() + static_cast<std::ptrdiff_t>(at_ + n));
        at_ += n;
        return b;
    }
    bool fits(std::size_t n) {
        if (!ok_ || n > in_.size() - at_) ok_ = false;
        return ok_;
    }

private:
    void raw(void* p, std::size_t n) {
        if (!fits(n)) return;
        std::memcpy(p, in_.data() + at_, n);
        at_ += n;
    }
    const std::vector<std::uint8_t>& in_;
    std::size_t at_ = 0;
    bool ok_ = true;
};

// A file's name as UTF-8 (path::string() throws for names the ANSI code page can't hold).
std::string nameOf(const std::filesystem::path& path) {
    return utf8(path.filename().wstring());
}

bool read_file(const std::filesystem::path& path, std::vector<std::uint8_t>* out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        if (error) *error = "Can't open " + nameOf(path) + ".";
        return false;
    }
    out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// Where the runtime itself ends in a file (its size when there's no spec), and the spec's bytes.
std::size_t split(const std::vector<std::uint8_t>& file, std::vector<std::uint8_t>* spec) {
    constexpr std::size_t tail = sizeof(std::uint64_t) + sizeof kMagic;
    if (file.size() < tail || std::memcmp(file.data() + file.size() - sizeof kMagic, kMagic, sizeof kMagic) != 0) {
        return file.size();
    }
    std::uint64_t size = 0;
    std::memcpy(&size, file.data() + file.size() - tail, sizeof size);
    if (size > file.size() - tail || size > kMaxSpec) return file.size();
    const std::size_t start = file.size() - tail - static_cast<std::size_t>(size);
    if (spec) spec->assign(file.begin() + static_cast<std::ptrdiff_t>(start), file.end() - static_cast<std::ptrdiff_t>(tail));
    return start;
}

}  // namespace

std::vector<std::uint8_t> write_spec(const Spec& spec) {
    Writer w;
    w.u32(kFormat);
    w.text(spec.title);
    w.text(utf8(spec.process));
    w.u32(static_cast<std::uint32_t>(spec.cheats.size()));
    for (const Cheat& c : spec.cheats) {
        w.u8(static_cast<std::uint8_t>(c.kind));
        w.text(c.name);
        w.text(c.hotkey);
        w.u32(static_cast<std::uint32_t>(c.values.size()));
        for (const HeldValue& v : c.values) {
            w.text(utf8(v.path.module));
            w.u64(v.path.base);
            w.u32(static_cast<std::uint32_t>(v.path.offsets.size()));
            for (const std::int64_t o : v.path.offsets) w.u64(static_cast<std::uint64_t>(o));
            w.text(std::string(to_string(v.type)));
            w.bytes(v.bytes);
            w.u8(v.restore ? 1 : 0);
            w.text(v.label);
            w.u8(v.editable ? 1 : 0);
            w.u32(static_cast<std::uint32_t>(v.backups.size()));
            for (const PointerPath& b : v.backups) {
                w.text(utf8(b.module));
                w.u64(b.base);
                w.u32(static_cast<std::uint32_t>(b.offsets.size()));
                for (const std::int64_t o : b.offsets) w.u64(static_cast<std::uint64_t>(o));
                w.text(b.signature);
            }
            w.text(v.path.signature);
            w.u8(v.bitMask);
        }
        w.u32(static_cast<std::uint32_t>(c.choices.size()));
        for (const Choice& choice : c.choices) {
            w.text(choice.label);
            w.u32(static_cast<std::uint32_t>(choice.bytes.size()));
            for (const auto& b : choice.bytes) w.bytes(b);
            w.u32(static_cast<std::uint32_t>(choice.arguments.size()));
            for (const auto& a : choice.arguments) w.text(a);
        }
        w.text(c.script);
        w.text(c.method);
        w.u32(static_cast<std::uint32_t>(c.arguments.size()));
        for (const auto& a : c.arguments) w.text(a);
        w.text(c.on);
    }
    return std::move(w.out);
}

std::optional<Spec> read_spec(const std::vector<std::uint8_t>& bytes, std::string* error) {
    auto fail = [&](const char* why) -> std::optional<Spec> {
        if (error) *error = why;
        return std::nullopt;
    };
    Reader r(bytes);
    const std::uint32_t format = r.u32();
    if (!r.ok()) return fail("The trainer's cheat list is damaged.");
    if (format < 1 || format > kFormat) return fail("This trainer was made by a newer version of MMOD.");
    Spec spec;
    spec.title = r.text();
    spec.process = wide(r.text());
    const std::uint32_t count = r.u32();
    if (!r.ok() || count > 10'000) return fail("The trainer's cheat list is damaged.");
    for (std::uint32_t i = 0; i < count && r.ok(); ++i) {
        Cheat c;
        const std::uint8_t kind = r.u8();
        if (kind < 1 || kind > (format >= 4 ? 4 : 3)) return fail("The trainer has a cheat of an unknown kind.");
        c.kind = static_cast<Cheat::Kind>(kind);
        c.name = r.text();
        c.hotkey = r.text();
        auto readValue = [&](HeldValue& v) {
            v.path.module = wide(r.text());
            v.path.base = static_cast<Address>(r.u64());
            const std::uint32_t offsets = r.u32();
            if (!r.fits(std::size_t{offsets} * 8)) return false;
            for (std::uint32_t k = 0; k < offsets; ++k) v.path.offsets.push_back(static_cast<std::int64_t>(r.u64()));
            const auto type = value_type_from_string(r.text());
            if (r.ok() && !type) return false;
            v.type = type.value_or(ValueType::Int32);
            v.bytes = r.bytes();
            return true;
        };
        if (format == 1) {
            // One value, written for every cheat (scripts had an empty one).
            HeldValue v;
            if (!readValue(v)) {
                if (!r.ok()) break;
                return fail("The trainer has a value of an unknown type.");
            }
            if (c.kind == Cheat::Kind::Value) c.values.push_back(std::move(v));
        } else {
            const std::uint32_t values = r.u32();
            if (!r.ok()) break;
            if (values > 10'000) return fail("The trainer's cheat list is damaged.");
            for (std::uint32_t k = 0; k < values && r.ok(); ++k) {
                HeldValue v;
                if (!readValue(v)) {
                    if (!r.ok()) break;
                    return fail("The trainer has a value of an unknown type.");
                }
                v.restore = r.u8() != 0;
                if (format >= 3) {
                    v.label = r.text();
                    v.editable = r.u8() != 0;
                }
                if (format >= 5) {
                    const std::uint32_t backups = r.u32();
                    if (!r.ok()) break;
                    if (backups > 1'000) return fail("The trainer's cheat list is damaged.");
                    for (std::uint32_t j = 0; j < backups && r.ok(); ++j) {
                        PointerPath b;
                        b.module = wide(r.text());
                        b.base = static_cast<Address>(r.u64());
                        const std::uint32_t offsets = r.u32();
                        if (!r.fits(std::size_t{offsets} * 8)) break;
                        for (std::uint32_t k = 0; k < offsets; ++k) b.offsets.push_back(static_cast<std::int64_t>(r.u64()));
                        if (format >= 7) b.signature = r.text();
                        v.backups.push_back(std::move(b));
                    }
                }
                if (format >= 7) v.path.signature = r.text();
                if (format >= 8) {
                    const std::uint8_t mask = r.u8();
                    if (v.type == ValueType::Bool) v.bitMask = mask;
                }
                c.values.push_back(std::move(v));
            }
        }
        if (format >= 3) {
            const std::uint32_t choices = r.u32();
            if (!r.ok()) break;
            if (choices > 1'000) return fail("The trainer's cheat list is damaged.");
            for (std::uint32_t k = 0; k < choices && r.ok(); ++k) {
                Choice choice;
                choice.label = r.text();
                const std::uint32_t n = r.u32();
                if (!r.ok()) break;
                // One setting per value, each as long as that value: anything else would be
                // written over the wrong bytes.
                if (n != c.values.size()) return fail("The trainer has a cheat whose choices don't match its values.");
                for (std::uint32_t j = 0; j < n && r.ok(); ++j) {
                    choice.bytes.push_back(r.bytes());
                    if (r.ok() && choice.bytes.back().size() != c.values[j].bytes.size()) {
                        return fail("The trainer has a cheat whose choices don't match its values.");
                    }
                }
                if (format >= 4) {
                    const std::uint32_t args = r.u32();
                    if (!r.ok()) break;
                    if (args > 64) return fail("The trainer's cheat list is damaged.");
                    for (std::uint32_t j = 0; j < args && r.ok(); ++j) choice.arguments.push_back(r.text());
                }
                c.choices.push_back(std::move(choice));
            }
        }
        c.script = r.text();
        if (format >= 4) {
            c.method = r.text();
            const std::uint32_t args = r.u32();
            if (!r.ok()) break;
            if (args > 64) return fail("The trainer's cheat list is damaged.");
            for (std::uint32_t j = 0; j < args && r.ok(); ++j) c.arguments.push_back(r.text());
            if (format >= 6) c.on = r.text();
            // A call's choices each give all of its arguments.
            if (r.ok() && c.kind == Cheat::Kind::Call) {
                if (c.method.empty()) return fail("The trainer has a game function cheat without a function.");
                for (const Choice& choice : c.choices) {
                    if (choice.arguments.size() != c.arguments.size()) {
                        return fail("The trainer has a cheat whose choices don't match its arguments.");
                    }
                }
            }
        }
        spec.cheats.push_back(std::move(c));
    }
    if (!r.ok()) return fail("The trainer's cheat list is damaged.");
    return spec;
}

bool make_trainer(const std::filesystem::path& runtime, const Spec& spec, const std::filesystem::path& out,
                  std::string* error) {
    std::vector<std::uint8_t> file;
    if (!read_file(runtime, &file, error)) return false;
    file.resize(split(file, nullptr));  // a trainer given as the runtime: drop its cheats
    const std::vector<std::uint8_t> body = write_spec(spec);
    file.insert(file.end(), body.begin(), body.end());
    const std::uint64_t size = body.size();
    const auto* s = reinterpret_cast<const std::uint8_t*>(&size);
    file.insert(file.end(), s, s + sizeof size);
    file.insert(file.end(), kMagic, kMagic + sizeof kMagic);

    // Written next to the target, then moved over it: no half-written trainers.
    std::filesystem::path temp = out;
    temp += L".partial";
    {
        std::ofstream o(temp, std::ios::binary | std::ios::trunc);
        if (o) o.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
        if (o) o.flush();
        const bool written = static_cast<bool>(o);
        o.close();
        if (!written || o.fail()) {
            std::error_code ec;
            std::filesystem::remove(temp, ec);
            if (error) *error = "Can't write " + nameOf(out) + " (is the disk full?).";
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), out.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        const DWORD code = GetLastError();
        std::error_code ec;
        std::filesystem::remove(temp, ec);
        if (error) {
            *error = "Can't write " + nameOf(out) + ": " + std::system_category().message(static_cast<int>(code));
        }
        return false;
    }
    return true;
}

std::optional<Spec> embedded_spec(const std::filesystem::path& exe, std::string* error) {
    std::vector<std::uint8_t> file;
    if (!read_file(exe, &file, error)) return std::nullopt;
    std::vector<std::uint8_t> spec;
    if (split(file, &spec) == file.size()) {
        if (error) error->clear();
        return std::nullopt;
    }
    return read_spec(spec, error);
}

}  // namespace mmod::trainer
