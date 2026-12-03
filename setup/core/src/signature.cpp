// FM4ever Setup: the signature check (see signature.h).
#include "fm4setup/signature.h"

#include "monocypher-ed25519.h"

namespace fm4setup {

namespace {

int HexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string_view WithoutLineEnd(std::string_view text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
  return text;
}

}  // namespace

bool VerifyEd25519(const Ed25519PublicKey& key, const void* message, size_t size, const Ed25519Signature& signature) {
  // crypto_ed25519_check reads message_size bytes from message: an empty message may have no pointer.
  static const uint8_t kEmpty = 0;
  const uint8_t* bytes = size ? static_cast<const uint8_t*>(message) : &kEmpty;
  return crypto_ed25519_check(signature.data(), key.data(), bytes, size) == 0;
}

bool ParseHex(std::string_view text, uint8_t* out, size_t size) {
  if (text.size() != size * 2) return false;
  for (char c : text) {
    if (HexDigit(c) < 0) return false;
  }
  for (size_t i = 0; i < size; ++i) {
    out[i] = static_cast<uint8_t>(HexDigit(text[i * 2]) * 16 + HexDigit(text[i * 2 + 1]));
  }
  return true;
}

bool ParsePublicKeyText(std::string_view text, Ed25519PublicKey& out) {
  return ParseHex(WithoutLineEnd(text), out.data(), out.size());
}

bool ParseSignatureText(std::string_view text, Ed25519Signature& out) {
  return ParseHex(WithoutLineEnd(text), out.data(), out.size());
}

}  // namespace fm4setup
