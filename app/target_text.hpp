#pragma once

#include <QString>

#include <optional>

#include <mmod/core/process.hpp>
#include <mmod/core/godot.hpp>
#include <mmod/core/unreal.hpp>

namespace mmod::app {

// Whether `text` is an Unreal path (player..., world..., object:N...).
bool isUnrealPathText(const QString& text);

// Where `text` points right now. Takes plain addresses (1F2A3B4C5D0, 0x...), Module.exe+offset,
// pointer chains ("Game.exe+10 -> 30 -> 8"), Unreal paths (player.PlayerInventory.CurrentHealth;
// an object path gives the object) and, in Unity games once connected, Mono paths
// (mono:Game.GameManager.instance.player.health) and methods (mono:Game.PlayerStats:TakeDamage). `reader` may be null for non-Unreal games.
std::optional<mmod::Address> resolveTargetText(const QString& text, const mmod::Process* process,
                                               const mmod::ModuleMap& modules, const mmod::unreal::Reader* reader,
                                               QString* error);

// The Godot reader for this game (made on first use and kept), or null and *error.
const mmod::godot::Reader* godotReader(const mmod::Process& process, QString* error = nullptr);

// "Module.exe+0x1A2B0" when inside a module, otherwise the absolute address.
QString addressWhere(mmod::Address address, const mmod::ModuleMap& modules);

}  // namespace mmod::app
