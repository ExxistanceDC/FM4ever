// Screenshots: the bind_screenshot key (F12 by default) saves the frame on screen as a PNG in
// fm4_screenshot_dir - at the resolution it is rendered, as wide as it is shown, without the
// performance overlay.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string_view>
#include <vector>

namespace rex::system {
class IGraphicsSystem;
}
namespace renderer::live {
class ShadowRenderer;
}

namespace fm4::gpu {

// Reads the presenter's current image as 8-bit R, G, B rows.
using CapturePresented =
    std::function<bool(uint32_t* width, uint32_t* height, std::vector<uint8_t>* rgb)>;

// Registers the key and the GPU observer that answers it. While `shadow` presents, it hands over
// its next frame without the overlay (its Options::screenshot must be SaveScreenshot); otherwise
// (Xenos presents) `capture` reads the presenter's image at the next swap.
void InstallScreenshots(rex::system::IGraphicsSystem* graphics,
                        renderer::live::ShadowRenderer* shadow, CapturePresented capture);

// A screenshot of the next frame, as the key takes one (any thread; e.g. a panorama scout's views).
void RequestScreenshot();

// Writes 8-bit R, G, B rows as "<fm4_screenshot_dir>\FM4 <date> <time>.png" on a worker thread:
// the caller (the GPU thread) never waits for the encoder or the disk.
void SaveScreenshot(uint32_t width, uint32_t height, std::vector<uint8_t> rgb);

// Writes 8-bit B, G, R rows as a new "<fm4_screenshot_dir>\<prefix> <date> <time>.png" (written
// under another name and renamed, so a PNG of that name is always whole), on the calling thread
// (not the GPU thread: it waits for the encoder and the disk). Returns the PNG's path, or an empty
// path when it could not be written. For the BigShot (game\bigshot.cpp).
// `progress`, when given, is told the share of the rows encoded so far (0..1, on the calling
// thread) where the encoder allows it: WIC's on Windows; never on Linux (SDL3's encodes the whole
// picture in one call). The PNG is the same either way.
using PictureProgress = std::function<void(double done)>;
std::filesystem::path WritePicture(std::string_view prefix, uint32_t width, uint32_t height,
                                   const std::vector<uint8_t>& bgr,
                                   const PictureProgress& progress = {});

// A page of the port's own drawn over the game (My Profile's ACHIEVEMENTS; the pop-ups
// of app\popup_look.h: RACE OPTIONS, the paint room's ROOM list, QUIT GAME?) that screenshots show
// as on screen: `requested` is told of each screenshot asked for (any thread); `composite` draws
// the page into the screenshot's image (8-bit R, G, B rows, the presented frame as shown) on the
// encoder's worker thread, before it is written - the pages in the order they were added, so one
// added later is drawn over one added earlier. The port's other overlays (the performance overlay,
// the achievement pop-up, the text entry) stay out of screenshots, as before.
// `swapped` is told of each of the game's frames (its swap, on the GPU thread), for the page to
// follow the game's frames (the first page added with one only).
struct ScreenshotOverlay {
  std::function<void()> requested;
  std::function<void(uint32_t width, uint32_t height, std::vector<uint8_t>* rgb)> composite;
  std::function<void()> swapped;
};
void AddScreenshotOverlay(ScreenshotOverlay overlay);

}  // namespace fm4::gpu
