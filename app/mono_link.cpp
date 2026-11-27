#include "mono_link.hpp"

#include <mmod/core/helper.hpp>

#include "csharp_names.hpp"

namespace mmod::app {

MonoLink& MonoLink::instance() {
    static MonoLink* link = [] {
        auto* made = new MonoLink;
        // Names people gave obfuscated classes reach every connection.
        QObject::connect(&CSharpNames::instance(), &CSharpNames::changed, made, [made] {
            const auto names = CSharpNames::instance().all();
            for (auto& [pid, client] : made->clients_) {
                client->set_other_alphabets(CSharpNames::instance().otherAlphabets());
                client->set_renames(names);
            }
        });
        return made;
    }();
    return *link;
}

std::shared_ptr<mmod::mono::Client> MonoLink::client(std::uint32_t pid) {
    const auto it = clients_.find(pid);
    if (it == clients_.end()) return nullptr;
    // The helper may have left the game (the game clock released it, or the game closed).
    if (!it->second->helper().ping()) {
        clients_.erase(it);
        emit disconnected(pid);
        return nullptr;
    }
    return it->second;
}

std::shared_ptr<mmod::mono::Client> MonoLink::connect(const mmod::Process& process, QString* error) {
    if (auto existing = client(process.pid())) {
        // Still answering? (The helper may have been removed, e.g. by Tools > Test the helper.)
        if (existing->helper().ping()) return existing;
        clients_.erase(process.pid());
    }
    std::string why;
    std::shared_ptr<mmod::mono::Client> made =
        mmod::mono::Client::attach(process, mmod::ModuleMap(process.modules()), mmod::default_helper_path(), &why);
    if (!made) {
        if (error) *error = QString::fromStdString(why);
        return nullptr;
    }
    made->set_other_alphabets(CSharpNames::instance().otherAlphabets());
    made->set_renames(CSharpNames::instance().all());
    clients_[process.pid()] = made;
    emit connected(process.pid());
    return made;
}

void MonoLink::disconnect(const mmod::Process& process, bool unload) {
    const auto it = clients_.find(process.pid());
    if (it == clients_.end()) return;
    auto client = it->second;
    clients_.erase(it);
    if (unload) client->helper().unload(process, nullptr);
    emit disconnected(process.pid());
}

mmod::AutoAssembler::SymbolResolver monoSymbols(std::uint32_t pid) {
    return [pid](const std::string& name) -> std::optional<mmod::Address> {
        if (!mmod::mono::is_path(name)) return std::nullopt;
        auto client = MonoLink::instance().client(pid);
        if (!client) return std::nullopt;
        if (!mmod::mono::is_method_path(name)) return std::nullopt;  // not Class:Method
        return client->method_address(name);
    };
}

}  // namespace mmod::app
