#include "core/sha256.h"

#include <cstring>
#include <vector>

namespace mpc {
namespace {

constexpr uint32_t K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void compress(Sha256& s, const uint8_t* p) {
  uint32_t w[64];
  for (int i = 0; i < 16; ++i) {
    w[i] = (uint32_t(p[4 * i]) << 24) | (uint32_t(p[4 * i + 1]) << 16) |
           (uint32_t(p[4 * i + 2]) << 8) | uint32_t(p[4 * i + 3]);
  }
  for (int i = 16; i < 64; ++i) {
    uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s.h[0], b = s.h[1], c = s.h[2], d = s.h[3];
  uint32_t e = s.h[4], f = s.h[5], g = s.h[6], h = s.h[7];
  for (int i = 0; i < 64; ++i) {
    uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
    uint32_t ch = (e & f) ^ (~e & g);
    uint32_t t1 = h + S1 + ch + K[i] + w[i];
    uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
    uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint32_t t2 = S0 + maj;
    h = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  s.h[0] += a;
  s.h[1] += b;
  s.h[2] += c;
  s.h[3] += d;
  s.h[4] += e;
  s.h[5] += f;
  s.h[6] += g;
  s.h[7] += h;
}

}  // namespace

Sha256::Sha256() {
  h[0] = 0x6a09e667u;
  h[1] = 0xbb67ae85u;
  h[2] = 0x3c6ef372u;
  h[3] = 0xa54ff53au;
  h[4] = 0x510e527fu;
  h[5] = 0x9b05688cu;
  h[6] = 0x1f83d9abu;
  h[7] = 0x5be0cd19u;
}

void Sha256::update(const void* data, size_t n) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  len += n;
  if (bufLen) {
    size_t take = 64 - bufLen;
    if (take > n) take = n;
    std::memcpy(buf + bufLen, p, take);
    bufLen += take;
    p += take;
    n -= take;
    if (bufLen == 64) {
      compress(*this, buf);
      bufLen = 0;
    }
  }
  while (n >= 64) {
    compress(*this, p);
    p += 64;
    n -= 64;
  }
  if (n) {
    std::memcpy(buf, p, n);
    bufLen = n;
  }
}

void Sha256::final(uint8_t out[32]) {
  uint64_t bits = len * 8;
  uint8_t pad = 0x80;
  update(&pad, 1);
  uint8_t zero = 0;
  while (bufLen != 56) update(&zero, 1);
  uint8_t lenBuf[8];
  for (int i = 0; i < 8; ++i) lenBuf[i] = uint8_t(bits >> (56 - 8 * i));
  update(lenBuf, 8);
  for (int i = 0; i < 8; ++i) {
    out[4 * i] = uint8_t(h[i] >> 24);
    out[4 * i + 1] = uint8_t(h[i] >> 16);
    out[4 * i + 2] = uint8_t(h[i] >> 8);
    out[4 * i + 3] = uint8_t(h[i]);
  }
}

void sha256(const void* data, size_t n, uint8_t out[32]) {
  Sha256 s;
  s.update(data, n);
  s.final(out);
}

void hmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* const* parts,
                const size_t* partLens, int partCount, uint8_t out[32]) {
  uint8_t k[64] = {0};
  if (keyLen > 64) {
    sha256(key, keyLen, k);
  } else {
    std::memcpy(k, key, keyLen);
  }
  uint8_t ipad[64], opad[64];
  for (int i = 0; i < 64; ++i) {
    ipad[i] = uint8_t(k[i] ^ 0x36);
    opad[i] = uint8_t(k[i] ^ 0x5c);
  }
  Sha256 inner;
  inner.update(ipad, 64);
  for (int i = 0; i < partCount; ++i) inner.update(parts[i], partLens[i]);
  uint8_t innerDigest[32];
  inner.final(innerDigest);

  Sha256 outer;
  outer.update(opad, 64);
  outer.update(innerDigest, 32);
  outer.final(out);
}

void pbkdf2Sha256(const std::string& password, const std::string& salt, uint32_t iterations,
                  uint8_t* out, size_t outLen) {
  const size_t hLen = 32;
  for (size_t block = 1; (block - 1) * hLen < outLen; ++block) {
    uint8_t saltBlock[512];
    size_t saltLen = salt.size();
    if (saltLen > sizeof(saltBlock) - 4) saltLen = sizeof(saltBlock) - 4;
    std::memcpy(saltBlock, salt.data(), saltLen);
    saltBlock[saltLen] = uint8_t(block >> 24);
    saltBlock[saltLen + 1] = uint8_t(block >> 16);
    saltBlock[saltLen + 2] = uint8_t(block >> 8);
    saltBlock[saltLen + 3] = uint8_t(block);

    uint8_t u[32], t[32], tmp[32];
    hmacSha256(reinterpret_cast<const uint8_t*>(password.data()), password.size(), saltBlock,
               saltLen + 4, u);
    std::memcpy(t, u, 32);
    for (uint32_t i = 1; i < iterations; ++i) {
      hmacSha256(reinterpret_cast<const uint8_t*>(password.data()), password.size(), u, 32, tmp);
      std::memcpy(u, tmp, 32);
      for (int j = 0; j < 32; ++j) t[j] ^= u[j];
    }
    size_t offset = (block - 1) * hLen;
    size_t take = outLen - offset < hLen ? outLen - offset : hLen;
    std::memcpy(out + offset, t, take);
  }
}

}  // namespace mpc
