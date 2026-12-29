/* MPL 2.0 - network/url
 *
 * Перевод netwerk/base/nsStandardURL.h и RFC 3986 / WHATWG URL Standard.
 * Реализует разбор, канонизацию, относительное разрешение, компонентный доступ
 * и разбор data: URL поверх network/url::StdUrlParser, IsValidScheme,
 * IsValidIPv6Addr, CoalesceDirs и network::url::idna.
 */
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "network/url/url_helper.hpp"
#include "network/url/url_parser.hpp"

namespace network::url {

// Возвращает порт по умолчанию для известной специальной схемы или пустой
// optional, если схема не имеет стандартного порта.
std::optional<int32_t> DefaultPortForScheme(std::string_view scheme);

// translation of NormalizeIPv4 из netwerk/base/IPv4Parser.cpp (WHATWG IPv4):
// Разбирает десятичные, восьмеричные (0) и шестнадцатеричные (0x) числа и
// возвращает каноническую точечно-десятичную запись IPv4 вида "127.0.0.1".
bool NormalizeIPv4(std::string_view host, std::string& out);

// Каноническое сжатие IPv6-адреса (RFC 5952), например "2001:db8::1".
// Вход должен быть валидным IPv6-литералом без квадратных скобок.
std::string CanonicalizeIPv6(std::string_view addr);

// Результат разбора data: URL (WHATWG Fetch / RFC 2397).
struct DataUrlResult {
  std::string mediaType;       // например "text/plain" или "image/png"
  std::string charset;         // например "utf-8" или пустая строка
  std::vector<uint8_t> payload;
  bool isBase64 = false;
};

// Разбирает data:[<mediatype>][;base64],<data> с поддержкой MIME-параметров,
// charset и Base64-декодирования. Возвращает false при некорректном формате.
bool ParseDataUrl(std::string_view url, DataUrlResult& out);

// translation of nsStandardURL:
// Полнофункциональное каноническое представление URL с поддержкой:
//   - схем (http, https, ws, wss, ftp, file, а также opaque/неспециальных),
//   - authority (userinfo@host:port),
//   - нормализации IPv4 (octal/hex/decimal), IPv6 (сжатие RFC 5952), IDNA (xn--),
//   - удаления точек пути и CoalesceDirs,
//   - относительного разрешения по RFC 3986 §5.2.
class StandardUrl {
 public:
  StandardUrl() = default;

  // Разбор абсолютного или относительного URL относительно `base`.
  static StandardUrl Parse(std::string_view input,
                           const StandardUrl* base = nullptr);
  static StandardUrl Parse(std::string_view input, std::string_view baseUrl);

  bool IsValid() const { return valid_; }
  bool HasAuthority() const { return has_authority_; }
  bool IsOpaque() const { return has_opaque_path_; }

  const std::string& Spec() const { return spec_; }
  const std::string& Scheme() const { return scheme_; }
  const std::string& Username() const { return username_; }
  const std::string& Password() const { return password_; }
  const std::string& Host() const { return host_; }
  std::string HostPort() const;
  int32_t Port() const { return port_; }
  int32_t EffectivePort() const;

  std::string PathQueryRef() const;
  std::string FilePath() const;
  std::string Directory() const;
  std::string FileName() const;
  std::string FileBaseName() const;
  std::string FileExtension() const;
  const std::string& Query() const { return query_; }
  const std::string& Ref() const { return ref_; }
  std::string Origin() const;

  bool Equals(const StandardUrl& other) const;
  bool EqualsExceptRef(const StandardUrl& other) const;
  bool Equals(std::string_view other) const;
  bool EqualsExceptRef(std::string_view other) const;

  std::string Resolve(std::string_view relative) const;

  bool operator==(const StandardUrl& other) const { return Equals(other); }

 private:
  void RebuildSpec();
  bool ParseComponents(std::string_view input, const StandardUrl* base);

  bool valid_ = false;
  bool has_authority_ = false;
  bool has_password_ = false;
  bool has_query_ = false;
  bool has_ref_ = false;
  bool has_opaque_path_ = false;

  std::string scheme_;
  std::string username_;
  std::string password_;
  std::string host_;
  int32_t port_ = -1;
  std::string path_;
  std::string opaque_path_;
  std::string query_;
  std::string ref_;
  std::string spec_;
};

}  // namespace network::url
