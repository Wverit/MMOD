#pragma once

// Loading a DLL of the user's choice into the game (Tools > Inject a DLL in the window).
//
// A DLL runs with the same rights as the game and as the user: it can do anything a program
// can. MMOD can't tell whether one is safe, so check_dll() gathers what can be known about the
// file for the user to judge (who signed it, whether it was downloaded, its SHA-256 to look up),
// and inject_dll() loads it the normal Windows way (LoadLibrary), only into games without
// anti-cheat. Only people start this, from the window: it isn't offered to agents, Lua scripts,
// tables or trainers, so nothing downloaded can load a DLL on its own.

#include <cstdint>
#include <filesystem>
#include <string>

#include "mmod/core/process.hpp"

namespace mmod {

enum class DllSignature {
    Unsigned,    // no digital signature (most mod DLLs)
    Signed,      // a valid signature from a certificate Windows trusts
    Unverified,  // signed, but the publisher can't be confirmed here (self-signed, expired, not known
                 // to this PC): no better than unsigned
    Bad,         // the file was changed after it was signed, or the certificate is on Windows' blocklist
};

struct DllCheck {
    std::string problem;      // why the file can't be used at all ("" if it can be)
    bool is_dll = false;
    bool is_64bit = false;
    std::uint64_t size = 0;
    std::string sha256;       // lower-case hex
    DllSignature signature = DllSignature::Unsigned;
    std::string signer;       // who signed it (Signed), or why it can't be trusted (Unverified, Bad)
    bool downloaded = false;  // Windows marked it as coming from the internet
    std::string downloaded_from;  // the page or address it came from, when Windows recorded one
};

// Looks at a DLL file without loading it. The signature check uses only what's on this PC (no
// network).
DllCheck check_dll(const std::filesystem::path& dll);
// Windows' "downloaded from the internet" mark on any file (check_dll reads it for DLLs): sets
// `downloaded` and `downloaded_from` of `check`.
void read_download_mark(const std::filesystem::path& file, DllCheck& check);
// The file's SHA-256 in lower-case hex, or "" if it can't be read.
std::string sha256_file(const std::filesystem::path& file);

struct DllInjectResult {
    bool ok = false;
    std::string message;  // what happened, for people
};

// Loads `dll` into the game with LoadLibrary. Refuses if anti-cheat is running in it (judged from
// `modules`, a fresh list), if the DLL doesn't match the game (32/64-bit), if it's already loaded,
// or if the file's SHA-256 isn't `expected_sha256` any more (it changed after the user checked it).
DllInjectResult inject_dll(const Process& process, const ModuleMap& modules, const std::filesystem::path& dll,
                           const std::string& expected_sha256);

}  // namespace mmod
