// The message for game code that doesn't belong to this FM4ever.exe: fm4_game.dll missing,
// a name the exe needs missing from it (the delay-load failure hook, before main()), or a
// gamecode.stamp that doesn't match (fm4_require_game_stamp, before any guest code runs).
#pragma once

namespace fm4::game_code_message {

// Why the game code was refused, for setup to act on (--game-code-for=<version>, plus --game-code-load).
enum class Reason {
  kStamp,  // gamecode.stamp doesn't match this version, the kit or the DLLs
  kLoad,   // fm4_game.dll or a name in it couldn't be had
};

// Tells the player the game code has to be made for this version and offers to start FM4ever-Setup.exe beside the
// exe with this version and the reason, then ends the process. A setup older than this game (one that knows nothing
// of these) isn't offered: the message says to unzip the download again (Windows: its version resource). Calls
// nothing but Win32 on Windows, so it works before main().
[[noreturn]] void ShowAndExit(Reason reason);
// The same for game code that wouldn't load: what the generated fm4_game_hooks.cpp calls when resolving the DLL's
// imports fails (scripts\build\hook_slots.py declares it itself).
[[noreturn]] void ShowAndExit();

}  // namespace fm4::game_code_message
