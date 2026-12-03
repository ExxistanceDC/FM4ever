// Debugging aid (the benchmark replay): fm4_debug_secure_stream_dump = <folder> logs every
// read of a "security stream" file (an HMAC digest, a 20-byte header
// whose five words XOR to the plaintext length and whose last 16 bytes are the IV, then AES-128-CBC
// ciphertext) - the caller, the HMAC type, the keys' bytes - and writes each decrypted plaintext
// into that folder as <n>-<caller>.bin. Off (empty, the default): the hook only calls through.
//
// The reader, sub_8296E070 (default.xex 0.0.4.8; FM4ever's disassembly): r3 the stream object,
// r5 the HMAC type (digest 0x14 / 0x20 / 0x30 / 0x40 bytes for 0 / 1 / 2 / 3: 0x8296E11C-0x8296E154),
// r6 / r7 the HMAC key and its length (passed to the HMAC init sub_82695268 at 0x8296E23C), r8 the
// 16-byte AES key (copied and obscured at 0x8296E0D8-0x8296E0E4). On success the plaintext is the
// byte vector at stream +0x44 (begin) / +0x48 (end), resized to the plaintext length at 0x8296E304,
// and +0x68 stays 1 (cleared on failure, 0x8296E340).
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/hook.h>
#include <rex/logging.h>

#include "game/guest_call.h"

REXCVAR_DEFINE_STRING(fm4_debug_secure_stream_dump, "", "FM4",
                      "Debug: log every security-stream file the game reads (caller, HMAC type, "
                      "keys) and write its decrypted plaintext into this folder (empty = off)");

REX_EXTERN(__imp__sub_8296E070);

namespace {

std::string Hex(const uint8_t* base, uint32_t address, uint32_t length) {
  std::string out;
  for (uint32_t i = 0; i < length && i < 128; ++i) out += fmt::format("{:02X}", base[address + i]);
  return out;
}

}  // namespace

REX_HOOK_RAW(sub_8296E070) {
  const std::string folder = REXCVAR_GET(fm4_debug_secure_stream_dump);
  if (folder.empty()) {
    __imp__sub_8296E070(ctx, base);
    return;
  }
  const uint32_t stream = ctx.r3.u32, type = ctx.r5.u32, hmac_key = ctx.r6.u32,
                 hmac_length = ctx.r7.u32, aes_key = ctx.r8.u32, caller = uint32_t(ctx.lr);
  const std::string hmac_hex = hmac_key ? Hex(base, hmac_key, hmac_length) : std::string("-");
  const std::string aes_hex = aes_key ? Hex(base, aes_key, 16) : std::string("-");
  __imp__sub_8296E070(ctx, base);
  static int count = 0;
  const bool ok = base[stream + 0x68] != 0;
  const uint32_t begin = fm4::guest::Load32(base, stream + 0x44);
  const uint32_t end = fm4::guest::Load32(base, stream + 0x48);
  const uint32_t size = ok && end > begin ? end - begin : 0;
  ++count;
  REXLOG_INFO("[secure-stream] read {} from {:08X}: {}, {} bytes; HMAC type {}, key ({} bytes) {}; "
              "AES key {}",
              count, caller, ok ? "ok" : "FAILED", size, type, hmac_length, hmac_hex, aes_hex);
  if (!size) return;
  std::error_code ec;
  std::filesystem::create_directories(folder, ec);
  std::ofstream(std::filesystem::path(folder) / fmt::format("{:03}-{:08X}.bin", count, caller),
                std::ios::binary)
      .write(reinterpret_cast<const char*>(base + begin), std::streamsize(size));
}
