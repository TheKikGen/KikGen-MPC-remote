#include "core/protocol.h"
#include "core/sha256.h"
#include "test_util.h"

using namespace mpc;

TEST(sha256_known_vectors) {
  uint8_t out[32];
  sha256("abc", 3, out);
  CHECK_HEX(out, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  sha256("", 0, out);
  CHECK_HEX(out, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  const char* longText =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  sha256(longText, strlen(longText), out);
  CHECK_HEX(out, 32, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(hmac_sha256_rfc4231) {
  uint8_t out[32];
  hmacSha256(reinterpret_cast<const uint8_t*>("Jefe"), 4, "what do ya want for nothing?", 28,
             out);
  CHECK_HEX(out, 32, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

  // Key longer than the block size, to exercise the hash-the-key path.
  uint8_t key[131];
  memset(key, 0xaa, sizeof(key));
  const char* data = "Test Using Larger Than Block-Size Key - Hash Key First";
  hmacSha256(key, sizeof(key), data, strlen(data), out);
  CHECK_HEX(out, 32, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
}

TEST(pbkdf2_sha256_reference) {
  uint8_t out[32];
  pbkdf2Sha256("secret", "remote-screen/v1", 10000, out, 32);
  CHECK_HEX(out, 32, "684e101c145eea784784dcefdd10cd22aa5e815e8bed26ce1379d3cfe4ceb969");

  pbkdf2Sha256("", "remote-screen/v1", 10000, out, 32);
  CHECK_HEX(out, 32, "e7c4c3ff633238a1e32f853dee38f72c655f9a50c86d6e20ea7ab86c42081f85");
}

TEST(proofs_match_reference) {
  uint8_t key[32];
  deriveAuthKey("secret", key);
  uint8_t nonce[16];
  for (int i = 0; i < 16; ++i) nonce[i] = uint8_t(i);
  uint8_t challenge[16];
  for (int i = 0; i < 16; ++i) challenge[i] = uint8_t(0x10 + i);
  uint8_t client[32], server[32];
  // HMAC(key, label || serverChallenge || clientNonce)
  makeClientProof(key, challenge, nonce, client);
  makeServerProof(key, challenge, nonce, server);
  CHECK_HEX(client, 32, "a46546d39e3075ac856d58cede494dc7f9c4bd1d9cc5ad0faa46a9f0cb2c1afb");
  CHECK_HEX(server, 32, "a2f1db2e28be0cc3bf84162e43939ae3f66545e2a06614b3c64c58a90348c828");
  CHECK(!constantTimeEqual(client, server, 32));
  CHECK(constantTimeEqual(client, client, 32));
}

TEST_MAIN()
