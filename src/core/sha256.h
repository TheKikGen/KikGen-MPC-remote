// SHA-256, HMAC-SHA256 and the password KDF used by the remote-screen protocol.
// The original application implements the same primitives inline (no crypto library).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace mpc {

struct Sha256 {
  uint32_t h[8];
  uint64_t len = 0;
  uint8_t buf[64];
  size_t bufLen = 0;

  Sha256();
  void update(const void* data, size_t n);
  void final(uint8_t out[32]);
};

void sha256(const void* data, size_t n, uint8_t out[32]);

// HMAC-SHA256 over `parts` concatenated in order.
void hmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* const* parts,
                const size_t* partLens, int partCount, uint8_t out[32]);

inline void hmacSha256(const uint8_t* key, size_t keyLen, const void* data, size_t n,
                       uint8_t out[32]) {
  const uint8_t* parts[1] = {static_cast<const uint8_t*>(data)};
  const size_t lens[1] = {n};
  hmacSha256(key, keyLen, parts, lens, 1, out);
}

// PBKDF2-HMAC-SHA256 (RFC 8018). Used with 10000 iterations.
void pbkdf2Sha256(const std::string& password, const std::string& salt, uint32_t iterations,
                  uint8_t* out, size_t outLen);

}  // namespace mpc
