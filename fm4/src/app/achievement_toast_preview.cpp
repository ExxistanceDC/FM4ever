// Offline previews of the achievement pop-up: fm4_toast_preview.exe draws the toast with
// the game's own code (achievement_toast_art.cpp: the same pictures and the same animation's quads),
// composited the way the GPU draws ImGui's quads (bilinear, straight alpha), over a game frame or a
// plain backdrop, and writes PNGs. A development tool, not part of the game.
//
//   fm4_toast_preview <out folder> [--background <image>] [--line "<second line>"] [--logo <png>]
//                     [--frames <fps>]
//   fm4_toast_preview <out folder> --notice "<first line>" [--line "<second line>"] --size <w>x<h> --name <file name>
//                     [--corner <share>] [--middle <y of 720>] [--at <seconds>] [--background <image>] [--logo <png>]
// --notice: one picture of the new version's notice (app\update_notice.h) on a mode select picture instead.
// --logo: the badge's logo (the art folder's achievement\badge-logo.png in the game); without, the X.
// --frames: only the animation, as frame-NNNN.png at 1440p, for a GIF or a video.
//
// Writes toast-<w>x<h>.png (whole displays: 16:9 1080p / 1440p / 4K, 21:9 3440x1440, 32:9
// 5120x1440), toast-closeup-1440.png (the X and the trophy, 1:1), toast-animation-1080.png (the
// animation's steps, top to bottom: see kSteps) and toast-long-name-1440.png (a name too long).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>  // CommandLineToArgvW
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "app/achievement_toast_art.h"
#include "app/update_notice_layout.h"
#include "app/path_text.h"

using Microsoft::WRL::ComPtr;
using namespace fm4::achievement_toast;

namespace {

struct Canvas {
  int width = 0, height = 0;
  std::vector<float> rgb;  // 0-255
};

bool LoadImage(IWICImagingFactory* wic, const std::filesystem::path& path, Image* out) {
  ComPtr<IWICBitmapDecoder> decoder;
  ComPtr<IWICBitmapFrameDecode> frame;
  ComPtr<IWICFormatConverter> converter;
  if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                            WICDecodeMetadataCacheOnDemand, &decoder)) ||
      FAILED(decoder->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&converter)) ||
      FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                   nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
    return false;
  }
  UINT w = 0, h = 0;
  converter->GetSize(&w, &h);
  out->width = w;
  out->height = h;
  out->rgba.resize(size_t(w) * h * 4);
  return SUCCEEDED(converter->CopyPixels(nullptr, w * 4, UINT(out->rgba.size()), out->rgba.data()));
}

bool WritePng(IWICImagingFactory* wic, const std::filesystem::path& path, const Canvas& canvas) {
  std::vector<uint8_t> bgr(size_t(canvas.width) * canvas.height * 3);
  for (size_t i = 0; i < size_t(canvas.width) * canvas.height; ++i) {
    for (int c = 0; c < 3; ++c) {
      bgr[i * 3 + c] = uint8_t(std::lround(std::clamp(canvas.rgb[i * 3 + (2 - c)], 0.0f, 255.0f)));
    }
  }
  ComPtr<IWICStream> stream;
  ComPtr<IWICBitmapEncoder> encoder;
  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> options;
  WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
  return SUCCEEDED(wic->CreateStream(&stream)) &&
         SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
         SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
         SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
         SUCCEEDED(encoder->CreateNewFrame(&frame, &options)) && SUCCEEDED(frame->Initialize(options.Get())) &&
         SUCCEEDED(frame->SetSize(UINT(canvas.width), UINT(canvas.height))) &&
         SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat24bppBGR &&
         SUCCEEDED(frame->WritePixels(UINT(canvas.height), UINT(canvas.width) * 3, UINT(bgr.size()),
                                      bgr.data())) &&
         SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
}

// The backdrop: the game frame scaled to cover the display (centred, cropped), or a dark gradient.
Canvas Backdrop(const Image* frame, int width, int height) {
  Canvas canvas{width, height, std::vector<float>(size_t(width) * height * 3)};
  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      float* p = &canvas.rgb[(size_t(y) * width + x) * 3];
      if (!frame || frame->width == 0) {
        const float t = float(y) / float(height);
        p[0] = 70.0f + 60.0f * t;
        p[1] = 90.0f + 50.0f * t;
        p[2] = 120.0f + 30.0f * t;
        continue;
      }
      const float scale = std::max(float(width) / float(frame->width), float(height) / float(frame->height));
      const float sx = (float(x) + 0.5f - float(width) * 0.5f) / scale + float(frame->width) * 0.5f;
      const float sy = (float(y) + 0.5f - float(height) * 0.5f) / scale + float(frame->height) * 0.5f;
      const int ix = std::clamp(int(sx), 0, int(frame->width) - 1);
      const int iy = std::clamp(int(sy), 0, int(frame->height) - 1);
      const uint8_t* s = &frame->rgba[(size_t(iy) * frame->width + ix) * 4];
      p[0] = s[0];
      p[1] = s[1];
      p[2] = s[2];
    }
  }
  return canvas;
}

// A layer's texel, bilinear, clamped at the edges (straight alpha, each channel filtered alone).
void Sample(const Image& image, float u, float v, float out[4]) {
  const float x = u * float(image.width) - 0.5f, y = v * float(image.height) - 0.5f;
  const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
  const float fx = x - float(x0), fy = y - float(y0);
  auto at = [&](int xi, int yi, int c) {
    xi = std::clamp(xi, 0, int(image.width) - 1);
    yi = std::clamp(yi, 0, int(image.height) - 1);
    return float(image.rgba[(size_t(yi) * image.width + xi) * 4 + c]);
  };
  for (int c = 0; c < 4; ++c) {
    const float top = at(x0, y0, c) + (at(x0 + 1, y0, c) - at(x0, y0, c)) * fx;
    const float bottom = at(x0, y0 + 1, c) + (at(x0 + 1, y0 + 1, c) - at(x0, y0 + 1, c)) * fx;
    out[c] = top + (bottom - top) * fy;
  }
}

void DrawToast(Canvas& canvas, const Layers& layers, float t, const Style& style = {}) {
  Quad quads[kMaxQuads];
  const int count = Frame(layers, t, float(canvas.width), float(canvas.height), quads, style);
  for (int i = 0; i < count; ++i) {
    const Quad& q = quads[i];
    const Image& image = q.layer == Layer::kPill    ? layers.pill
                         : q.layer == Layer::kBadge ? layers.badge
                                                    : layers.glyph[q.layer == Layer::kGlyph1 ? 1 : 0];
    if (q.x1 <= q.x0 || q.y1 <= q.y0) continue;
    // Pixels whose centres the quad covers, as the rasterizer picks them.
    const int px0 = std::max(0, int(std::ceil(q.x0 - 0.5f))), px1 = std::min(canvas.width, int(std::ceil(q.x1 - 0.5f)));
    const int py0 = std::max(0, int(std::ceil(q.y0 - 0.5f))), py1 = std::min(canvas.height, int(std::ceil(q.y1 - 0.5f)));
    for (int y = py0; y < py1; ++y) {
      const float v = q.v0 + (float(y) + 0.5f - q.y0) / (q.y1 - q.y0) * (q.v1 - q.v0);
      for (int x = px0; x < px1; ++x) {
        const float u = q.u0 + (float(x) + 0.5f - q.x0) / (q.x1 - q.x0) * (q.u1 - q.u0);
        float s[4];
        Sample(image, u, v, s);
        const float a = s[3] / 255.0f * q.alpha;
        float* p = &canvas.rgb[(size_t(y) * canvas.width + x) * 3];
        for (int c = 0; c < 3; ++c) p[c] = s[c] * a + p[c] * (1.0f - a);
      }
    }
  }
}

// A band of the canvas around the toast's place (rows from y, `height` tall, the full width cut
// to [x, x + width)).
Canvas Crop(const Canvas& canvas, int x, int y, int width, int height) {
  Canvas out{width, height, std::vector<float>(size_t(width) * height * 3)};
  for (int row = 0; row < height; ++row) {
    for (int col = 0; col < width; ++col) {
      const int sx = std::clamp(x + col, 0, canvas.width - 1), sy = std::clamp(y + row, 0, canvas.height - 1);
      for (int c = 0; c < 3; ++c) {
        out.rgb[(size_t(row) * width + col) * 3 + c] = canvas.rgb[(size_t(sy) * canvas.width + sx) * 3 + c];
      }
    }
  }
  return out;
}

Canvas Stack(const std::vector<Canvas>& parts) {
  Canvas out;
  for (const Canvas& part : parts) {
    out.width = std::max(out.width, part.width);
    out.height += part.height;
  }
  out.rgb.assign(size_t(out.width) * out.height * 3, 0.0f);
  int y = 0;
  for (const Canvas& part : parts) {
    for (int row = 0; row < part.height; ++row) {
      std::copy_n(&part.rgb[size_t(row) * part.width * 3], size_t(part.width) * 3,
                  &out.rgb[(size_t(y + row) * out.width) * 3]);
    }
    y += part.height;
  }
  return out;
}

// The toast's band on a display: the final pill's box with a margin of half its height.
void Band(const Layers& layers, int width, int height, int* x, int* y, int* w, int* h) {
  Quad quads[kMaxQuads];
  Frame(layers, 2.0f, float(width), float(height), quads);  // fully open, nothing scaled
  const int margin = layers.height / 2;
  *x = int(quads[0].x0) - margin;
  *y = int(quads[0].y0) - margin;
  *w = layers.pill.width + margin * 2;
  *h = layers.height + margin * 2;
}

// Times (seconds) of toast-animation-1080.png's rows: the pop, the opening, the hold (X), the
// first turn over to the trophy, the trophy, the closing and the shrink.
constexpr float kSteps[] = {0.05f, 0.15f, 0.30f, 0.45f, 0.60f, 0.80f, 1.20f,
                            1.55f, 1.65f, 1.85f, 2.50f, 5.85f, 6.05f, 6.20f, 6.33f};

}  // namespace

int main() {
  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (!argv || argc < 2) {
    std::fprintf(stderr, "usage: fm4_toast_preview <out folder> [--background <image>] [--line \"...\"]\n");
    return 2;
  }
  const std::filesystem::path out = argv[1];
  std::filesystem::path background, logo_path;
  int frames = 0;  // --frames <fps>: the animation's frames instead (frame-NNNN.png)
  std::string line2 = SecondLine("Test Achievement", 15);
  // --notice
  std::string notice, notice_line2;
  std::wstring name = L"notice.png";
  int notice_w = 1920, notice_h = 1080;
  float corner = fm4::update_notice::kCorner, middle = fm4::update_notice::kMiddle, at = 2.4f;
  auto utf8 = [](const wchar_t* text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(n, 1)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, s.data(), n, nullptr, nullptr);
    s.resize(std::strlen(s.c_str()));
    return s;
  };
  for (int i = 2; i + 1 < argc; i += 2) {
    const std::wstring key = argv[i];
    if (key == L"--background") {
      background = argv[i + 1];
    } else if (key == L"--logo") {
      logo_path = argv[i + 1];
    } else if (key == L"--frames") {
      frames = std::wcstol(argv[i + 1], nullptr, 10);
    } else if (key == L"--line") {
      line2 = notice_line2 = utf8(argv[i + 1]);
    } else if (key == L"--notice") {
      notice = utf8(argv[i + 1]);
    } else if (key == L"--name") {
      name = argv[i + 1];
    } else if (key == L"--size") {
      std::swscanf(argv[i + 1], L"%dx%d", &notice_w, &notice_h);
    } else if (key == L"--corner") {
      corner = std::wcstof(argv[i + 1], nullptr);
    } else if (key == L"--middle") {
      middle = std::wcstof(argv[i + 1], nullptr);
    } else if (key == L"--at") {
      at = std::wcstof(argv[i + 1], nullptr);
    }
  }
  std::error_code ec;
  std::filesystem::create_directories(out, ec);
  if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
  ComPtr<IWICImagingFactory> wic;
  if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
    return 1;
  }
  Image frame;
  if (!background.empty() && !LoadImage(wic.Get(), background, &frame)) {
    std::fprintf(stderr, "could not read the background %ls\n", background.c_str());
    return 1;
  }
  const Image* backdrop = frame.width ? &frame : nullptr;
  Image logo;
  if (!logo_path.empty() && !LoadImage(wic.Get(), logo_path, &logo)) {
    std::fprintf(stderr, "could not read the logo %ls\n", logo_path.c_str());
    return 1;
  }
  const Image* logo_ptr = logo.width ? &logo : nullptr;
  const char* kTitle = "ACHIEVEMENT UNLOCKED";
  int failures = 0;
  auto write = [&](const Canvas& canvas, const std::string& name) {
    const std::filesystem::path path = out / name;
    if (WritePng(wic.Get(), path, canvas)) {
      std::printf("%s (%dx%d)\n", fm4::PathText(path).c_str(), canvas.width, canvas.height);
    } else {
      std::fprintf(stderr, "could not write %s\n", fm4::PathText(path).c_str());
      ++failures;
    }
  };

  if (!notice.empty()) {
    Style style;
    style.corner = corner;
    style.min_width = 0.0f;
    style.mark = true;
    // The logo's ink alone, as the game takes it (guide.cpp LogoImage).
    Image mark;
    if (logo_ptr) {
      uint32_t x0 = logo.width, y0 = logo.height, x1 = 0, y1 = 0;
      for (uint32_t y = 0; y < logo.height; ++y) {
        for (uint32_t x = 0; x < logo.width; ++x) {
          if (logo.rgba[(size_t(y) * logo.width + x) * 4 + 3] <= 8) continue;
          x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x + 1), y1 = std::max(y1, y + 1);
        }
      }
      if (x1 > x0 && y1 > y0) {
        mark.width = x1 - x0;
        mark.height = y1 - y0;
        for (uint32_t y = y0; y < y1; ++y) {
          const uint8_t* row = &logo.rgba[(size_t(y) * logo.width + x0) * 4];
          mark.rgba.insert(mark.rgba.end(), row, row + size_t(mark.width) * 4);
        }
      }
    }
    Layers layers;
    Render(notice, notice_line2, HeightFor(float(notice_w), float(notice_h)), &layers, &mark, style);
    style.top = fm4::update_notice::TopOf(float(notice_w), float(notice_h), float(layers.height), middle);
    Canvas canvas = Backdrop(backdrop, notice_w, notice_h);
    DrawToast(canvas, layers, at, style);
    write(canvas, fm4::PathText(std::filesystem::path(name)));
    std::printf("  %ux%d px at y %.0f\n", layers.pill.width, layers.height, style.top);
    wic.Reset();
    CoUninitialize();
    LocalFree(argv);
    return failures ? 1 : 0;
  }

  // The animation as frames at 1440p (the toast's band, `frames` a second), then 0.6 s without it so
  // a looping GIF reads as one toast after another.
  if (frames > 0) {
    Layers layers;
    Render(kTitle, line2, HeightFor(2560.0f, 1440.0f), &layers, logo_ptr);
    int x, y, w, h;
    Band(layers, 2560, 1440, &x, &y, &w, &h);
    const Canvas base = Backdrop(backdrop, 2560, 1440);
    const int count = int(std::ceil((kSeconds + 0.6f) * float(frames)));
    for (int i = 0; i < count; ++i) {
      Canvas canvas = base;
      DrawToast(canvas, layers, float(i) / float(frames));
      char name[32];
      std::snprintf(name, sizeof(name), "frame-%04d.png", i);
      const std::filesystem::path path = out / name;
      if (!WritePng(wic.Get(), path, Crop(canvas, x, y, w, h))) ++failures;
    }
    std::printf("%d frames %dx%d at %d a second in %s\n", count, w, h, frames, fm4::PathText(out).c_str());
    wic.Reset();
    CoUninitialize();
    LocalFree(argv);
    return failures ? 1 : 0;
  }

  // Whole displays, the toast held (the X).
  const int kDisplays[][2] = {{1920, 1080}, {2560, 1440}, {3840, 2160}, {3440, 1440}, {5120, 1440}};
  for (const auto& d : kDisplays) {
    Layers layers;
    Render(kTitle, line2, HeightFor(float(d[0]), float(d[1])), &layers, logo_ptr);
    Canvas canvas = Backdrop(backdrop, d[0], d[1]);
    DrawToast(canvas, layers, 1.2f);
    write(canvas, "toast-" + std::to_string(d[0]) + "x" + std::to_string(d[1]) + ".png");
    std::printf("  pill %ux%d px\n", layers.pill.width, layers.height);
  }

  // Close-up at 1440p: the X, then the trophy.
  {
    Layers layers;
    Render(kTitle, line2, HeightFor(2560.0f, 1440.0f), &layers, logo_ptr);
    int x, y, w, h;
    Band(layers, 2560, 1440, &x, &y, &w, &h);
    std::vector<Canvas> rows;
    for (float t : {1.2f, 2.5f}) {
      Canvas canvas = Backdrop(backdrop, 2560, 1440);
      DrawToast(canvas, layers, t);
      rows.push_back(Crop(canvas, x, y, w, h));
    }
    write(Stack(rows), "toast-closeup-1440.png");
  }

  // The animation at 1080p.
  {
    Layers layers;
    Render(kTitle, line2, HeightFor(1920.0f, 1080.0f), &layers, logo_ptr);
    int x, y, w, h;
    Band(layers, 1920, 1080, &x, &y, &w, &h);
    std::vector<Canvas> rows;
    for (float t : kSteps) {
      Canvas canvas = Backdrop(backdrop, 1920, 1080);
      DrawToast(canvas, layers, t);
      rows.push_back(Crop(canvas, x, y, w, h));
    }
    write(Stack(rows), "toast-animation-1080.png");
  }

  // A name too long for the pill: the widest pill, the name cut with an ellipsis.
  {
    Layers layers;
    Render(kTitle,
           SecondLine("An Achievement Name Much Longer Than Any The Game Has, To See Where It Stops", 50),
           HeightFor(2560.0f, 1440.0f), &layers, logo_ptr);
    int x, y, w, h;
    Band(layers, 2560, 1440, &x, &y, &w, &h);
    Canvas canvas = Backdrop(backdrop, 2560, 1440);
    DrawToast(canvas, layers, 2.5f);
    write(Crop(canvas, x, y, w, h), "toast-long-name-1440.png");
  }
  wic.Reset();  // before COM goes
  CoUninitialize();
  LocalFree(argv);
  return failures ? 1 : 0;
}
