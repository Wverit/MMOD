#pragma once

// The trainer's in-game menu: what it shows and which cheat is picked. The window itself (a
// see-through window of the trainer's own over the game; nothing is drawn inside the game) is in
// main.cpp; this part has no windows, so the tests use it directly.

#include <cstddef>
#include <string>
#include <vector>

#include "runtime.hpp"

namespace mmod::trainer {

struct MenuLine {
    std::string name;    // the cheat's name
    std::string state;   // "ON", "off", or "run" for a cheat that runs once (a game function)
    std::string value;   // what it keeps ("100", "99, 0, 0"); "" when there's nothing to show
    std::string hotkey;  // "" for none
    bool on = false;
    bool picked = false;
};

class Menu {
public:
    // The menu's key; while the menu is open the arrows pick, Enter switches and Esc closes.
    static constexpr const char* kKey = "Insert";

    void up(std::size_t count) {
        if (count) picked_ = (clamp(count) + count - 1) % count;
    }
    void down(std::size_t count) {
        if (count) picked_ = (clamp(count) + 1) % count;
    }
    std::size_t picked(std::size_t count) const { return clamp(count); }

    std::vector<MenuLine> lines(const Runtime& runtime) const {
        const auto& cheats = runtime.spec().cheats;
        std::vector<MenuLine> out;
        out.reserve(cheats.size());
        for (std::size_t i = 0; i < cheats.size(); ++i) {
            const Cheat& c = cheats[i];
            MenuLine line;
            line.name = c.name;
            line.on = runtime.isOn(i);
            line.state = c.kind == Cheat::Kind::Call ? "run" : line.on ? "ON" : "off";
            if (c.kind == Cheat::Kind::Value) line.value = runtime.valueText(i);
            line.hotkey = c.hotkey;
            line.picked = i == clamp(cheats.size());
            out.push_back(std::move(line));
        }
        return out;
    }

    // Enter: switches the picked cheat (runs it, for a game function). False with *error if it
    // couldn't be (as the trainer's own list says).
    bool use(Runtime& runtime, std::string* error) const {
        const std::size_t count = runtime.spec().cheats.size();
        if (count == 0) return false;
        const std::size_t i = clamp(count);
        return runtime.set(i, runtime.spec().cheats[i].kind == Cheat::Kind::Call || !runtime.isOn(i), error);
    }

private:
    std::size_t clamp(std::size_t count) const { return count == 0 ? 0 : (picked_ < count ? picked_ : count - 1); }
    std::size_t picked_ = 0;
};

}  // namespace mmod::trainer
