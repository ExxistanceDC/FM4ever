// The source game labels' pictures (game\port_labels.h): one per label, made at start-up.
#pragma once

#include <vector>

#include "exec/wide_art.h"

namespace fm4::gpu {

// Reads the ported cars' source games and adds a replacement picture per label to `images`: the tile-sized picture
// with the label's text in FM4's font A (the player's Fonts.zip), in place of the label's signal texture (the
// player's Textures.zip; its size, format and XXH3 read from the file). Nothing without the native renderer
// presenting, or for a label whose font or texture cannot be read. Start-up, once (LoadWideArt).
void AddPortLabelArt(std::vector<renderer::exec::WideArtImage>* images);

}  // namespace fm4::gpu
