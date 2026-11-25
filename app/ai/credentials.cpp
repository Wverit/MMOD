#include "credentials.hpp"

#include <windows.h>
#include <wincred.h>

#include <QByteArray>

namespace mmod::app::credentials {
namespace {

const wchar_t* kTarget = L"MMOD/ClaudeApiKey";

}  // namespace

QString loadApiKey() {
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(kTarget, CRED_TYPE_GENERIC, 0, &credential)) return {};
    const QByteArray bytes(reinterpret_cast<const char*>(credential->CredentialBlob),
                           static_cast<qsizetype>(credential->CredentialBlobSize));
    CredFree(credential);
    return QString::fromUtf8(bytes);
}

bool saveApiKey(const QString& key) {
    QByteArray bytes = key.trimmed().toUtf8();
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<wchar_t*>(kTarget);
    credential.CredentialBlobSize = static_cast<DWORD>(bytes.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(bytes.data());
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    wchar_t user[] = L"MMOD";
    credential.UserName = user;
    const bool ok = CredWriteW(&credential, 0) != FALSE;
    bytes.fill('\0');  // don't leave the key lying around in memory
    return ok;
}

void deleteApiKey() {
    CredDeleteW(kTarget, CRED_TYPE_GENERIC, 0);
}

}  // namespace mmod::app::credentials
