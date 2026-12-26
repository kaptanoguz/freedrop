// SPDX-License-Identifier: GPL-2.0-only
#include "ccmp.h"

#include <openssl/evp.h>

#include <cstring>

namespace ccmp {

namespace {

bool is_qos_data(const uint8_t *f) { return (f[0] & 0x0c) == 0x08 && (f[0] & 0x80); }

size_t aad_and_nonce(const uint8_t *f, size_t h, uint64_t pn, uint8_t aad[32], uint8_t nonce[13]) {
  const bool data = (f[0] & 0x0c) == 0x08;
  const bool a4 = (f[1] & 0x03) == 0x03;
  size_t n = 0;
  uint8_t fc0 = f[0], fc1 = f[1];
  if (data) fc0 &= 0x8f;
  fc1 &= static_cast<uint8_t>(~(0x08 | 0x10 | 0x20));
  fc1 |= 0x40;
  if (is_qos_data(f)) fc1 &= 0x7f;
  aad[n++] = fc0;
  aad[n++] = fc1;
  std::memcpy(aad + n, f + 4, 18);
  n += 18;
  aad[n++] = static_cast<uint8_t>(f[22] & 0x0f);
  aad[n++] = 0;
  size_t at = 24;
  if (a4) {
    std::memcpy(aad + n, f + 24, 6);
    n += 6;
    at = 30;
  }
  uint8_t tid = 0;
  if (is_qos_data(f) && at + 2 <= h) {
    tid = f[at] & 0x0f;
    aad[n++] = tid;
    aad[n++] = 0;
  }
  nonce[0] = static_cast<uint8_t>(data ? tid : 0x10);
  std::memcpy(nonce + 1, f + 10, 6);
  for (int i = 0; i < 6; i++) nonce[7 + i] = static_cast<uint8_t>(pn >> (8 * (5 - i)));
  return n;
}

} // namespace

size_t header_len(const uint8_t *f, size_t len) {
  if (len < 24) return 0;
  size_t h = 24;
  if ((f[0] & 0x0c) == 0x08) {
    if ((f[1] & 0x03) == 0x03) h += 6;
    if (f[0] & 0x80) {
      h += 2;
      if (f[1] & 0x80) h += 4;
    }
  }
  return h <= len ? h : 0;
}

uint64_t packet_number(const uint8_t hdr[8]) {
  return static_cast<uint64_t>(hdr[0]) | static_cast<uint64_t>(hdr[1]) << 8 |
         static_cast<uint64_t>(hdr[4]) << 16 | static_cast<uint64_t>(hdr[5]) << 24 |
         static_cast<uint64_t>(hdr[6]) << 32 | static_cast<uint64_t>(hdr[7]) << 40;
}

Key::~Key() { clear(); }

void Key::clear() {
  if (_key) {
    delete[] static_cast<uint8_t *>(_key);
    _key = nullptr;
  }
  _alg = nullptr;
}

bool Key::set(const uint8_t tk[16]) {
  clear();
  auto *k = new uint8_t[16];
  std::memcpy(k, tk, 16);
  _key = k;
  return true;
}

bool Key::seal(const uint8_t *plain, size_t len, uint64_t pn, unsigned key_id,
               std::vector<uint8_t> &out) const {
  const size_t h = header_len(plain, len);
  if (!_key || !h) return false;
  const size_t body = len - h;
  out.resize(h + 8 + body + kMicLen);
  std::memcpy(out.data(), plain, h);
  out[1] |= 0x40;
  const uint8_t ccmp_hdr[8] = {static_cast<uint8_t>(pn),
                               static_cast<uint8_t>(pn >> 8),
                               0,
                               static_cast<uint8_t>(0x20 | (key_id & 3) << 6),
                               static_cast<uint8_t>(pn >> 16),
                               static_cast<uint8_t>(pn >> 24),
                               static_cast<uint8_t>(pn >> 32),
                               static_cast<uint8_t>(pn >> 40)};
  std::memcpy(out.data() + h, ccmp_hdr, 8);
  uint8_t aad[32], nonce[13];
  const size_t aad_len = aad_and_nonce(out.data(), h, pn, aad, nonce);

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  int outl = 0, finl = 0;
  bool ok =
      EVP_EncryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_IVLEN, 13, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_TAG, kMicLen, nullptr) == 1 &&
      EVP_EncryptInit_ex(ctx, nullptr, nullptr, static_cast<const uint8_t *>(_key), nonce) == 1 &&
      EVP_EncryptUpdate(ctx, nullptr, &outl, nullptr, static_cast<int>(body)) == 1 &&
      EVP_EncryptUpdate(ctx, nullptr, &outl, aad, static_cast<int>(aad_len)) == 1 &&
      EVP_EncryptUpdate(ctx, out.data() + h + 8, &outl, plain + h, static_cast<int>(body)) == 1 &&
      EVP_EncryptFinal_ex(ctx, out.data() + h + 8 + outl, &finl) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_GET_TAG, kMicLen, out.data() + h + 8 + body) == 1;
  EVP_CIPHER_CTX_free(ctx);
  return ok;
}

bool Key::open(const uint8_t *frame, size_t len, std::vector<uint8_t> &out) const {
  const size_t h = header_len(frame, len);
  if (!_key || !h || len < h + kHeaderLen + kMicLen || !(frame[h + 3] & 0x20)) return false;
  const uint64_t pn = packet_number(frame + h);
  uint8_t aad[32], nonce[13];
  const size_t aad_len = aad_and_nonce(frame, h, pn, aad, nonce);
  const size_t body = len - h - kHeaderLen - kMicLen;
  out.resize(h + kHeaderLen + body);
  std::memcpy(out.data(), frame, h + kHeaderLen);
  uint8_t tag[kMicLen];
  std::memcpy(tag, frame + len - kMicLen, kMicLen);

  EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
  if (!ctx) return false;
  int outl = 0;
  bool ok =
      EVP_DecryptInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_IVLEN, 13, nullptr) == 1 &&
      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_TAG, kMicLen, tag) == 1 &&
      EVP_DecryptInit_ex(ctx, nullptr, nullptr, static_cast<const uint8_t *>(_key), nonce) == 1 &&
      EVP_DecryptUpdate(ctx, nullptr, &outl, nullptr, static_cast<int>(body)) == 1 &&
      EVP_DecryptUpdate(ctx, nullptr, &outl, aad, static_cast<int>(aad_len)) == 1 &&
      EVP_DecryptUpdate(ctx, out.data() + h + kHeaderLen, &outl, frame + h + kHeaderLen,
                        static_cast<int>(body)) == 1;
  EVP_CIPHER_CTX_free(ctx);
  return ok && static_cast<size_t>(outl) == body;
}

} // namespace ccmp
