#include "lua_runtime.hpp"

#include <QTimer>

#include <mmod/core/mono.hpp>
#include <mmod/core/unreal_path.hpp>

#include "address_list.hpp"
#include "csharp_names.hpp"
#include "csharp_source.hpp"
#include "decompile_panel.hpp"
#include "mono_link.hpp"
#include "game_clock.hpp"
#include "target_text.hpp"

namespace mmod::app {

LuaRuntime::LuaRuntime(QObject* parent)
    : QObject(parent), engine_(std::make_unique<mmod::scripting::LuaEngine>(*this)) {
    pump_ = new QTimer(this);
    pump_->setInterval(10);
    connect(pump_, &QTimer::timeout, this, [this] {
        engine_->update();
        changed();
    });
}

LuaRuntime::~LuaRuntime() {
    // No onDisable() now: what it would use (the game, the address list) may already be gone.
    // The window stops scripts properly (with onDisable) when it closes or detaches.
    engine_->stopAll(false);
}

void LuaRuntime::setTarget(mmod::Process* process, const mmod::ModuleMap& modules,
                           std::shared_ptr<mmod::AutoAssembler> assembler) {
    process_ = process;
    modules_ = modules;
    assembler_ = std::move(assembler);
    if (!process) reader_.reset();
    engine_->setTarget(process, modules, reader_, assembler_);
    changed();
}

void LuaRuntime::setModules(const mmod::ModuleMap& modules) {
    modules_ = modules;
    engine_->setModules(modules);
}

void LuaRuntime::setReader(std::shared_ptr<mmod::unreal::Reader> reader) {
    reader_ = std::move(reader);
    engine_->setReader(reader_);
}

void LuaRuntime::setAssembler(std::shared_ptr<mmod::AutoAssembler> assembler) {
    assembler_ = std::move(assembler);
    engine_->setAssembler(assembler_);
}

mmod::scripting::LuaResult LuaRuntime::run(const QString& code, const QString& owner, bool console) {
    auto result = engine_->run(code.toStdString(), owner.toStdString(), console);
    if (result.ok && !console) emit scriptRan(owner, code);
    changed();
    return result;
}

void LuaRuntime::stop(const QString& owner) {
    engine_->stop(owner.toStdString());
    changed();
}

QString LuaRuntime::undo(const QString& owner) {
    const auto text = engine_->undo(owner.toStdString());
    changed();
    return QString::fromStdString(text);
}

bool LuaRuntime::isRunning(const QString& owner) const {
    return engine_->isRunning(owner.toStdString());
}

QStringList LuaRuntime::runningScripts() const {
    QStringList out;
    for (const auto& owner : engine_->runningOwners()) out << QString::fromStdString(owner);
    return out;
}

QStringList LuaRuntime::activeScripts() const {
    QStringList out;
    for (const auto& owner : engine_->activeOwners()) out << QString::fromStdString(owner);
    return out;
}

void LuaRuntime::changed() {
    if (engine_->needsUpdates()) {
        if (!pump_->isActive()) pump_->start();
    } else {
        pump_->stop();
    }
    auto running = engine_->runningOwners();
    if (running != lastRunning_) {
        lastRunning_ = std::move(running);
        emit stateChanged();
    }
}

void LuaRuntime::print(const std::string& owner, const std::string& text) {
    emit printed(QString::fromStdString(owner), QString::fromStdString(text));
}

std::optional<mmod::Address> LuaRuntime::resolve(const std::string& text, std::string* error) {
    QString problem;
    const auto at = resolveTargetText(QString::fromStdString(text), process_, modules_, reader_.get(), &problem);
    if (!at && error) *error = problem.toStdString();
    return at;
}

std::vector<mmod::scripting::LuaListEntry> LuaRuntime::addressList() {
    std::vector<mmod::scripting::LuaListEntry> out;
    if (!addressList_) return out;
    for (int r = 0; r < addressList_->rowCount(); ++r) {
        const auto& e = addressList_->entry(r);
        mmod::scripting::LuaListEntry item;
        item.description = e.description.toStdString();
        item.address = addressText(e).toStdString();
        item.type = std::string(mmod::to_string(e.type));
        const QString value = addressList_->data(addressList_->index(r, AddressListModel::ValueColumn), Qt::DisplayRole).toString();
        item.value = value == QLatin1String("??") ? std::string() : value.toStdString();
        item.frozen = e.frozen;
        out.push_back(std::move(item));
    }
    return out;
}

bool LuaRuntime::addAddress(const std::string& target, const std::string& type, const std::string& description,
                            std::string* error) {
    if (!addressList_) return LuaHost::addAddress(target, type, description, error);
    const QString text = QString::fromStdString(target).trimmed();
    mmod::PointerPath path;
    mmod::ValueType valueType = mmod::ValueType::Int32;
    int length = 4;
    quint8 bitMask = 0;  // an Unreal bool: its bits in the byte
    QString source;
    if (mmod::mono::is_path(text.toStdString())) {
        auto* client = monoClient(error);
        if (!client) return false;
        const auto found = mmod::mono::resolve_path(*client, *process_, text.toStdString(), error);
        if (!found) return false;
        const auto vt = mmod::mono::value_type_of(found->field);
        if (!vt) {
            *error = text.toStdString() + " isn't a number or a boolean.";
            return false;
        }
        path = found->path;
        valueType = vt->first;
        length = vt->second;
        if (!mmod::mono::is_object_path(text.toStdString())) source = text;
    } else if (mmod::godot::is_path(text.toStdString())) {
        QString why;
        const auto* godot = process_ ? godotReader(*process_, &why) : nullptr;
        if (!godot) {
            *error = process_ ? why.toStdString() : "Not attached to a game.";
            return false;
        }
        const auto found = mmod::godot::resolve_path(*godot, text.toStdString(), error);
        if (!found) return false;
        if (!found->value_type) {
            *error = text.toStdString() + " isn't a number or a boolean.";
            return false;
        }
        path = found->path;
        valueType = found->value_type->first;
        length = found->value_type->second;
    } else if (isUnrealPathText(text)) {
        if (!reader_ || !process_) {
            *error = "Unreal paths only work in Unreal Engine games.";
            return false;
        }
        const auto found = mmod::unreal::resolve_path(*reader_, *process_, modules_, text.toStdString(), error);
        if (!found) return false;
        const auto vt = found->is_object ? std::nullopt : mmod::unreal::value_type_of(found->property);
        if (!vt) {
            *error = text.toStdString() + " isn't a number or a boolean.";
            return false;
        }
        path = mmod::unreal::value_path(*found);
        valueType = vt->first;
        length = vt->second;
        if (found->property.type == "BoolProperty") bitMask = found->property.bool_mask;
    } else {
        AddressEntry e;
        if (!parseAddressText(text, &e.module, &e.offset, &e.offsets)) {
            *error = "'" + target + "' isn't an address, Module.exe+offset, pointer chain or Unreal path.";
            return false;
        }
        path = e.path();
        if (!type.empty()) {
            const auto vt = mmod::value_type_from_string(type);
            if (!vt || !mmod::is_numeric(*vt)) {
                *error = "Use a number type: int8, int16, int32, int64, float, double or bool.";
                return false;
            }
            valueType = *vt;
        }
        length = static_cast<int>(mmod::fixed_size(valueType));
    }
    const QString label = QString::fromStdString(description);
    const int row = addressList_->addPath(path, valueType, length, label, source);
    if (bitMask) addressList_->setBitMask(row, bitMask);
    // Undo removes the entry again.
    engine_->addUndoAction([model = addressList_, path, label] {
        if (!model) return;
        for (int r = model->rowCount() - 1; r >= 0; --r) {
            if (model->entry(r).path() == path && model->entry(r).description == label) {
                model->removeRows(r, 1);
                return;
            }
        }
    });
    return true;
}

bool LuaRuntime::setAddressValue(int index, const std::string& value, std::string* error) {
    if (!addressList_) return LuaHost::setAddressValue(index, value, error);
    // Remember the old value for undo.
    const auto& entry = addressList_->entry(index);
    if (const auto at = addressList_->resolve(entry)) engine_->remember(*at, static_cast<std::size_t>(entry.length));
    if (!addressList_->setData(addressList_->index(index, AddressListModel::ValueColumn), QString::fromStdString(value),
                               Qt::EditRole)) {
        *error = "Couldn't set '" + addressList_->entry(index).description.toStdString() + "' to " + value + ".";
        return false;
    }
    return true;
}

bool LuaRuntime::setAddressFrozen(int index, bool frozen, std::string* error) {
    if (!addressList_) return LuaHost::setAddressFrozen(index, frozen, error);
    const AddressEntry entry = addressList_->entry(index);
    if (entry.frozen == frozen) return true;
    // The value as it is now (undo puts it back after unfreezing).
    if (const auto at = addressList_->resolve(entry)) engine_->remember(*at, static_cast<std::size_t>(entry.length));
    if (!addressList_->setData(addressList_->index(index, AddressListModel::FreezeColumn),
                               frozen ? Qt::Checked : Qt::Unchecked, Qt::CheckStateRole)) {
        *error = "Couldn't " + std::string(frozen ? "freeze '" : "unfreeze '") + entry.description.toStdString() + "'.";
        return false;
    }
    // Undo sets the freeze back the way it was.
    engine_->addUndoAction([model = addressList_, path = entry.path(), label = entry.description, was = entry.frozen] {
        if (!model) return;
        for (int r = model->rowCount() - 1; r >= 0; --r) {
            if (model->entry(r).path() == path && model->entry(r).description == label) {
                model->setData(model->index(r, AddressListModel::FreezeColumn), was ? Qt::Checked : Qt::Unchecked,
                               Qt::CheckStateRole);
                return;
            }
        }
    });
    return true;
}

std::optional<double> LuaRuntime::clockSpeed() {
    if (!clock_) return std::nullopt;
    return clock_->speed();
}

bool LuaRuntime::setClockSpeed(double speed, std::string* error) {
    if (!clock_) return LuaHost::setClockSpeed(speed, error);
    const double previous = clock_->speed();
    QString problem;
    if (!clock_->setSpeed(speed, &problem)) {
        *error = problem.toStdString();
        return false;
    }
    // Undo (an agent's run_lua) puts the old speed back.
    engine_->addUndoAction([clock = std::weak_ptr<GameClock>(clock_), previous] {
        if (const auto c = clock.lock()) {
            QString ignored;
            c->setSpeed(previous, &ignored);
        }
    });
    return true;
}

std::optional<mmod::StructDef> LuaRuntime::structDef(const std::string& name) {
    return structs_ ? structs_(QString::fromStdString(name)) : std::nullopt;
}

}  // namespace mmod::app

namespace mmod::app {

mmod::mono::Client* LuaRuntime::monoClient(std::string* error) {
    if (!process_) {
        if (error) *error = "Attach to a game first.";
        return nullptr;
    }
    if (!mmod::mono::supported(mmod::ModuleMap(process_->modules()))) {
        if (error) *error = "This isn't a Unity game (Mono or IL2CPP).";
        return nullptr;
    }
    QString why;
    const auto client = MonoLink::instance().connect(*process_, &why);
    if (!client) {
        if (error) *error = why.toStdString();
        return nullptr;
    }
    return client.get();  // kept alive by MonoLink while connected
}

}  // namespace mmod::app

namespace mmod::app {

std::optional<std::string> LuaRuntime::decompile(mmod::Address address, std::string* error) {
    if (!process_) {
        if (error) *error = "Attach to a game first.";
        return std::nullopt;
    }
    const auto d = decompileInGame(*process_, modules_, address);
    if (!d.ok) {
        if (error) *error = d.error.toStdString();
        return std::nullopt;
    }
    return d.code.toStdString();
}

}  // namespace mmod::app

namespace mmod::app {

std::optional<std::string> LuaRuntime::csharpSource(const std::string& className, const std::string& method,
                                                    std::string* error) {
    auto* client = monoClient(error);
    if (!client) return std::nullopt;
    QString why;
    const auto code = csharpSourceInGame(*client, QString::fromStdString(className), QString::fromStdString(method), &why);
    if (!code) {
        if (error) *error = why.toStdString();
        return std::nullopt;
    }
    return code->toStdString();
}

std::optional<std::string> LuaRuntime::renameCSharp(const std::string& target, const std::string& name, std::string* error) {
    auto* client = monoClient(error);
    if (!client) return std::nullopt;
    QString why;
    const auto done = CSharpNames::instance().rename(*client, QString::fromStdString(target), QString::fromStdString(name), &why);
    if (!done) {
        if (error) *error = why.toStdString();
        return std::nullopt;
    }
    return done->toStdString();
}

}  // namespace mmod::app
