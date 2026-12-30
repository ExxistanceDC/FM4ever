// Ultrawide (Hor+): the main 3D views get a wider aspect than the Xbox 360's 16:9.
//
// FM4's cameras keep a vertical FOV and take their aspect from the viewport (sub_822B5E08,
// width / height), and the projection and the culling frustum are both built from those two
// numbers. Scaling the aspect the per-view camera sync asks for
// (sub_822CA758) therefore widens the view and the culling at once. The guest keeps rendering its
// 1280x720 targets - the image is squeezed horizontally by k = target aspect / (16:9) - and the
// native renderer presents such frames stretched back by k.
//
// Narrower than 16:9 (16:10, 4:3) the view gets taller instead (Vert+): k < 1, the
// aspect is scaled by k as above and the vertical FOV the camera sync reads is widened to
// 2 atan(tan(fov / 2) / k), so the horizontal view stays 16:9's and the frame shows more above and
// below. The projection, the culling frustum and the renderer's camera state follow both values.
// The frame is shown k as wide (the presenter fits it to the taller screen); its 2D layer is drawn
// as at 16:9 (no vertical HUD map yet).
#pragma once

#include <cstdint>

namespace fm4::aspect {

// The widening factor for the main 3D views now: 1 = 16:9 (off), 1.344 for 3440x1440; below 1 a
// taller view (0.9 for 16:10, 0.75 for 4:3, the narrowest).
float Factor();
// True while the guest renders wide views: the widened camera was used within the last few
// frames (any thread).
bool WideViewsActive();
// GPU thread: the factor the frame it executes was rendered with (1 = 16:9), for its HUD and its
// presentation. Exact once the game's render thread and the GPU thread are paired up by their
// swaps; ask after the frame's camera was set up (from its first HUD draw on).
float FrameFactor();
// GPU thread: its swap (the end of the frame FrameFactor is about).
void OnGpuSwap();
// The game's render thread: the frame it builds now (its swaps so far), for marks per frame.
uint32_t RenderFrame();
// GPU thread: the render frame it executes now; false until the threads are paired up by their
// swaps.
bool GpuRenderFrame(uint32_t* frame);
// The game's render thread: its D3D swap (sub_8237F598, hooked in gpu\survey.cpp), before the
// frame goes to the GPU.
void OnRenderSwap();
// GPU thread: how much wider than 16:9 the frame's HUD may spread - the race HUD as fm4_hud_width
// says (a large value = the whole screen, its parts at the screen's edges), a menu 3D scene's 2D
// layer 1 (the centred 16:9 strip). Ask with FrameFactor.
float HudArea();
// GPU thread: whether the frame it executes has a menu's 3D scene, widened or not (not a race
// view). Ask with FrameFactor.
bool FrameIsMenuScene();
// GPU thread: the race world's mode (gpu\render_rate.h GameWorldMode; 0 = the pre-race scene, -1 =
// no world) as the game's render thread began the frame it executes - at most a frame from the game
// state the frame shows. Before the threads are paired up: the mode now. Ask before the frame's
// first draw (VIGNETTE OFF applies in the pre-race scene).
int32_t FrameWorldMode();
// GPU thread: the type of the camera of the race or replay in that frame (0 / 1 chase,
// 2 cockpit, ... 12-14 trackside), as the game last set up a view of it; -1 before the first.
int32_t FrameCamera();
// GPU thread: whether that menu scene is PAINT CAR's (its camera's 1280x719 viewport; the colour
// picker is laid out wide by the renderer). Ask with FrameFactor.
bool FrameIsPaintScene();
// The title screen's factor (it has no 3D scene): as wide as the menus' 3D
// scenes are (Factor() with fm4_aspect_menu_scenes, else 1). The renderer uses it only once the
// title's car panels have wide art.
float TitleFactor();
// GPU thread, at each swap: whether the frame's 2D layer brought a full-screen picture. While one
// was seen in the last 150 ms, menu scenes stay 16:9 on a wider screen (their art is not
// stretched); below 16:9 the renderer zooms the picture instead.
void OnMenuPicture(bool picture);
// How visible the sides of a wide frame are (outside its centred 16:9 part), 0-1: they fade to
// black while a loading screen is up and fade in when it is dismissed. In a taller frame the same
// goes for its rows above and below the centred 16:9 band.
float SideVisibility();
// Whether a loading screen is up (shown and not yet dismissed or handed over; photo mode, which counts as one for
// the sides, not included). Any thread.
bool LoadingScreenUp();
// GPU thread, at each swap: whether the frame was laid out as the race loading screen (the
// renderer's wide loading layout, which fills the sides itself until the screen's fade-out ends
// in black).
void OnLoadingLayout(bool layout);
// Game thread: the main loop's session has just been handed over (its loading screen starts to
// leave; game\loop_rate.cpp). The camera of a race or a replay widens here, behind the screen's
// fade-out, rather than when the screen is dismissed.
void OnSessionHandedOver();
// Game thread, the per-view camera sync (sub_822CA758, r3 = the view's record; hooked in
// game\photo_camera.cpp): as it starts, decides whether its view is made taller (below 16:9) -
// its FOV reads and its aspect calls then agree; returns the value to hand OnCameraSyncEnd as it
// ends.
float OnCameraSync(const uint8_t* base, uint32_t record);
void OnCameraSyncEnd(float previous);

}  // namespace fm4::aspect
