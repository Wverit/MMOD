#pragma once

#include <QObject>
#include <QString>

#include <memory>

#include <mmod/core/helper.hpp>
#include <mmod/core/process.hpp>

namespace mmod::app {

// The speedhack for the attached game: its clocks (QueryPerformanceCounter, GetTickCount,
// timeGetTime) run faster or slower, through MMOD's in-game helper. Works in any game without
// anti-cheat (Unreal games also have their own world time dilation, see unreal_path.hpp).
// Shared by the toolbar, agents (set_game_speed method=clock) and Lua (setSpeed).
class GameClock final : public QObject {
    Q_OBJECT

public:
    explicit GameClock(QObject* parent = nullptr);
    ~GameClock() override;

    // The game (nullptr when detached). Letting go of a game puts its clocks back to normal speed
    // and removes the helper, unless the clocks are ahead of real time (after running fast):
    // removing it then would turn them back, which games handle badly, so the helper stays in
    // the game at normal speed until it closes. Returns what happened, for the log ("" if nothing).
    QString setProcess(mmod::Process* process);

    // Loads the helper the first time (refused when anti-cheat is running in the game).
    bool setSpeed(double speed, QString* error);
    double speed() const { return speed_; }
    // The game's clocks are hooked (the helper is in the game).
    bool active() const { return helper_ != nullptr && hooked_; }

signals:
    void speedChanged(double speed);

private:
    QString release();

    mmod::Process* process_ = nullptr;
    std::unique_ptr<mmod::HelperConnection> helper_;
    double speed_ = 1.0;
    bool hooked_ = false;
};

}  // namespace mmod::app
