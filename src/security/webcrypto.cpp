/* MPL 2.0 - security/webcrypto
 *
 * Реализация криптографического движка WebCrypto поверх OpenSSL EVP/HMAC/RAND.
 */
#include "security/webcrypto.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <memory>

namespace security::crypto {

namespace {

const EVP_MD* ToEvpMd(HashAlgorithm alg) noexcept {
  switch (alg) {
    case HashAlgorithm::Sha1: return EVP_sha1();
    case HashAlgorithm::Sha256: return EVP_sha256();
    case HashAlgorithm::Sha384: return EVP_sha384();
    case HashAlgorithm::Sha512: return EVP_sha512();
  }
  return EVP_sha256();
}

const EVP_CIPHER* ToAesGcmCipher(size_t keyLen) noexcept {
  switch (keyLen) {
    case 16: return EVP_aes_128_gcm();
    case 24: return EVP_aes_192_gcm();
    case 32: return EVP_aes_256_gcm();
    default: return nullptr;
  }
}

const EVP_CIPHER* ToAesCbcCipher(size_t keyLen) noexcept {
  switch (keyLen) {
    case 16: return EVP_aes_128_cbc();
    case 24: return EVP_aes_192_cbc();
    case 32: return EVP_aes_256_cbc();
    default: return nullptr;
  }
}

const EVP_CIPHER* ToAesCtrCipher(size_t keyLen) noexcept {
  switch (keyLen) {
    case 16: return EVP_aes_128_ctr();
    case 24: return EVP_aes_192_ctr();
    case 32: return EVP_aes_256_ctr();
    default: return nullptr;
  }
}

struct EvpCipherCtxDeleter {
  void operator()(EVP_CIPHER_CTX* p) const noexcept { EVP_CIPHER_CTX_free(p); }
};
using UniqueCipherCtx = std::unique_ptr<EVP_CIPHER_CTX, EvpCipherCtxDeleter>;

}  // namespace

std::vector<uint8_t> Digest(HashAlgorithm alg, const uint8_t* data, size_t size) {
  const EVP_MD* md = ToEvpMd(alg);
  std::vector<uint8_t> out(static_cast<size_t>(EVP_MD_size(md)));
  unsigned int outLen = 0;
  static const uint8_t kEmpty = 0;
  const uint8_t* ptr = (data && size > 0) ? data : &kEmpty;
  if (EVP_Digest(ptr, size, out.data(), &outLen, md, nullptr) != 1) {
    return {};
  }
  out.resize(outLen);
  return out;
}

std::vector<uint8_t> Digest(HashAlgorithm alg, std::string_view data) {
  return Digest(alg, reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

std::vector<uint8_t> HmacSign(HashAlgorithm alg,
                              const std::vector<uint8_t>& key,
                              const uint8_t* data, size_t size) {
  const EVP_MD* md = ToEvpMd(alg);
  std::vector<uint8_t> out(EVP_MAX_MD_SIZE);
  unsigned int outLen = 0;
  static const uint8_t kEmpty = 0;
  const uint8_t* keyPtr = key.empty() ? &kEmpty : key.data();
  const uint8_t* dataPtr = (data && size > 0) ? data : &kEmpty;
  if (!HMAC(md, keyPtr, static_cast<int>(key.size()), dataPtr, size,
            out.data(), &outLen)) {
    return {};
  }
  out.resize(outLen);
  return out;
}

std::vector<uint8_t> HmacSign(HashAlgorithm alg,
                              const std::vector<uint8_t>& key,
                              std::string_view data) {
  return HmacSign(alg, key, reinterpret_cast<const uint8_t*>(data.data()),
                  data.size());
}

bool HmacVerify(HashAlgorithm alg,
                const std::vector<uint8_t>& key,
                std::string_view data,
                const std::vector<uint8_t>& expectedMac) {
  auto computed = HmacSign(alg, key, data);
  return ConstantTimeEqual(computed, expectedMac);
}

std::optional<AesGcmResult> AesGcmEncrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& plaintext,
    const std::vector<uint8_t>& aad,
    size_t tagLen) {
  const EVP_CIPHER* cipher = ToAesGcmCipher(key.size());
  if (!cipher || iv.empty() || tagLen < 4 || tagLen > 16) {
    return std::nullopt;
  }

  UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
  if (!ctx) return std::nullopt;

  if (EVP_EncryptInit_ex(ctx.get(), cipher, nullptr, nullptr, nullptr) != 1) {
    return std::nullopt;
  }
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN,
                          static_cast<int>(iv.size()), nullptr) != 1) {
    return std::nullopt;
  }
  if (EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv.data()) != 1) {
    return std::nullopt;
  }

  int len = 0;
  if (!aad.empty()) {
    if (EVP_EncryptUpdate(ctx.get(), nullptr, &len, aad.data(),
                          static_cast<int>(aad.size())) != 1) {
      return std::nullopt;
    }
  }

  AesGcmResult res;
  res.ciphertext.resize(plaintext.size());
  int totalLen = 0;
  if (!plaintext.empty()) {
    if (EVP_EncryptUpdate(ctx.get(), res.ciphertext.data(), &len,
                          plaintext.data(), static_cast<int>(plaintext.size())) != 1) {
      return std::nullopt;
    }
    totalLen += len;
  }
  if (EVP_EncryptFinal_ex(ctx.get(), res.ciphertext.data() + totalLen, &len) != 1) {
    return std::nullopt;
  }
  totalLen += len;
  res.ciphertext.resize(static_cast<size_t>(totalLen));

  res.tag.resize(tagLen);
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG,
                          static_cast<int>(tagLen), res.tag.data()) != 1) {
    return std::nullopt;
  }
  return res;
}

std::optional<std::vector<uint8_t>> AesGcmDecrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& ciphertext,
    const std::vector<uint8_t>& tag,
    const std::vector<uint8_t>& aad) {
  const EVP_CIPHER* cipher = ToAesGcmCipher(key.size());
  if (!cipher || iv.empty() || tag.size() < 4 || tag.size() > 16) {
    return std::nullopt;
  }

  UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
  if (!ctx) return std::nullopt;

  if (EVP_DecryptInit_ex(ctx.get(), cipher, nullptr, nullptr, nullptr) != 1) {
    return std::nullopt;
  }
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN,
                          static_cast<int>(iv.size()), nullptr) != 1) {
    return std::nullopt;
  }
  if (EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), iv.data()) != 1) {
    return std::nullopt;
  }

  int len = 0;
  if (!aad.empty()) {
    if (EVP_DecryptUpdate(ctx.get(), nullptr, &len, aad.data(),
                          static_cast<int>(aad.size())) != 1) {
      return std::nullopt;
    }
  }

  std::vector<uint8_t> out(ciphertext.size());
  int totalLen = 0;
  if (!ciphertext.empty()) {
    if (EVP_DecryptUpdate(ctx.get(), out.data(), &len, ciphertext.data(),
                          static_cast<int>(ciphertext.size())) != 1) {
      return std::nullopt;
    }
    totalLen += len;
  }

  std::vector<uint8_t> tagCopy = tag;
  if (EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG,
                          static_cast<int>(tagCopy.size()), tagCopy.data()) != 1) {
    return std::nullopt;
  }

  // При подмене шифртекста, AAD или тега EVP_DecryptFinal_ex возвращает <= 0!
  if (EVP_DecryptFinal_ex(ctx.get(), out.data() + totalLen, &len) <= 0) {
    return std::nullopt;
  }
  totalLen += len;
  out.resize(static_cast<size_t>(totalLen));
  return out;
}

std::optional<std::vector<uint8_t>> AesCbcEncrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& plaintext) {
  const EVP_CIPHER* cipher = ToAesCbcCipher(key.size());
  if (!cipher || iv.size() != 16) return std::nullopt;

  UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
  if (!ctx) return std::nullopt;
  if (EVP_EncryptInit_ex(ctx.get(), cipher, nullptr, key.data(), iv.data()) != 1) {
    return std::nullopt;
  }

  std::vector<uint8_t> out(plaintext.size() + 16);
  int len = 0;
  int total = 0;
  if (!plaintext.empty()) {
    if (EVP_EncryptUpdate(ctx.get(), out.data(), &len, plaintext.data(),
                          static_cast<int>(plaintext.size())) != 1) {
      return std::nullopt;
    }
    total += len;
  }
  if (EVP_EncryptFinal_ex(ctx.get(), out.data() + total, &len) != 1) {
    return std::nullopt;
  }
  total += len;
  out.resize(static_cast<size_t>(total));
  return out;
}

std::optional<std::vector<uint8_t>> AesCbcDecrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& ciphertext) {
  const EVP_CIPHER* cipher = ToAesCbcCipher(key.size());
  if (!cipher || iv.size() != 16 || ciphertext.empty() ||
      (ciphertext.size() % 16) != 0) {
    return std::nullopt;
  }

  UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
  if (!ctx) return std::nullopt;
  if (EVP_DecryptInit_ex(ctx.get(), cipher, nullptr, key.data(), iv.data()) != 1) {
    return std::nullopt;
  }

  std::vector<uint8_t> out(ciphertext.size() + 16);
  int len = 0;
  int total = 0;
  if (EVP_DecryptUpdate(ctx.get(), out.data(), &len, ciphertext.data(),
                        static_cast<int>(ciphertext.size())) != 1) {
    return std::nullopt;
  }
  total += len;
  if (EVP_DecryptFinal_ex(ctx.get(), out.data() + total, &len) != 1) {
    return std::nullopt;
  }
  total += len;
  out.resize(static_cast<size_t>(total));
  return out;
}

std::optional<std::vector<uint8_t>> AesCtrCrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& counter,
    const std::vector<uint8_t>& input) {
  const EVP_CIPHER* cipher = ToAesCtrCipher(key.size());
  if (!cipher || counter.size() != 16) return std::nullopt;

  UniqueCipherCtx ctx(EVP_CIPHER_CTX_new());
  if (!ctx) return std::nullopt;
  if (EVP_EncryptInit_ex(ctx.get(), cipher, nullptr, key.data(), counter.data()) != 1) {
    return std::nullopt;
  }

  std::vector<uint8_t> out(input.size());
  int len = 0;
  int total = 0;
  if (!input.empty()) {
    if (EVP_EncryptUpdate(ctx.get(), out.data(), &len, input.data(),
                          static_cast<int>(input.size())) != 1) {
      return std::nullopt;
    }
    total += len;
  }
  if (EVP_EncryptFinal_ex(ctx.get(), out.data() + total, &len) != 1) {
    return std::nullopt;
  }
  total += len;
  out.resize(static_cast<size_t>(total));
  return out;
}

std::optional<std::vector<uint8_t>> DerivePbkdf2(
    HashAlgorithm alg,
    std::string_view password,
    const std::vector<uint8_t>& salt,
    uint32_t iterations,
    size_t outputBytes) {
  if (iterations == 0 || outputBytes == 0) return std::nullopt;
  std::vector<uint8_t> out(outputBytes);
  static const uint8_t kEmpty = 0;
  const uint8_t* saltPtr = salt.empty() ? &kEmpty : salt.data();
  if (PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                        saltPtr, static_cast<int>(salt.size()),
                        static_cast<int>(iterations), ToEvpMd(alg),
                        static_cast<int>(outputBytes), out.data()) != 1) {
    return std::nullopt;
  }
  return out;
}

std::optional<std::vector<uint8_t>> DeriveHkdf(
    HashAlgorithm alg,
    const std::vector<uint8_t>& ikm,
    const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& info,
    size_t outputBytes) {
  const size_t hashLen = static_cast<size_t>(EVP_MD_size(ToEvpMd(alg)));
  if (outputBytes == 0 || outputBytes > 255 * hashLen) return std::nullopt;

  // RFC 5869 §2.2: HKDF-Extract(salt, IKM) -> PRK
  std::vector<uint8_t> effectiveSalt =
      salt.empty() ? std::vector<uint8_t>(hashLen, 0) : salt;
  auto prk = HmacSign(alg, effectiveSalt, ikm.data(), ikm.size());
  if (prk.empty()) return std::nullopt;

  // RFC 5869 §2.3: HKDF-Expand(PRK, info, L) -> OKM
  std::vector<uint8_t> okm;
  okm.reserve(outputBytes);
  std::vector<uint8_t> prevT;
  size_t n = (outputBytes + hashLen - 1) / hashLen;
  for (size_t i = 1; i <= n; ++i) {
    std::vector<uint8_t> buf;
    buf.reserve(prevT.size() + info.size() + 1);
    buf.insert(buf.end(), prevT.begin(), prevT.end());
    buf.insert(buf.end(), info.begin(), info.end());
    buf.push_back(static_cast<uint8_t>(i));
    prevT = HmacSign(alg, prk, buf.data(), buf.size());
    if (prevT.empty()) return std::nullopt;
    size_t take = std::min(prevT.size(), outputBytes - okm.size());
    okm.insert(okm.end(), prevT.begin(), prevT.begin() + static_cast<ptrdiff_t>(take));
  }
  return okm;
}

bool FillRandomBytes(uint8_t* out, size_t len) {
  if (len == 0) return true;
  if (!out) return false;
  return RAND_bytes(out, static_cast<int>(len)) == 1;
}

std::vector<uint8_t> RandomBytes(size_t len) {
  std::vector<uint8_t> buf(len, 0);
  if (!FillRandomBytes(buf.data(), len)) {
    return {};
  }
  return buf;
}

std::string RandomUuidV4() {
  uint8_t b[16]{};
  FillRandomBytes(b, 16);
  // RFC 4122 §4.4: версия 4 (0100xxxx) и вариант RFC 4122 (10xxxxxx)
  b[6] = static_cast<uint8_t>((b[6] & 0x0F) | 0x40);
  b[8] = static_cast<uint8_t>((b[8] & 0x3F) | 0x80);

  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) out.push_back('-');
    out.push_back(kHex[(b[i] >> 4) & 0xF]);
    out.push_back(kHex[b[i] & 0xF]);
  }
  return out;
}

bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) noexcept {
  if (len == 0) return true;
  if (!a || !b) return false;
  return CRYPTO_memcmp(a, b, len) == 0;
}

bool ConstantTimeEqual(const std::vector<uint8_t>& a,
                       const std::vector<uint8_t>& b) noexcept {
  if (a.size() != b.size()) return false;
  return ConstantTimeEqual(a.data(), b.data(), a.size());
}

std::string Base64Encode(const uint8_t* data, size_t len) {
  static constexpr char kTbl[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((len + 2) / 3) * 4);
  for (size_t i = 0; i < len; i += 3) {
    uint32_t v = static_cast<uint32_t>(data[i]) << 16;
    if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
    if (i + 2 < len) v |= static_cast<uint32_t>(data[i + 2]);
    out.push_back(kTbl[(v >> 18) & 0x3F]);
    out.push_back(kTbl[(v >> 12) & 0x3F]);
    out.push_back((i + 1 < len) ? kTbl[(v >> 6) & 0x3F] : '=');
    out.push_back((i + 2 < len) ? kTbl[v & 0x3F] : '=');
  }
  return out;
}

std::string Base64Encode(const std::vector<uint8_t>& data) {
  return Base64Encode(data.data(), data.size());
}

std::optional<std::vector<uint8_t>> Base64Decode(std::string_view b64) {
  auto val = [](unsigned char c) -> int {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
  };
  std::vector<uint8_t> out;
  out.reserve((b64.size() * 3) / 4);
  uint32_t buf = 0;
  int bits = 0;
  for (unsigned char c : b64) {
    if (std::isspace(c) || c == '=') continue;
    int v = val(c);
    if (v < 0) return std::nullopt;
    buf = (buf << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
    }
  }
  return out;
}

std::string HexEncode(const uint8_t* data, size_t len) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; ++i) {
    out.push_back(kHex[(data[i] >> 4) & 0xF]);
    out.push_back(kHex[data[i] & 0xF]);
  }
  return out;
}

std::string HexEncode(const std::vector<uint8_t>& data) {
  return HexEncode(data.data(), data.size());
}

}  // namespace security::crypto
