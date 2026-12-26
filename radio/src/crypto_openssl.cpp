// SPDX-License-Identifier: GPL-2.0-only
#include "crypto.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <algorithm>
#include <cstring>

namespace crypto {

namespace {

bool aes_ecb_op(const uint8_t *key, size_t key_len, const uint8_t in[16], uint8_t out[16],
                bool enc) {
  const EVP_CIPHER *c = (key_len == 32)   ? EVP_aes_256_ecb()
                        : (key_len == 24) ? EVP_aes_192_ecb()
                                          : EVP_aes_128_ecb();
  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  int outl = 0, finl = 0;
  bool ok = EVP_CipherInit_ex(ctx, c, nullptr, key, nullptr, enc ? 1 : 0) == 1 &&
            EVP_CIPHER_CTX_set_padding(ctx, 0) == 1 &&
            EVP_CipherUpdate(ctx, out, &outl, in, 16) == 1 &&
            EVP_CipherFinal_ex(ctx, out + outl, &finl) == 1 &&
            (outl + finl) == 16;
  EVP_CIPHER_CTX_free(ctx);
  return ok;
}

} // namespace

bool pmk_from_passphrase(const std::string &passphrase, const std::string &ssid, uint8_t pmk[32]) {
  return PKCS5_PBKDF2_HMAC_SHA1(passphrase.data(), static_cast<int>(passphrase.size()),
                                reinterpret_cast<const unsigned char *>(ssid.data()),
                                static_cast<int>(ssid.size()), 4096, 32, pmk) == 1;
}

bool hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len,
               uint8_t out[20]) {
  unsigned int outl = 20;
  return HMAC(EVP_sha1(), key, static_cast<int>(key_len), data, len, out, &outl) != nullptr &&
         outl == 20;
}

bool hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data, size_t len,
                 uint8_t out[32]) {
  unsigned int outl = 32;
  return HMAC(EVP_sha256(), key, static_cast<int>(key_len), data, len, out, &outl) != nullptr &&
         outl == 32;
}

bool prf_sha1(const uint8_t *key, size_t key_len, const char *label, const uint8_t *data,
              size_t data_len, uint8_t *out, size_t out_len) {
  const size_t label_len = std::strlen(label);
  std::vector<uint8_t> buf(label_len + 1 + data_len + 1);
  std::memcpy(buf.data(), label, label_len);
  buf[label_len] = 0;
  std::memcpy(buf.data() + label_len + 1, data, data_len);
  size_t pos = 0;
  for (uint8_t i = 0; pos < out_len; i++) {
    buf.back() = i;
    uint8_t digest[20];
    if (!hmac_sha1(key, key_len, buf.data(), buf.size(), digest)) return false;
    const size_t n = std::min<size_t>(20, out_len - pos);
    std::memcpy(out + pos, digest, n);
    pos += n;
  }
  return true;
}

bool aes_unwrap(const uint8_t *kek, size_t kek_len, const uint8_t *in, size_t in_len,
                std::vector<uint8_t> &out) {
  if (in_len < 24 || in_len % 8) return false;
  const size_t n = in_len / 8 - 1;
  uint8_t a[8];
  std::memcpy(a, in, 8);
  out.assign(in + 8, in + in_len);
  for (int j = 5; j >= 0; j--) {
    for (size_t i = n; i >= 1; i--) {
      uint8_t b[16], r[16];
      std::memcpy(b, a, 8);
      const uint64_t t = static_cast<uint64_t>(n) * j + i;
      for (int k = 0; k < 8; k++) b[7 - k] ^= static_cast<uint8_t>(t >> (8 * k));
      std::memcpy(b + 8, out.data() + (i - 1) * 8, 8);
      if (!aes_ecb_op(kek, kek_len, b, r, false)) return false;
      std::memcpy(a, r, 8);
      std::memcpy(out.data() + (i - 1) * 8, r + 8, 8);
    }
  }
  for (int k = 0; k < 8; k++)
    if (a[k] != 0xa6) return false;
  return true;
}

bool aes_wrap(const uint8_t *kek, size_t kek_len, const uint8_t *in, size_t in_len,
              std::vector<uint8_t> &out) {
  if (in_len < 16 || in_len % 8) return false;
  const size_t n = in_len / 8;
  uint8_t a[8];
  std::memset(a, 0xa6, 8);
  std::vector<uint8_t> r(in, in + in_len);
  for (int j = 0; j <= 5; j++) {
    for (size_t i = 1; i <= n; i++) {
      uint8_t b[16], e[16];
      std::memcpy(b, a, 8);
      std::memcpy(b + 8, r.data() + (i - 1) * 8, 8);
      if (!aes_ecb_op(kek, kek_len, b, e, true)) return false;
      const uint64_t t = static_cast<uint64_t>(n) * j + i;
      std::memcpy(a, e, 8);
      for (int k = 0; k < 8; k++) a[7 - k] ^= static_cast<uint8_t>(t >> (8 * k));
      std::memcpy(r.data() + (i - 1) * 8, e + 8, 8);
    }
  }
  out.assign(a, a + 8);
  out.insert(out.end(), r.begin(), r.end());
  return true;
}

bool sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
  return SHA256(data, len, out) != nullptr;
}

bool aes_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
  return aes_ecb_op(key, 16, in, out, true);
}

bool random_bytes(uint8_t *out, size_t len) {
  return RAND_bytes(out, static_cast<int>(len)) == 1;
}

} // namespace crypto
