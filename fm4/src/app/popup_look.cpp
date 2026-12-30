// FM4's pop-up look for FM4ever's own dialogs; see popup_look.h.
#include "app/popup_look.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iterator>
#include <mutex>
#include <string>
#include <vector>

#include <rex/logging.h>
#include <rex/string.h>
#include <rex/ui/imgui_drawer.h>

#include "app/game_font.h"
#include "app/pad_style.h"
#include "app/quit_dialog.h"
#include "app/shot_raster.h"
#include "gpu/screenshot.h"

namespace fm4::popup_look {
namespace {

// ---- Screenshots (F12): the dialog drawn into the picture on the CPU, as on screen ---------------
// A screenshot asked for while a dialog shows waits (on its encoder's worker thread) for the dialog's next drawing,
// which keeps what it drew (Art::Capture); the picture gets it drawn in (shot_raster). Several can show at once (the
// mode select's OPTIONS prompt and the new version's notice): all of one ImGui frame are kept, in the order drawn, and
// the next frame's first drawing says that frame was whole.

using Clock = std::chrono::steady_clock;
int64_t Ticks() { return Clock::now().time_since_epoch().count(); }

std::atomic<int> g_arts{0};  // the dialogs' Arts alive (a dialog is up)
std::mutex g_shot_mutex;
std::condition_variable g_shot_cv;
int64_t g_shot_wanted = 0;                             // under g_shot_mutex: a screenshot asked for at (ticks; 0 none)
std::vector<std::shared_ptr<const shot_raster::Capture>> g_shots;  // under g_shot_mutex: the dialogs drawn after it
int g_shots_frame = 0;                                 // under g_shot_mutex: the ImGui frame they were drawn in
bool g_shots_whole = false;                            // under g_shot_mutex: that frame has ended

void OnScreenshotRequested() {
  if (g_arts.load() <= 0) return;
  std::lock_guard lock(g_shot_mutex);
  g_shot_wanted = Ticks();
  g_shots.clear();
  g_shots_whole = false;
}

void CompositeScreenshot(uint32_t width, uint32_t height, std::vector<uint8_t>* rgb) {
  std::vector<std::shared_ptr<const shot_raster::Capture>> captures;
  {
    std::unique_lock lock(g_shot_mutex);
    if (!g_shot_wanted) return;
    // The dialog draws itself at the window's next refresh after the request.
    g_shot_cv.wait_for(lock, std::chrono::milliseconds(300), [] { return g_shots_whole; });
    captures = std::move(g_shots);
    g_shots.clear();
    g_shots_whole = false;
    g_shot_wanted = 0;
  }
  if (captures.empty()) {
    REXLOG_WARN("[pop-up] screenshot: the dialog was not drawn in time (closed?); the game's frame alone");
    return;
  }
  const auto start = Clock::now();
  size_t triangles = 0, texts = 0;
  for (const auto& capture : captures) {
    shot_raster::Rasterize(*capture, width, height, rgb);
    triangles += capture->triangles.size();
    texts += capture->texts.size();
  }
  REXLOG_INFO("[pop-up] screenshot: {} drawn in ({} triangles, {} texts, {:.0f} ms)",
              captures.size() == 1 ? std::string("the dialog") : std::to_string(captures.size()) + " overlays",
              triangles, texts, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
}

std::shared_ptr<const game_ui_art::Image> CopyOf(const pad_glyphs::Picture& picture) {
  if (!picture.rgba || !picture.width || !picture.height) return nullptr;
  auto image = std::make_shared<game_ui_art::Image>();
  image->width = picture.width;
  image->height = picture.height;
  image->rgba.assign(picture.rgba, picture.rgba + size_t(picture.width) * picture.height * 4);
  return image;
}

// ImGui's own texture (its font atlas, for a shape drawn with ImGui's letters) as 8-bit R, G, B, A; null without
// its pixels.
std::shared_ptr<const game_ui_art::Image> CopyOf(const ImTextureData& data) {
  if (!data.Pixels || data.Width <= 0 || data.Height <= 0) return nullptr;
  auto image = std::make_shared<game_ui_art::Image>();
  image->width = uint32_t(data.Width);
  image->height = uint32_t(data.Height);
  const size_t count = size_t(data.Width) * size_t(data.Height);
  if (data.Format == ImTextureFormat_RGBA32) {
    image->rgba.assign(data.Pixels, data.Pixels + count * 4);
  } else {
    image->rgba.assign(count * 4, 255);  // Alpha8: white, its coverage the alpha
    for (size_t i = 0; i < count; ++i) image->rgba[i * 4 + 3] = data.Pixels[i];
  }
  return image;
}

constexpr ImU32 kTan = IM_COL32(137, 130, 118, 255), kTanDark = IM_COL32(72, 69, 63, 255);
constexpr ImU32 kRed = IM_COL32(212, 44, 17, 255);
constexpr ImU32 kArrowBox = IM_COL32(22, 22, 22, 255);

ImTextureRef Ref(const std::unique_ptr<rex::ui::ImmediateTexture>& texture) {
  return ImTextureRef(reinterpret_cast<ImTextureID>(texture.get()));
}

const game_font::Font* FontOf(Face face) {
  switch (face) {
    case Face::kTitle: return game_font::Get(game_font::Face::kD);
    case Face::kRow: return game_font::Get(game_font::Face::kA);
    default: return game_font::Get(game_font::Face::kB);
  }
}

ImU32 Grey(int g) { return IM_COL32(g, g, g, 255); }

}  // namespace

float CapOf(Face face) {
  switch (face) {
    case Face::kTitle: return 26.73f;
    case Face::kRow: return 10.65f;
    case Face::kNote: return 7.6f;
    case Face::kMessage: return 11.55f;
    case Face::kLabel: return 8.91f;
  }
  return 10.0f;
}

Frame Frame::Of(const ImVec2& display) {
  Frame f;
  f.s = std::min(display.y / 720.0f, display.x / 1280.0f);
  f.origin = ImVec2(display.x * 0.5f - 640.0f * f.s, display.y * 0.5f - 360.0f * f.s);
  return f;
}

Art::Art(rex::ui::ImGuiDrawer* drawer) : drawer_(drawer) {
  // Screenshots show the dialogs: added once, at the first dialog (after ACHIEVEMENTS' page, which they are drawn
  // over).
  static std::once_flag once;
  std::call_once(once, [] { gpu::AddScreenshotOverlay({OnScreenshotRequested, CompositeScreenshot, nullptr}); });
  g_arts.fetch_add(1);
}

Art::~Art() { g_arts.fetch_sub(1); }

void Art::Release() {
  frame_texts_.clear();
  pieces_.clear();
  buttons_.clear();
  kept_.clear();
  first_ = true;
}

void Art::Keep(const rex::ui::ImmediateTexture* texture, std::shared_ptr<const game_ui_art::Image> image) {
  if (texture) kept_[texture] = std::move(image);
}

void Art::Forget(const rex::ui::ImmediateTexture* texture) { kept_.erase(texture); }

const Art::ButtonArt& Art::ButtonOf(pad_glyphs::Button button) {
  auto [it, fresh] = buttons_.try_emplace(int(button));
  if (fresh) {
    if (const pad_glyphs::Picture* p = pad_glyphs::PictureOf(button)) {
      it->second.texture = drawer_->CreateTexture(p->width, p->height, p->rgba);
      it->second.picture = *p;
      it->second.image = CopyOf(*p);
    }
  }
  return it->second;
}

void Art::BeginFrame(float s) {
  frame_texts_.clear();
  ++frame_;
  if (std::abs(s - s_) > s_ * 0.01f) {
    pieces_.clear();
    s_ = s;
  }
  // A full cache lets go of the texts the last frame did not draw - here, before this frame draws anything: a
  // texture freed after a draw of this frame was recorded would be read freed when the frame is presented (the
  // in-game guide's achievements list, scrolled, crashed so in D3D12 while the cache was emptied mid-frame).
  if (pieces_.size() > kPieceCache) {
    for (auto it = pieces_.begin(); it != pieces_.end();) {
      it = it->second.used + 1 < frame_ ? pieces_.erase(it) : std::next(it);
    }
  }
  const uint32_t generation = pad_style::Generation();
  if (first_ || generation != generation_) {
    // The buttons' pictures in the controller style in use (pad_glyphs), again when it changes.
    first_ = false;
    generation_ = generation;
    buttons_.clear();
    ButtonOf(pad_glyphs::Button::kA);
    ButtonOf(pad_glyphs::Button::kB);
  }
}

const Art::Piece* Art::Get(Face face, std::string_view text) {
  return Get(int(face), FontOf(face), CapOf(face) * s_, text, false);
}

const Art::Piece* Art::Get(int face_key, const game_font::Font* font, float cap, std::string_view text, bool utf8) {
  if (text.empty() || s_ <= 0.0f || cap <= 0.0f) return nullptr;
  const auto key = std::make_tuple(face_key, int(std::lround(cap * 64.0f)), std::string(text));
  if (const auto it = pieces_.find(key); it != pieces_.end()) {
    it->second.used = frame_;
    return it->second.texture ? &it->second : nullptr;
  }
  // (Never emptied here: a texture this frame has drawn must live until it is presented; BeginFrame trims.)
  Piece& piece = pieces_[key];
  piece.used = frame_;
  // The characters: Latin-1 (ASCII, and the middle dot) or UTF-8.
  std::u16string chars;
  if (utf8) {
    chars = rex::string::to_utf16(text);
  } else {
    for (const char c : text) chars.push_back(char16_t(uint8_t(c)));
  }
  game_ui_art::Image image;
  float cap_top = 0.0f;
  if (font) {
    // FM4's own face, drawn as the game draws it.
    const float em = cap / game_font::CapHeight(font);
    constexpr int kPad = 4;
    const float ascent = game_font::Ascent(font) * em, descent = game_font::Descent(font) * em;
    const int baseline = kPad + int(std::ceil(ascent)) + 1;
    image.width = uint32_t(std::ceil(game_font::Advance(font, chars) * em)) + kPad * 2 + 2;
    image.height = uint32_t(baseline + int(std::ceil(descent)) + 1 + kPad);
    image.rgba.assign(size_t(image.width) * image.height * 4, 255);
    for (size_t i = 0; i < size_t(image.width) * image.height; ++i) image.rgba[i * 4 + 3] = 0;
    game_font::Draw(font, chars, em, float(kPad), float(baseline), &image);
    cap_top = float(baseline) - game_font::CapHeight(font) * em;
    piece.font = font;
    piece.chars = std::move(chars);
    piece.origin_x = float(kPad);
    piece.baseline = float(baseline);
    piece.cap = cap;
  } else {
    // Without the player's fonts: the title's own face (Bahnschrift Bold Condensed on Windows).
    std::wstring wide;
    for (const char16_t c : chars) wide.push_back(wchar_t(c));
    quit_dialog::TitleArt art;
    if (!quit_dialog::RenderTitle(wide.c_str(), cap, &art)) return nullptr;
    image = std::move(art.image);
    cap_top = float(art.baseline - art.cap);
  }
  int left = int(image.width), right = -1;
  for (uint32_t y = 0; y < image.height; ++y) {
    for (uint32_t x = 0; x < image.width; ++x) {
      if (image.rgba[(size_t(y) * image.width + x) * 4 + 3] > 24) {
        left = std::min(left, int(x));
        right = std::max(right, int(x));
      }
    }
  }
  if (right < left) left = right = 0;
  piece.texture = drawer_->CreateTexture(image.width, image.height, image.rgba.data());
  piece.width = int(image.width);
  piece.height = int(image.height);
  piece.ink_left = left;
  piece.ink_right = right + 1;
  piece.cap_top = int(std::lround(cap_top));
  if (piece.texture) piece.image = std::make_shared<const game_ui_art::Image>(std::move(image));
  return piece.texture ? &piece : nullptr;
}

float Art::Width(Face face, std::string_view text) {
  const Piece* p = Get(face, text);
  return p ? float(p->ink_right - p->ink_left) : 0.0f;
}

float Art::WidthAt(game_font::Face font, float cap, std::string_view text) {
  const Piece* p = Get(100 + int(font), game_font::Get(font), cap * s_, text, true);
  return p ? float(p->ink_right - p->ink_left) : 0.0f;
}

float Art::TextAt(ImDrawList* draw, game_font::Face font, float cap, std::string_view text, float x, float cap_top,
                  ImU32 colour, float align) {
  const Piece* p = Get(100 + int(font), game_font::Get(font), cap * s_, text, true);
  if (!p) return 0.0f;
  const float ink = float(p->ink_right - p->ink_left);
  const ImVec2 a(std::round(x - ink * align) - float(p->ink_left), std::round(cap_top) - float(p->cap_top));
  const ImVec2 b(a.x + float(p->width), a.y + float(p->height));
  const uint32_t order = uint32_t(draw->IdxBuffer.Size);
  if (clip_) {
    draw->PushClipRect(ImVec2(clip_x0_, a.y), ImVec2(clip_x1_, b.y), true);
    draw->AddImage(Ref(p->texture), a, b, ImVec2(0, 0), ImVec2(1, 1), colour);
    draw->PopClipRect();
    frame_texts_.push_back({p, a.x + p->origin_x, a.y + p->baseline, colour, clip_x0_, clip_x1_, order});
  } else {
    draw->AddImage(Ref(p->texture), a, b, ImVec2(0, 0), ImVec2(1, 1), colour);
    frame_texts_.push_back({p, a.x + p->origin_x, a.y + p->baseline, colour, -1.0e9f, 1.0e9f, order});
  }
  return ink;
}

void Art::ClipX(float x0, float x1) {
  clip_ = true;
  clip_x0_ = x0;
  clip_x1_ = x1;
}

void Art::NoClipX() { clip_ = false; }

float Art::BallWidth(pad_glyphs::Button button, float ball) {
  const ButtonArt& art = ButtonOf(button);
  const pad_glyphs::Picture& picture = art.picture;
  if (!art.texture || !picture.height) return pad_glyphs::Width(button, ball);
  const float aspect = float(picture.width) / float(picture.height);
  return (aspect - 2.0f * picture.ball_from) * (ball / picture.ball_size);
}

float Art::Ball(ImDrawList* draw, pad_glyphs::Button button, float left, float ball_top, float ball) {
  const ButtonArt& art = ButtonOf(button);
  const pad_glyphs::Picture& picture = art.picture;
  if (!art.texture || !picture.height) {
    pad_glyphs::Draw(draw, ImGui::GetFont(), ImVec2(left, ball_top + ball * 0.5f), ball, button);
    return pad_glyphs::Width(button, ball);
  }
  // As Prompts: the picture sized so its button is `ball` tall, in its own shape.
  const float size = ball / picture.ball_size;
  const float aspect = float(picture.width) / float(picture.height);
  const float key = (aspect - 2.0f * picture.ball_from) * size;
  const ImVec2 at(std::round(left - picture.ball_from * size), std::round(ball_top - picture.ball_from * size));
  draw->AddImage(Ref(art.texture), at, ImVec2(at.x + size * aspect, at.y + size));
  return key;
}

float Art::Text(ImDrawList* draw, Face face, std::string_view text, float x, float cap_top, ImU32 colour,
                float align) {
  const Piece* p = Get(face, text);
  if (!p) return 0.0f;
  const float ink = float(p->ink_right - p->ink_left);
  const ImVec2 a(std::round(x - ink * align) - float(p->ink_left), std::round(cap_top) - float(p->cap_top));
  const uint32_t order = uint32_t(draw->IdxBuffer.Size);
  draw->AddImage(Ref(p->texture), a, ImVec2(a.x + float(p->width), a.y + float(p->height)), ImVec2(0, 0),
                 ImVec2(1, 1), colour);
  frame_texts_.push_back({p, a.x + p->origin_x, a.y + p->baseline, colour, -1.0e9f, 1.0e9f, order});
  return ink;
}

void Art::Prompts(ImDrawList* draw, const Prompt* prompts, int count, float right, float ball_top,
                  float label_top) {
  const float ball = kBall * s_;
  for (int i = count - 1; i >= 0; --i) {
    const float width = Width(Face::kLabel, prompts[i].label);
    Text(draw, Face::kLabel, prompts[i].label, right, label_top, kLabelGrey, 1.0f);
    const ButtonArt& art = ButtonOf(prompts[i].button);
    const auto& texture = art.texture;
    const pad_glyphs::Picture& picture = art.picture;
    float ball_x;
    if (texture) {
      // The picture sized so its button is the game's ball tall, in its own shape: a wide key (the keyboard's
      // Enter, twice as wide as tall) is as tall as a round button, on the same line, and takes its width in the
      // bar - its margins in the picture as a round button's (ball_from of the height on every side).
      const float size = ball / picture.ball_size;  // the picture's height
      const float aspect = float(picture.width) / float(picture.height);
      const float key = (aspect - 2.0f * picture.ball_from) * size;  // the button's width (a round one: the ball)
      ball_x = right - width - kBallToLabel * s_ - key;
      const ImVec2 at(std::round(ball_x - picture.ball_from * size), std::round(ball_top - picture.ball_from * size));
      draw->AddImage(Ref(texture), at, ImVec2(at.x + size * aspect, at.y + size));
    } else {
      ball_x = right - width - kBallToLabel * s_ - ball;
      pad_glyphs::Draw(draw, ImGui::GetFont(), ImVec2(ball_x, ball_top + ball * 0.5f), ball, prompts[i].button);
    }
    right = ball_x - kLabelToBall * s_;
  }
}

float Art::Picture(ImDrawList* draw, pad_glyphs::Button button, float left, float top, float height) {
  const ButtonArt& art = ButtonOf(button);
  if (!art.texture || !art.picture.height) {
    pad_glyphs::Draw(draw, ImGui::GetFont(), ImVec2(left, top + height * 0.5f), height * kBall / 32.0f, button);
    return pad_glyphs::Width(button, height * kBall / 32.0f);
  }
  const float width = height * float(art.picture.width) / float(art.picture.height);
  const ImVec2 at(std::round(left), std::round(top));
  draw->AddImage(Ref(art.texture), at, ImVec2(at.x + std::round(width), at.y + std::round(height)));
  return width;
}

void Art::Capture(ImDrawList* draw, const ImVec2& display) {
  {
    std::lock_guard lock(g_shot_mutex);
    if (!g_shot_wanted || g_shots_whole) return;
    if (!g_shots.empty() && ImGui::GetFrameCount() != g_shots_frame) {
      g_shots_whole = true;
      g_shot_cv.notify_all();
      return;
    }
  }
  auto capture = std::make_shared<shot_raster::Capture>();
  capture->display_w = display.x;
  capture->display_h = display.y;
  capture->vertices.assign(draw->VtxBuffer.Data, draw->VtxBuffer.Data + draw->VtxBuffer.Size);
  // The dialog's pictures by texture; a text in FM4's font is drawn again from the font (its picture's triangles
  // left out).
  constexpr int kLeftOut = -2;
  std::map<ImTextureID, int> picture_of;
  auto add = [&](const rex::ui::ImmediateTexture* texture, std::shared_ptr<const game_ui_art::Image> image) {
    if (!texture) return;
    int index = kLeftOut;
    if (image) {
      index = int(capture->pictures.size());
      capture->pictures.push_back(std::move(image));
    }
    picture_of[reinterpret_cast<ImTextureID>(texture)] = index;
  };
  for (const auto& [key, piece] : pieces_) {
    if (!piece.texture) continue;
    if (piece.font) {
      picture_of[reinterpret_cast<ImTextureID>(piece.texture.get())] = kLeftOut;
    } else {
      add(piece.texture.get(), piece.image);
    }
  }
  for (const auto& [button, art] : buttons_) add(art.texture.get(), art.image);
  for (const auto& [texture, image] : kept_) add(texture, image);
  for (const TextCall& call : frame_texts_) {
    if (call.piece->font) {
      capture->texts.push_back({call.piece->font, call.piece->chars, call.piece->cap, 0.0f, 0.0f, call.x,
                                call.baseline, call.colour, call.clip_x0, call.clip_x1, call.order});
    }
  }
  // A triangle not on the dialog's pictures: a shape in plain colours (on ImGui's white texel), ImGui's letters (its
  // font atlas, named by its ImTextureData or by its id alone: its pixels), or else left out.
  const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
  ImTextureData* fonts = ImGui::GetIO().Fonts ? ImGui::GetIO().Fonts->TexData : nullptr;
  std::map<const ImTextureData*, int> atlas_of;
  for (int c = 0; c < draw->CmdBuffer.Size; ++c) {
    const ImDrawCmd& cmd = draw->CmdBuffer[c];
    if (cmd.UserCallback || !cmd.ElemCount) continue;
    ImTextureData* atlas = cmd.TexRef._TexData;
    int picture = kLeftOut;
    bool dialogs = false;
    if (!atlas) {
      const auto it = picture_of.find(cmd.TexRef._TexID);
      if (it != picture_of.end()) {
        picture = it->second;
        dialogs = true;
      } else if (fonts && cmd.TexRef._TexID == fonts->TexID) {
        atlas = fonts;
      }
    }
    for (unsigned int e = 0; e + 2 < cmd.ElemCount; e += 3) {
      const uint32_t i0 = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e)];
      const uint32_t i1 = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e + 1)];
      const uint32_t i2 = cmd.VtxOffset + draw->IdxBuffer[int(cmd.IdxOffset + e + 2)];
      if (i0 >= capture->vertices.size() || i1 >= capture->vertices.size() || i2 >= capture->vertices.size()) continue;
      int p = picture;
      if (!dialogs) {
        auto plain = [&](uint32_t i) {
          const ImVec2 uv = capture->vertices[i].uv;
          return uv.x == white.x && uv.y == white.y;
        };
        if (plain(i0) && plain(i1) && plain(i2)) {
          p = -1;
        } else if (atlas) {
          auto [it, fresh] = atlas_of.try_emplace(atlas, kLeftOut);
          if (fresh) {
            if (auto image = CopyOf(*atlas)) {
              it->second = int(capture->pictures.size());
              capture->pictures.push_back(std::move(image));
            }
          }
          p = it->second;
        }
      }
      if (p == kLeftOut) continue;
      capture->triangles.push_back({i0, i1, i2, p, cmd.IdxOffset + e});
    }
  }
  capture->taken = Ticks();
  {
    std::lock_guard lock(g_shot_mutex);
    if (!g_shot_wanted) return;
    g_shots.push_back(std::move(capture));
    g_shots_frame = ImGui::GetFrameCount();
  }
}

void Dim(ImDrawList* draw, const ImVec2& display) { draw->AddRectFilled(ImVec2(0.0f, 0.0f), display, kDim); }

void TitleRule(ImDrawList* draw, const Frame& f, float x0, float x1, float top) {
  const float edge = std::max(1.0f, std::round(f.s));
  const ImVec2 r0(std::round(f.X(x0)), std::round(f.Y(top)));
  const ImVec2 r1(std::round(f.X(x1)), std::round(f.Y(top + 7.0f)));
  draw->AddRectFilled(r0, r1, kTanDark);
  draw->AddRectFilled(r0, ImVec2(r1.x, r0.y + edge), kTan);
  draw->AddRectFilled(ImVec2(r0.x, r1.y - edge), r1, kTan);
}

void ThinRule(ImDrawList* draw, const Frame& f, float x0, float x1, float top) {
  const float edge = std::max(1.0f, std::round(f.s));
  const float y = std::round(f.Y(top));
  draw->AddRectFilled(ImVec2(std::round(f.X(x0)), y), ImVec2(std::round(f.X(x1)), y + edge), kTan);
}

void ListLine(ImDrawList* draw, const Frame& f, float x, float top, float bottom) {
  const float edge = std::max(1.0f, std::round(f.s));
  const float px = std::round(f.X(x));
  draw->AddRectFilled(ImVec2(px - edge, std::round(f.Y(top))), ImVec2(px, std::round(f.Y(bottom))), kTan);
}

void RowBar(ImDrawList* draw, const Frame& f, float x0, float x1, float top) {
  const float edge = std::max(1.0f, std::round(2.0f * f.s));
  const float a = std::round(f.X(x0)), b = std::round(f.X(x1));
  const float y0 = std::round(f.Y(top)), y1 = std::round(f.Y(top + kRowPitch));
  // Between the red edges a grey falling to black (the game's own bar, measured on SETUP MANAGER's).
  struct Stop {
    float t;
    int grey;
  };
  static constexpr Stop kStops[] = {{0.0f, 55}, {0.35f, 33}, {0.65f, 7}, {0.85f, 0}, {1.0f, 0}};
  const float body0 = y0 + edge, body1 = y1 - edge;
  for (size_t i = 0; i + 1 < std::size(kStops); ++i) {
    const float s0 = std::round(body0 + (body1 - body0) * kStops[i].t);
    const float s1 = std::round(body0 + (body1 - body0) * kStops[i + 1].t);
    if (s1 <= s0) continue;
    const ImU32 c0 = Grey(kStops[i].grey), c1 = Grey(kStops[i + 1].grey);
    draw->AddRectFilledMultiColor(ImVec2(a, s0), ImVec2(b, s1), c0, c0, c1, c1);
  }
  draw->AddRectFilled(ImVec2(a, y0), ImVec2(b, y0 + edge), kRed);
  draw->AddRectFilled(ImVec2(a, y1 - edge), ImVec2(b, y1), kRed);
}

void Arrows(ImDrawList* draw, const Frame& f, float x1, float top, bool left_lit, bool right_lit) {
  const float edge = std::max(1.0f, std::round(2.0f * f.s));
  const float y0 = std::round(f.Y(top)) + edge, y1 = std::round(f.Y(top + kRowPitch)) - edge;
  draw->AddRectFilled(ImVec2(std::round(f.X(x1 - kArrowsBox)), y0), ImVec2(std::round(f.X(x1)), y1), kArrowBox);
  // Two open arrows 8 deep and 16 tall, strokes 3.2 thick (the game's: 9 by 17 with their ink).
  const float centre = x1 - kArrowsBox + 29.5f, mid = top + 17.5f;
  const float half = 8.0f, depth = 4.0f, thick = std::max(1.5f, 3.2f * f.s);
  for (int side = -1; side <= 1; side += 2) {
    const float cx = centre + 7.5f * float(side);
    const float tip = cx + depth * float(side), back = cx - depth * float(side);
    const ImVec2 points[3] = {ImVec2(f.X(back), f.Y(mid - half)), ImVec2(f.X(tip), f.Y(mid)),
                              ImVec2(f.X(back), f.Y(mid + half))};
    const bool lit = side < 0 ? left_lit : right_lit;
    draw->AddPolyline(points, 3, lit ? kWhite : kArrowEnd, ImDrawFlags_None, thick);
  }
}

}  // namespace fm4::popup_look
