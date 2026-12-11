// The custom-music player's song tags and cover art: title, artist and the embedded picture of an MP3
// (ID3v2.2 / 2.3 / 2.4, ID3v1), a FLAC (its Vorbis comment and PICTURE blocks), an Ogg Vorbis file (its comment
// header, METADATA_BLOCK_PICTURE) and a WAV (LIST INFO, an id3 chunk). FM4ever's own parsers; the pictures are
// decoded with stb_image (JPEG, PNG). Any thread; no shared state.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fm4::music {

struct Tags {
  std::string title;              // UTF-8, empty when the file has none
  std::string artist;             // UTF-8, empty when the file has none
  std::vector<uint8_t> picture;   // the encoded picture (JPEG / PNG ...): the front cover, else the first one
  int picture_type = -1;          // its ID3 / FLAC picture type (3 = front cover), -1 none
};

// The file's tags; the picture only when `want_picture` (the folder scan leaves it out and seeks past it).
Tags ReadTags(const std::filesystem::path& path, bool want_picture);

// A picture beside the song for a file without one of its own, from the song's folder (any case; .jpg, .jpeg, .png):
// cover, folder, front, album, albumart, then Windows Media Player's AlbumArt_{...}_Large, AlbumArtSmall and
// AlbumArt_{...}_Small (hidden ones too); else the folder's only picture. Empty when there is none.
std::vector<uint8_t> FolderPicture(const std::filesystem::path& song);
// The same choice: the picture file in `folder` (empty when none), and over a list of files (the tests).
std::filesystem::path FolderPicturePath(const std::filesystem::path& folder);
std::filesystem::path PickFolderPicture(const std::vector<std::filesystem::path>& files);
// A file's place in that order: 0 cover ... 7 AlbumArt_{...}_Small, kAnyPicture another picture, -1 no picture.
constexpr int kAnyPicture = 100;
int FolderPictureRank(const std::filesystem::path& file);

// `encoded` (JPEG or PNG) as RGBA8, rows top-down, scaled down (a box filter) so neither side is over `max_side`.
// False when it cannot be decoded.
bool DecodePicture(const std::vector<uint8_t>& encoded, uint32_t max_side, std::vector<uint8_t>* rgba,
                   uint32_t* width, uint32_t* height);

// The song's name from its file name: the stem, as UTF-8.
std::string TitleFromFileName(const std::filesystem::path& path);

// The parsers over a block of memory (the unit tests; ReadTags streams the same code over the file).
// `data` starts at the tag's "ID3" header / the Vorbis comment's vendor length / a FLAC PICTURE block's type.
void ParseId3v2(const uint8_t* data, size_t size, bool want_picture, Tags* tags);
void ParseId3v1(const uint8_t* data, size_t size, Tags* tags);  // the 128 bytes from "TAG"
void ParseVorbisComment(const uint8_t* data, size_t size, bool want_picture, Tags* tags);
bool ParseFlacPicture(const uint8_t* data, size_t size, std::vector<uint8_t>* picture, int* type);
// The whole file in memory: as ReadTags.
Tags ParseFile(const uint8_t* data, size_t size, int format, bool want_picture);  // format: music::Format

}  // namespace fm4::music
