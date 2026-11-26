#include "game_clock.hpp"

#include <algorithm>

namespace mmod::app {

GameClock::GameClock(QObject* parent) : QObject(parent) {}

GameClock::~GameClock() {
    // The game may already be gone by now; just close the connection (the window lets go of the
    // game properly, through setProcess(nullptr), before it closes).
    helper_.reset();
}

QString GameClock::setProcess(mmod::Process* process) {
    if (process == process_) return {};
    const QString released = release();
    process_ = process;
    speed_ = 1.0;
    hooked_ = false;
    // Attached to a game that still has the helper from before: carry on with it.
    if (process_ && mmod::helper_loaded(*process_)) {
        std::string error;
        helper_ = mmod::HelperConnection::connect(process_->pid(), &error);
        if (helper_) {
            if (const auto status = helper_->clock_speed(&error)) {
                speed_ = status->speed;
                hooked_ = status->hooked;
            }
        }
    }
    emit speedChanged(speed_);
    return released;
}

bool GameClock::setSpeed(double speed, QString* error) {
    if (!process_) {
        if (error) *error = tr("Attach to a game first.");
        return false;
    }
    speed = std::clamp(speed, mmod::kMinClockSpeed, mmod::kMaxClockSpeed);
    if (!helper_) {
        if (speed == 1.0 && !hooked_) return true;  // nothing to do: the clocks are normal
        std::string problem;
        helper_ = mmod::HelperConnection::load(*process_, mmod::ModuleMap(process_->modules()), mmod::default_helper_path(),
                                               &problem);
        if (!helper_) {
            if (error) *error = QString::fromStdString(problem);
            return false;
        }
    }
    std::string problem;
    if (!helper_->set_clock_speed(speed, &problem)) {
        if (error) *error = QString::fromStdString(problem);
        return false;
    }
    speed_ = speed;
    hooked_ = true;
    emit speedChanged(speed_);
    return true;
}

QString GameClock::release() {
    if (!helper_ || !process_) {
        helper_.reset();
        return {};
    }
    if (!process_->is_running()) {  // the game closed: so did the helper
        helper_.reset();
        return {};
    }
    std::string error;
    helper_->set_clock_speed(1.0, &error);
    const auto status = helper_->clock_speed(&error);
    QString text;
    if (status && status->ahead_ms > 20.0) {
        text = tr("The game's clocks are back to normal speed. They're %1 s ahead of real time, so MMOD's helper stays "
                  "in the game until it closes (taking it out would turn the clocks back).")
                   .arg(status->ahead_ms / 1000.0, 0, 'f', 1);
    } else if (helper_->unload(*process_, &error)) {
        text = hooked_ ? tr("The game's clocks are back to normal and MMOD's helper has left the game.") : QString();
    } else {
        text = tr("MMOD's helper couldn't leave the game (%1); its clocks are at normal speed.")
                   .arg(QString::fromStdString(error));
    }
    helper_.reset();
    hooked_ = false;
    speed_ = 1.0;
    return text;
}

}  // namespace mmod::app
