/* MPL 2.0 - security/webcrypto
 *
 * Реализация криптографического движка WebCrypto API поверх OpenSSL EVP
 * (аналог dom/crypto/WebCryptoTask.cpp в Mozilla Firefox):
 *   - Хеширование: SHA-1, SHA-256, SHA-384, SHA-512
 *   - Подпись и проверка: HMAC-SHA256 / SHA384 / SHA512 (constant-time)
 *   - Симметричное шифрование: AES-GCM (128/192/256 + AAD + тег),
 *     AES-CBC (PKCS#7), AES-CTR
 *   - Вывод ключей: PBKDF2-HMAC, HKDF (RFC 5869 Extract + Expand)
 *   - Криптостойкий генератор (CSPRNG): getRandomValues, randomUUID (RFC 4122 v4)
 *   - Утилиты кодирования: Base64, Hex, constant-time compare
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace security::crypto {

enum class HashAlgorithm : uint8_t {
  Sha1 = 0,
  Sha256,
  Sha384,
  Sha512,
};

struct AesGcmResult {
  std::vector<uint8_t> ciphertext;  // зашифрованные данные
  std::vector<uint8_t> tag;         // 16-байтный тег аутентификации (или tagLen байт)
};

// Вычисление криптографического хеша (SHA-1/256/384/512).
std::vector<uint8_t> Digest(HashAlgorithm alg, const uint8_t* data, size_t size);
std::vector<uint8_t> Digest(HashAlgorithm alg, std::string_view data);

// Вычисление и constant-time проверка HMAC.
std::vector<uint8_t> HmacSign(HashAlgorithm alg,
                              const std::vector<uint8_t>& key,
                              const uint8_t* data, size_t size);
std::vector<uint8_t> HmacSign(HashAlgorithm alg,
                              const std::vector<uint8_t>& key,
                              std::string_view data);
bool HmacVerify(HashAlgorithm alg,
                const std::vector<uint8_t>& key,
                std::string_view data,
                const std::vector<uint8_t>& expectedMac);

// AES-GCM (размер ключа 16/24/32 байта, обычно IV 12 байт, tagLen 12..16 байт).
std::optional<AesGcmResult> AesGcmEncrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& plaintext,
    const std::vector<uint8_t>& aad = {},
    size_t tagLen = 16);

std::optional<std::vector<uint8_t>> AesGcmDecrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& ciphertext,
    const std::vector<uint8_t>& tag,
    const std::vector<uint8_t>& aad = {});

// AES-CBC (с автоматическим PKCS#7 padding, IV = 16 байт).
std::optional<std::vector<uint8_t>> AesCbcEncrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& plaintext);

std::optional<std::vector<uint8_t>> AesCbcDecrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& iv,
    const std::vector<uint8_t>& ciphertext);

// AES-CTR (IV/счётчик = 16 байт).
std::optional<std::vector<uint8_t>> AesCtrCrypt(
    const std::vector<uint8_t>& key,
    const std::vector<uint8_t>& counter,
    const std::vector<uint8_t>& input);

// Вывод ключа PBKDF2-HMAC (RFC 2898 / WebCrypto deriveBits).
std::optional<std::vector<uint8_t>> DerivePbkdf2(
    HashAlgorithm alg,
    std::string_view password,
    const std::vector<uint8_t>& salt,
    uint32_t iterations,
    size_t outputBytes);

// Вывод ключа HKDF (RFC 5869: HKDF-Extract + HKDF-Expand).
std::optional<std::vector<uint8_t>> DeriveHkdf(
    HashAlgorithm alg,
    const std::vector<uint8_t>& ikm,
    const std::vector<uint8_t>& salt,
    const std::vector<uint8_t>& info,
    size_t outputBytes);

// Криптостойкая генерация случайных байтов и UUID v4 (RFC 4122).
bool FillRandomBytes(uint8_t* out, size_t len);
std::vector<uint8_t> RandomBytes(size_t len);
std::string RandomUuidV4();

// Сравнение буферов за постоянное время (защита от атак по времени).
bool ConstantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) noexcept;
bool ConstantTimeEqual(const std::vector<uint8_t>& a,
                       const std::vector<uint8_t>& b) noexcept;

// Кодирование Base64 (RFC 4648) и Hex.
std::string Base64Encode(const uint8_t* data, size_t len);
std::string Base64Encode(const std::vector<uint8_t>& data);
std::optional<std::vector<uint8_t>> Base64Decode(std::string_view b64);
std::string HexEncode(const uint8_t* data, size_t len);
std::string HexEncode(const std::vector<uint8_t>& data);

}  // namespace security::crypto
