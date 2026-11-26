#pragma once

#include <QObject>
#include <QString>

#include <cstdint>
#include <map>
#include <memory>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/mono.hpp>

namespace mmod::app {

// The connection to a Unity (Mono) game's C# runtime, shared by everything in this MMOD: the
// Unity tab, address lists, Lua scripts, Auto Assembler scripts and agents. Connecting loads
// MMOD's in-game helper (refused where anti-cheat runs), so it only happens when someone asks:
// the Unity tab's Connect button, an agent's mono_connect (with approval) or a Lua script.
class MonoLink final : public QObject {
    Q_OBJECT
public:
    static MonoLink& instance();

    // The connection to game `pid`, or null if not connected.
    // (Checks the helper still answers; drops the connection if not.)
    std::shared_ptr<mmod::mono::Client> client(std::uint32_t pid);
    // Connects (loading the helper) unless already connected.
    std::shared_ptr<mmod::mono::Client> connect(const mmod::Process& process, QString* error);
    // Drops the connection. With `unload`, also takes the helper out of the game (if nothing else
    // there needs it: pass false while the speedhack is in use).
    void disconnect(const mmod::Process& process, bool unload);

signals:
    void connected(quint32 pid);
    void disconnected(quint32 pid);

private:
    std::map<std::uint32_t, std::shared_ptr<mmod::mono::Client>> clients_;
};

// For Auto Assembler scripts: resolves "mono:Namespace.Class:Method" to the method's compiled
// code in game `pid`, while connected.
mmod::AutoAssembler::SymbolResolver monoSymbols(std::uint32_t pid);

}  // namespace mmod::app
