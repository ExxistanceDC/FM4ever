// The end-user build's form of game\secure_stream_debug.cpp, which is the development build's only:
// the security-stream reader (sub_8296E070) keeps its hook, so both builds connect the same hook set
// to fm4_game.dll's slots (scripts\build\hook_slots.py), and the hook only calls through.
#include <rex/hook.h>

REX_EXTERN(__imp__sub_8296E070);

REX_HOOK_RAW(sub_8296E070) { __imp__sub_8296E070(ctx, base); }
