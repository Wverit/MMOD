#pragma once

#include <string>

// Calling an Unreal Engine function (a UFunction) through the engine's own UObject::ProcessEvent,
// on the game thread (main_thread), the way Blueprint script calls it. MMOD works out everything
// from outside first (which vtable slot ProcessEvent is, the function, its parameters' layout); this
// only makes the call. 64-bit games only.
//
//   ue call\t<slot>\t<object>\t<function>\t<parameter bytes, hex>[\t<extra>...]
//     slot: ProcessEvent's index in the object's vtable; object, function: hex addresses.
//     extra: "str:<offset hex>=<text>" puts an FString at that offset of the parameters (the text
//            stays in the helper's memory);
//            "assign:<address hex>=<offset hex>" afterwards stores the pointer the call left at
//            that offset of the parameters into <address>, but only if <address> still holds null
//            (both checked on the game thread, so nothing can happen in between).
//   -> "ok <parameter bytes after the call, hex>[ assigned|kept]" or "error <why>"
//
// If a call ever crashes inside the game, the crash is caught and no more calls are made in that
// game (the reply says so).
namespace unreal_call {

std::string answer(const std::string& request);

}  // namespace unreal_call
