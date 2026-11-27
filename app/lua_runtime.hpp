#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>

#include <mmod/core/autoassembler.hpp>
#include <mmod/core/dissect.hpp>
#include <mmod/core/process.hpp>
#include <mmod/core/unreal.hpp>
#include <mmod/scripting/lua_engine.hpp>

#include "address_list.hpp"

class QTimer;

namespace mmod::app {
class GameClock;
}

namespace mmod::app {

// MMOD's Lua engine with the app around it: scripts see the address list, the Dissect tab's saved
// structs and every address text the window understands, and their timers and hotkeys run from
// a Qt timer. Shared by the Scripts tab and agents (run_lua), so both see the same scripts.
class LuaRuntime final : public QObject, public mmod::scripting::LuaHost {
    Q_OBJECT

public:
    explicit LuaRuntime(QObject* parent = nullptr);
    ~LuaRuntime() override;

    mmod::scripting::LuaEngine& engine() { return *engine_; }

    // The game (nullptr when detached). Changing it stops every script.
    void setTarget(mmod::Process* process, const mmod::ModuleMap& modules, std::shared_ptr<mmod::AutoAssembler> assembler);
    void setModules(const mmod::ModuleMap& modules);
    void setReader(std::shared_ptr<mmod::unreal::Reader> reader);
    void setAssembler(std::shared_ptr<mmod::AutoAssembler> assembler);
    void setAddressList(AddressListModel* model) { addressList_ = model; }
    void setGameClock(std::shared_ptr<GameClock> clock) { clock_ = std::move(clock); }
    void setStructLookup(std::function<std::optional<mmod::StructDef>(const QString&)> lookup) {
        structs_ = std::move(lookup);
    }

    mmod::scripting::LuaResult run(const QString& code, const QString& owner, bool console = false);
    void stop(const QString& owner);
    QString undo(const QString& owner);
    bool isRunning(const QString& owner) const;
    QStringList runningScripts() const;
    QStringList activeScripts() const;  // the ones with timers or hotkeys running

    // LuaHost
    void print(const std::string& owner, const std::string& text) override;
    std::optional<mmod::Address> resolve(const std::string& text, std::string* error) override;
    std::vector<mmod::scripting::LuaListEntry> addressList() override;
    bool addAddress(const std::string& target, const std::string& type, const std::string& description,
                    std::string* error) override;
    bool setAddressValue(int index, const std::string& value, std::string* error) override;
    bool setAddressFrozen(int index, bool frozen, std::string* error) override;
    std::optional<mmod::StructDef> structDef(const std::string& name) override;
    std::optional<double> clockSpeed() override;
    bool setClockSpeed(double speed, std::string* error) override;
    mmod::mono::Client* monoClient(std::string* error) override;
    std::optional<std::string> decompile(mmod::Address address, std::string* error) override;
    std::optional<std::string> csharpSource(const std::string& className, const std::string& method,
                                            std::string* error) override;
    std::optional<std::string> renameCSharp(const std::string& target, const std::string& name, std::string* error) override;

signals:
    void printed(const QString& owner, const QString& text);
    void stateChanged();  // a script started or stopped
    // A script ran successfully (not the console), from anywhere: the Scripts tab, an agent, the
    // assistant. The Scripts tab lists it, so it can always be stopped there.
    void scriptRan(const QString& owner, const QString& code);

private:
    void changed();  // after anything that may start or stop scripts

    std::unique_ptr<mmod::scripting::LuaEngine> engine_;
    QTimer* pump_ = nullptr;
    mmod::Process* process_ = nullptr;
    mmod::ModuleMap modules_;
    std::shared_ptr<mmod::unreal::Reader> reader_;
    std::shared_ptr<mmod::AutoAssembler> assembler_;
    QPointer<AddressListModel> addressList_;
    std::shared_ptr<GameClock> clock_;
    std::function<std::optional<mmod::StructDef>(const QString&)> structs_;
    std::vector<std::string> lastRunning_;
};

}  // namespace mmod::app
