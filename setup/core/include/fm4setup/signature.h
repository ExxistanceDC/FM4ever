// FM4ever Setup: checks the Ed25519 signature on a release's list.
// Monocypher 4.0.3 does the arithmetic (setup/thirdparty/monocypher).
// Only checking lives here: signing is the release signer's, on the release maker's PC.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace fm4setup {

using Ed25519PublicKey = std::array<uint8_t, 32>;
using Ed25519Signature = std::array<uint8_t, 64>;

// True when `signature` is the Ed25519 signature (RFC 8032) of exactly these bytes under this key.
bool VerifyEd25519(const Ed25519PublicKey& key, const void* message, size_t size, const Ed25519Signature& signature);

// Exactly 2 * size hex digits (either case) into out. Nothing is written when it returns false.
bool ParseHex(std::string_view text, uint8_t* out, size_t size);

// A public key file (.fm4pub) or a signature file (.sig): one line of hex, a line ending allowed.
bool ParsePublicKeyText(std::string_view text, Ed25519PublicKey& out);
bool ParseSignatureText(std::string_view text, Ed25519Signature& out);

}  // namespace fm4setup
