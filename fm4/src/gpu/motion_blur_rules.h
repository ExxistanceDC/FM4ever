// PC GRAPHICS > MOTION BLUR's rules: what its four choices are called in the
// settings file, and in which scenes each keeps FM4's two motion blurs - the road's smear by the camera's speed, in races
// and replays, and the whole picture's, which only the replay, intro and menu cameras ask for. Plain data and checks, no
// SDK: gpu\shadow_capture.cpp asks per frame, app\user_settings.cpp builds the row, fm4_motion_blur_test checks both.
#pragma once

#include <cstdint>
#include <string_view>

namespace fm4::motion_blur {

// The row's choices, in its order.
enum class Choice : int { kOff, kRacesOnly, kReplaysOnly, kOn };
inline constexpr int kChoices = 4;

// fm4_motion_blur's values. ON and OFF are the words the setting had as a switch (until 0.7.9.1), so an older file reads
// as before, and an older FM4ever reads those two from a newer file.
constexpr std::string_view ValueOf(Choice choice) {
  switch (choice) {
    case Choice::kOff:
      return "false";
    case Choice::kRacesOnly:
      return "races";
    case Choice::kReplaysOnly:
      return "replays";
    default:
      return "true";
  }
}

// The choice a value means; anything unknown is ON, the Xbox 360's.
constexpr Choice ChoiceOf(std::string_view value) {
  if (value == "false" || value == "0" || value == "off") return Choice::kOff;
  if (value == "races") return Choice::kRacesOnly;
  if (value == "replays") return Choice::kReplaysOnly;
  return Choice::kOn;
}

// What a frame shows.
enum class Scene {
  kDriving,  // a race being driven, its rewind, and its end while a driving camera is still up
  kShown,    // a replay, the pre-race shots and the intro, the scenes after the finish, the menus
  kPhoto,    // photo mode, with its own shutter speed: outside the setting
};

// The camera manager's camera types: 0 / 1 chase, 2 cockpit, 3 hood, 4 bumper, 19 the
// look back; the others are the free, trackside, intro and photo cameras.
constexpr bool DrivingCamera(int32_t type) { return (type >= 0 && type <= 4) || type == 19; }

// `world_mode`: gpu\render_rate.h GameWorldMode (-1 the menus, 0 the pre-race scene, 1 the intro and countdown, 2 driving,
// 3 the race's end, 4 a replay, 5 photo mode). `camera`: the type of the frame's camera (-1 not known). `garage_photo`:
// the garage's photo mode is up (it has no world). The race's end keeps the driver's camera for a moment, then cuts to
// the scenes around the car: the choice changes at that cut, not in the middle of the shot.
constexpr Scene SceneOf(int32_t world_mode, int32_t camera, bool garage_photo) {
  if (world_mode == 5 || (world_mode < 0 && garage_photo)) return Scene::kPhoto;
  if (world_mode == 2) return Scene::kDriving;
  if (world_mode == 3) return DrivingCamera(camera) ? Scene::kDriving : Scene::kShown;
  return Scene::kShown;
}

// Whether FM4's motion blur is drawn: both kinds together, the road's and the picture's.
constexpr bool Drawn(Choice choice, Scene scene) {
  switch (scene) {
    case Scene::kPhoto:
      return true;
    case Scene::kDriving:
      return choice == Choice::kOn || choice == Choice::kRacesOnly;
    default:
      return choice == Choice::kOn || choice == Choice::kReplaysOnly;
  }
}

}  // namespace fm4::motion_blur
