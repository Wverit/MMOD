#include "target_text.hpp"

#include <QCoreApplication>

#include <memory>

#include <mmod/core/godot.hpp>
#include <mmod/core/unreal_path.hpp>

#include "address_list.hpp"
#include "format.hpp"
#include "mono_link.hpp"

namespace mmod::app {
namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("TargetText", text);
}

}  // namespace

const mmod::godot::Reader* godotReader(const mmod::Process& process, QString* error) {
    // One per game (by its Process object and PID); made again if the game no longer looks right.
    struct Cached {
        const mmod::Process* process = nullptr;
        std::uint32_t pid = 0;
        std::unique_ptr<mmod::godot::Reader> reader;
    };
    static Cached cached;
    if (cached.reader && cached.process == &process && cached.pid == process.pid() &&
        cached.reader->class_name(cached.reader->tree()) == "SceneTree") {
        return cached.reader.get();
    }
    cached = {};
    std::string why;
    const mmod::ModuleMap modules(process.modules());
    if (!mmod::godot::is_godot(process, modules)) {
        if (error) *error = tr("This isn't a Godot game, so godot: paths don't work here.");
        return nullptr;
    }
    cached.reader = mmod::godot::Reader::attach(process, modules, &why);
    if (!cached.reader) {
        if (error) *error = QString::fromStdString(why);
        return nullptr;
    }
    cached.process = &process;
    cached.pid = process.pid();
    return cached.reader.get();
}

bool isUnrealPathText(const QString& text) {
    const QString t = text.trimmed().toLower();
    return t == "player" || t == "world" || t.startsWith("player.") || t.startsWith("world.") || t.startsWith("player[") ||
           t.startsWith("object:");
}

std::optional<mmod::Address> resolveTargetText(const QString& text, const mmod::Process* process,
                                               const mmod::ModuleMap& modules, const mmod::unreal::Reader* reader,
                                               QString* error) {
    QString ignored;
    QString& problem = error ? *error : ignored;
    if (!process) {
        problem = tr("Attach to a game first.");
        return std::nullopt;
    }
    if (mmod::mono::is_path(text.trimmed().toStdString())) {
        auto client = MonoLink::instance().client(process->pid());
        if (!client) {
            problem = tr("Connect to the game's C# code first (the Unity tab's Connect button).");
            return std::nullopt;
        }
        std::string why;
        const std::string t = text.trimmed().toStdString();
        if (mmod::mono::is_method_path(t)) {  // mono:Class:Method -> its code
            const auto at = client->method_address(t, &why);
            if (!at) problem = QString::fromStdString(why);
            return at;
        }
        const auto found = mmod::mono::resolve_path(*client, *process, t, &why);
        if (!found) {
            problem = QString::fromStdString(why);
            return std::nullopt;
        }
        const auto at = mmod::resolve(*process, modules, found->path);
        if (!at) problem = tr("%1 can't be followed right now (an object on the way is missing).").arg(text.trimmed());
        return at;
    }
    if (mmod::godot::is_path(text.trimmed().toStdString())) {
        const auto* godot = godotReader(*process, &problem);
        if (!godot) return std::nullopt;
        std::string why;
        const auto found = mmod::godot::resolve_path(*godot, text.trimmed().toStdString(), &why);
        if (!found) {
            problem = QString::fromStdString(why);
            return std::nullopt;
        }
        const auto at = mmod::resolve(*process, modules, found->path);
        if (!at) problem = tr("%1 can't be followed right now.").arg(text.trimmed());
        return at;
    }
    if (isUnrealPathText(text)) {
        if (!reader) {
            problem = tr("This isn't an Unreal Engine game (or it hasn't been recognised yet).");
            return std::nullopt;
        }
        std::string why;
        const auto found = mmod::unreal::resolve_path(*reader, *process, modules, text.trimmed().toStdString(), &why);
        if (!found) {
            problem = QString::fromStdString(why);
            return std::nullopt;
        }
        if (found->is_object) return found->object;
        const auto at = mmod::resolve(*process, modules, found->path);
        if (!at) problem = tr("%1 can't be followed right now.").arg(text.trimmed());
        return at;
    }
    AddressEntry e;
    if (!parseAddressText(text, &e.module, &e.offset, &e.offsets)) {
        problem = tr("'%1' isn't an address, Module.exe+offset, pointer chain, Unreal path or Mono path.").arg(text.trimmed());
        return std::nullopt;
    }
    const auto at = mmod::resolve(*process, modules, e.path());
    if (!at) problem = tr("%1 can't be followed right now.").arg(addressText(e));
    return at;
}

QString addressWhere(mmod::Address address, const mmod::ModuleMap& modules) {
    if (const auto* module = modules.find(address)) {
        return formatModuleOffset(QString::fromStdWString(module->name), address - module->base);
    }
    return formatAddress(address);
}

}  // namespace mmod::app
