// A frame sequence: consecutive frames
// recorded from the running game (fm4_record_sequence) for the offline benchmark (fpk bench), which
// replays them through the renderer without the game. A sequence is a folder:
//
//   sequence.txt    key=value lines: how the recording was made (the renderer's settings, the HUD
//                   shader table, the frames) and, once it ends, what it holds
//   frames.tsv      a header and one line per frame: what the live renderer asked the game at the
//                   frame's swap (SequenceFrame), which a packet does not hold
//   frame-<N>.fpk   each frame's FramePacket (frame_packet.h). Its memory_snapshots hold only the
//                   memory versions no earlier frame of the sequence holds, and none an earlier
//                   resolve of the sequence wrote (a chained executor makes those itself): the
//                   sequence is whole only when read from its first frame.
//   live-<N>-<k>.bmp  (optional) the images the live renderer presented for frame N, in the order
//                   shown, before the presenter's gamma ramp: the frame's own (k = 1); a sequence
//                   recorded with motion interpolation (removed) has its in-between
//                   images first and the frame's last
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace renderer::ir {

struct SequenceFrame {
  uint64_t frame = 0;  // the renderer's swap count (= FramePacket::frame)
  // The frame's width over 16:9 the executor drew its HUD for (Executor::HudSqueezeOfFrame; 1 =
  // 16:9), the HUD area asked with it, whether it was a menu's 3D scene, and how visible the sides
  // of a wide frame were (the side fade).
  float aspect = 1.0f;
  float hud_area = 1.0f;
  bool menu_scene = false;
  float side_visibility = 1.0f;
  // The game's camera cut to this frame (game\camera_cuts.h).
  bool cut = false;
  // The game's present interval in vblanks (2: a game at 30), and the game steps the frame
  // advanced (0 unknown). (frames.tsv's "interpolation" column, whether motion interpolation ran
  // for the frame, is written 0 and not read.)
  uint32_t present_interval = 1;
  uint32_t frame_steps = 0;
  // The game's frame time the upscaler was given at this swap (ms, smoothed).
  double swap_interval_ms = 1000.0 / 60.0;
  // The frontbuffer the frame presented: guest range and its memory version (the recorder's).
  uint32_t frontbuffer_address = 0, frontbuffer_length = 0;
  uint64_t frontbuffer_version = 0;
  // The performance overlay's lines over the presented image (empty: none).
  std::vector<std::string> overlay;
  // The game's occlusion queries (PM4_EVENT_WRITE_ZPD) in the frame: before which draw, and the
  // sample counters' address (ShadowRenderer::OnOcclusionQuery).
  std::vector<std::pair<uint32_t, uint32_t>> occlusion;
};

// frames.tsv: the header line, and a frame as one line (no newline); Parse reads either back.
std::string SequenceFramesHeader();
std::string FormatSequenceFrame(const SequenceFrame& frame);
bool ParseSequenceFrame(std::string_view line, SequenceFrame* frame);

// sequence.txt: key=value lines ('#' comments); later keys replace earlier ones.
std::map<std::string, std::string> ParseSequenceInfo(std::string_view text);

}  // namespace renderer::ir
