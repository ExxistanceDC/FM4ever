// The custom-music player's side towards the game (the guide's side is app\custom_music.h): start-up,
// the settings, the audio frame it is mixed into, and what the game's hooks (game\custom_music_hooks.cpp) tell it
// and ask it. With CUSTOM MUSIC OFF (and no developer switch) Active() is false and every hook passes straight to
// the game's own code.
#pragma once

#include <cstdint>

namespace fm4::custom_music {

// The game's music context, as FM4's own music system picks it.
enum class Context : uint8_t { kNone, kMenus, kRaces };

// ReXApp::OnPostSetup: reads the settings and starts the player when CUSTOM MUSIC is on.
void Initialize();
// The settings changed (an ENHANCEMENTS row, the guide, or the config): applied at once. Any thread but the audio
// thread.
void SettingsChanged();

// Whether the player runs at all (CUSTOM MUSIC on, or the developer switch). Cheap; any thread.
bool Active();

// CUSTOM MUSIC on FM4's AUDIO page (game\audio_music_row.cpp): OFF / ON. On() is the setting now; PreviewOn applies a
// choice at once without saving it; SaveOn writes the setting as it is to fm4.user.toml. Not the audio thread.
bool On();
void PreviewOn(bool on);
void SaveOn();

// The audio thread, once per mixed frame, after the de-click: the music added into front left / right
// (`frame` = 6 channels x 256 samples, FL FR C LFE SL SR). True when the frame changed.
bool MixFrame(float (*frame)[256]);

// From the hooks (any thread).
void SetContext(Context context);
// FM4's own level for the context's music (MENU MUSIC / IN RACE MUSIC: 0 OFF, else its LOW / HIGH level), as its
// AUDIO options set it on its audio engine: put back where the player's music no longer owns the context. It gates
// nothing.
void NoteGameMusicLevel(Context context, float level);
// That level as last noted, -1 before the game set it.
float GameMusicLevel(Context context);
// FM4 called XMPOverrideBackgroundMusic last (true) or XMPRestoreBackgroundMusic (false): logged by the probe only,
// it gates nothing (custom_music.cpp Owns).
void SetHeld(bool held);
bool Held();
// A movie plays (the title's attract movie, the opening logos, the welcome video): the player's music pauses under
// it, keeping its place, and FM4's own music stays stepped aside. Any thread.
void SetMoviePlaying(bool playing);

// The player's music owns this context now: FM4's own music there is stepped aside. Any thread.
bool Owns(Context context);
// The same for the context the game is in now.
bool OwnsNow();
Context CurrentContext();

// Which of the two ways FM4's music is stepped aside (the developer switch can pick one to compare; both normally).
bool StepAsideByXmp();
bool StepAsideByLevel();

}  // namespace fm4::custom_music
