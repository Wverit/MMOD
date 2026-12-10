#include "mmod/core/dll.hpp"

#include "mmod/core/helper.hpp"
#include "mmod/core/pe.hpp"

// clang-format off
#include <windows.h>
#include <bcrypt.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
// clang-format on

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <system_error>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "wintrust.lib")
#pragma comment(lib, "crypt32.lib")

namespace mmod {
namespace {

std::string narrow(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::string trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ')) text.pop_back();
    return text;
}

// The signer's name from a WinVerifyTrust state (after a successful check).
std::string signerName(HANDLE state) {
    CRYPT_PROVIDER_DATA* data = WTHelperProvDataFromStateData(state);
    if (!data) return {};
    CRYPT_PROVIDER_SGNR* signer = WTHelperGetProvSignerFromChain(data, 0, FALSE, 0);
    if (!signer || !signer->pasCertChain || signer->csCertChain == 0) return {};
    PCCERT_CONTEXT cert = signer->pasCertChain[0].pCert;
    if (!cert) return {};
    wchar_t name[256] = {};
    if (CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, 256) <= 1) return {};
    return narrow(name);
}

void checkSignature(const std::filesystem::path& dll, DllCheck& check) {
    const std::wstring path = dll.wstring();
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_NONE;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    // Only what's on this PC: no certificate downloads or revocation lookups.
    trust.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_NONE;
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &trust);
    switch (status) {
    case ERROR_SUCCESS:
        check.signature = DllSignature::Signed;
        check.signer = signerName(trust.hWVTStateData);
        if (check.signer.empty()) check.signer = "an unnamed publisher";
        break;
    case TRUST_E_NOSIGNATURE:
    case TRUST_E_SUBJECT_FORM_UNKNOWN:
    case TRUST_E_PROVIDER_UNKNOWN:
        check.signature = DllSignature::Unsigned;
        break;
    case TRUST_E_BAD_DIGEST:
        check.signature = DllSignature::Bad;
        check.signer = "the file was changed after it was signed";
        break;
    case TRUST_E_EXPLICIT_DISTRUST:
        check.signature = DllSignature::Bad;
        check.signer = "its certificate is on Windows' list of certificates not to trust";
        break;
    case CERT_E_UNTRUSTEDROOT:
    case CERT_E_CHAINING:
        check.signature = DllSignature::Unverified;
        check.signer = "the certificate isn't one this PC knows (it may be self-signed)";
        break;
    case CERT_E_EXPIRED:
        check.signature = DllSignature::Unverified;
        check.signer = "the signing certificate has expired";
        break;
    default: {
        check.signature = DllSignature::Unverified;
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(status));
        check.signer = std::string("Windows couldn't confirm the signature (") + code + ")";
        break;
    }
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &action, &trust);
}

bool sameFile(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec) && !ec;
}

}  // namespace

std::string sha256_file(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string out;
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        std::vector<char> buffer(1 << 16);
        bool ok = true;
        while (in) {
            in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
            const auto got = in.gcount();
            if (got > 0 && BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(got), 0) != 0) {
                ok = false;
                break;
            }
        }
        unsigned char digest[32];
        if (ok && in.eof() && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
            char hex[65];
            for (int i = 0; i < 32; ++i) std::snprintf(hex + 2 * i, 3, "%02x", digest[i]);
            out = hex;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return out;
}

// Windows' "downloaded from the internet" mark: the Zone.Identifier stream browsers add to files.
void read_download_mark(const std::filesystem::path& file, DllCheck& check) {
    std::filesystem::path stream = file;
    stream += L":Zone.Identifier";
    std::ifstream in(stream);
    if (!in) return;
    std::string line;
    std::string host;
    std::string referrer;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.rfind("ZoneId=", 0) == 0) {
            const int zone = std::atoi(line.c_str() + 7);
            check.downloaded = zone >= 3;  // 3: internet, 4: untrusted sites
        } else if (line.rfind("HostUrl=", 0) == 0) {
            host = line.substr(8);
        } else if (line.rfind("ReferrerUrl=", 0) == 0) {
            referrer = line.substr(12);
        }
    }
    // about:internet is what Windows writes when it knows nothing more.
    if (host == "about:internet") host.clear();
    check.downloaded_from = !referrer.empty() ? referrer : host;
}

DllCheck check_dll(const std::filesystem::path& dll) {
    DllCheck check;
    std::error_code ec;
    check.size = std::filesystem::file_size(dll, ec);
    if (ec) {
        check.problem = "Can't read " + narrow(dll.wstring()) + ".";
        return check;
    }
    std::string error;
    const auto image = PeImage::from_file(dll, &error);
    if (!image) {
        check.problem = "This isn't a Windows program file (DLL)" + (error.empty() ? std::string(".") : ": " + error);
        return check;
    }
    check.is_dll = image->is_dll();
    check.is_64bit = image->is_64bit();
    if (!check.is_dll) {
        check.problem = "This is a program (EXE), not a DLL.";
        return check;
    }
    check.sha256 = sha256_file(dll);
    if (check.sha256.empty()) {
        check.problem = "Can't read " + narrow(dll.wstring()) + ".";
        return check;
    }
    checkSignature(dll, check);
    read_download_mark(dll, check);
    return check;
}

DllInjectResult inject_dll(const Process& process, const ModuleMap& modules, const std::filesystem::path& dll,
                           const std::string& expected_sha256) {
    DllInjectResult result;
    const auto findings = detect_anti_cheat_modules(modules);
    if (anti_cheat_running(findings)) {
        result.message = describe_anti_cheat(findings) + " MMOD is for single-player and offline games.";
        return result;
    }
    std::error_code ec;
    const auto path = std::filesystem::absolute(dll, ec);
    const DllCheck check = check_dll(path);
    if (!check.problem.empty()) {
        result.message = check.problem;
        return result;
    }
    if (check.sha256 != expected_sha256) {
        result.message = "The file changed after you checked it. Choose it again to see the new version.";
        return result;
    }
    const bool game64 = process.pointer_size() == 8;
    if (check.is_64bit != game64) {
        result.message = std::string("This is a ") + (check.is_64bit ? "64" : "32") + "-bit DLL and the game is " +
                         (game64 ? "64" : "32") + "-bit. Windows can only load a DLL into a game of the same kind.";
        return result;
    }
    for (const auto& m : process.modules()) {
        if (sameFile(m.path, path)) {
            result.message = "This DLL is already loaded in the game. Loading it again wouldn't run it again.";
            return result;
        }
    }
    std::string error;
    const auto loaded = load_library_in(process, path, std::chrono::seconds(10), &error);
    if (!loaded) {
        result.message = error;
        return result;
    }
    // The thread's result is only part of the module handle: the game's module list says for sure.
    for (const auto& m : process.modules()) {
        if (sameFile(m.path, path)) {
            result.ok = true;
            result.message = narrow(path.filename().wstring()) + " is loaded in the game.";
            return result;
        }
    }
    if (!loaded->finished) {
        result.message = "The DLL is still starting in the game after 10 seconds (its start-up code may be waiting "
                         "for something). It may finish loading later.";
    } else {
        result.message = "Windows couldn't load the DLL into the game. A DLL it needs may be missing (DLLs next to it "
                         "aren't searched), or its start-up code refused to load.";
    }
    return result;
}

}  // namespace mmod
