/* MPL 2.0 - security/site_security
 *
 * Реализация HstsService (RFC 6797) и шифрованного PasswordManager
 * поверх OpenSSL EVP (PBKDF2-HMAC-SHA256 + AES-256-GCM).
 */
#include "security/site_security.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <sstream>

#include "security/webcrypto.hpp"

namespace security {

namespace {

std::string_view TrimAscii(std::string_view s) noexcept {
  while (!s.empty() &&
         (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
    s.remove_prefix(1);
  }
  while (!s.empty() &&
         (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
    s.remove_suffix(1);
  }
  return s;
}

std::string ToLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::string EscapeJsonStr(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) out.push_back(' ');
        else out.push_back(static_cast<char>(c));
        break;
    }
  }
  return out;
}

void SkipWs(std::string_view s, size_t& i) {
  while (i < s.size() &&
         (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
    ++i;
  }
}

bool ReadJsonString(std::string_view s, size_t& i, std::string& out) {
  SkipWs(s, i);
  if (i >= s.size() || s[i] != '"') return false;
  ++i;
  out.clear();
  while (i < s.size()) {
    char c = s[i++];
    if (c == '"') return true;
    if (c == '\\' && i < s.size()) {
      char e = s[i++];
      switch (e) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(e); break;
      }
    } else {
      out.push_back(c);
    }
  }
  return false;
}

bool ReadJsonInt64(std::string_view s, size_t& i, int64_t& out) {
  SkipWs(s, i);
  if (i >= s.size()) return false;
  size_t start = i;
  if (s[i] == '-') ++i;
  if (i >= s.size() || !std::isdigit(static_cast<unsigned char>(s[i]))) return false;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) ++i;
  std::string tmp(s.substr(start, i - start));
  out = std::strtoll(tmp.c_str(), nullptr, 10);
  return true;
}

void SkipJsonVal(std::string_view s, size_t& i) {
  SkipWs(s, i);
  if (i >= s.size()) return;
  if (s[i] == '"') {
    std::string dummy;
    ReadJsonString(s, i, dummy);
    return;
  }
  if (s[i] == '{' || s[i] == '[') {
    char open = s[i++];
    char close = (open == '{') ? '}' : ']';
    int depth = 1;
    while (i < s.size() && depth > 0) {
      if (s[i] == '"') {
        std::string dummy;
        ReadJsonString(s, i, dummy);
        continue;
      }
      if (s[i] == open) ++depth;
      else if (s[i] == close) --depth;
      ++i;
    }
    return;
  }
  while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') ++i;
}

}  // namespace

//-----------------------------------------------------------------------------
// HstsService
//-----------------------------------------------------------------------------

HstsService::HstsService(bool enablePreload) : mPreloadEnabled(enablePreload) {
  // Встроенный HSTS Preload-список критичных доменов (аналог nsSTSPreloadList.inc)
  static constexpr const char* kPreloadedDomains[] = {
      "mozilla.org",
      "addons.mozilla.org",
      "bugzilla.mozilla.org",
      "developer.mozilla.org",
      "github.com",
      "accounts.google.com",
      "bank.example.hsts",
  };
  for (const char* dom : kPreloadedDomains) {
    HstsEntry e;
    e.host = dom;
    e.expirySec = 0;  // preload не истекает по времени
    e.includeSubDomains = true;
    e.preloaded = true;
    mPreloadEntries[e.host] = std::move(e);
  }
}

std::string HstsService::NormalizeHost(std::string_view host) {
  std::string h = ToLowerAscii(TrimAscii(host));
  while (!h.empty() && h.back() == '.') h.pop_back();
  return h;
}

bool HstsService::IsIpAddress(std::string_view host) noexcept {
  if (host.empty()) return false;
  if (host.front() == '[' || host.find(':') != std::string_view::npos) {
    return true;  // IPv6
  }
  int dots = 0;
  for (unsigned char c : host) {
    if (c == '.') ++dots;
    else if (!std::isdigit(c)) return false;
  }
  return dots == 3;
}

bool HstsService::processHeader(std::string_view host,
                                std::string_view headerValue, int64_t nowSec) {
  std::string norm = NormalizeHost(host);
  if (norm.empty() || IsIpAddress(norm)) return false;

  bool hasMaxAge = false;
  int64_t maxAge = -1;
  bool includeSub = false;

  size_t pos = 0;
  while (pos < headerValue.size()) {
    size_t semi = headerValue.find(';', pos);
    std::string_view dir = TrimAscii(
        semi == std::string_view::npos ? headerValue.substr(pos)
                                       : headerValue.substr(pos, semi - pos));
    pos = (semi == std::string_view::npos) ? headerValue.size() : semi + 1;
    if (dir.empty()) continue;

    size_t eq = dir.find('=');
    std::string name = ToLowerAscii(TrimAscii(
        eq == std::string_view::npos ? dir : dir.substr(0, eq)));
    std::string_view val =
        (eq == std::string_view::npos) ? std::string_view{} : TrimAscii(dir.substr(eq + 1));

    if (name == "max-age") {
      if (hasMaxAge) return false;  // RFC 6797 §6.1: дублирование директивы запрещено
      if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
        val = val.substr(1, val.size() - 2);
      }
      if (val.empty()) return false;
      for (unsigned char c : val) {
        if (!std::isdigit(c)) return false;
      }
      std::string vs(val);
      maxAge = std::strtoll(vs.c_str(), nullptr, 10);
      hasMaxAge = true;
    } else if (name == "includesubdomains") {
      if (eq != std::string_view::npos) return false;
      includeSub = true;
    } else if (name == "preload") {
      if (eq != std::string_view::npos) return false;
    }
  }

  if (!hasMaxAge || maxAge < 0) return false;
  if (maxAge == 0) {
    mDynamicEntries.erase(norm);
    return true;
  }

  setHost(norm, maxAge, includeSub, nowSec);
  return true;
}

void HstsService::setHost(std::string_view host, int64_t maxAgeSec,
                          bool includeSubDomains, int64_t nowSec) {
  std::string norm = NormalizeHost(host);
  if (norm.empty() || IsIpAddress(norm)) return;
  if (maxAgeSec <= 0) {
    mDynamicEntries.erase(norm);
    return;
  }
  HstsEntry e;
  e.host = norm;
  // Защита от знакового переполнения при сложении nowSec + maxAgeSec
  constexpr int64_t kMaxI64 = std::numeric_limits<int64_t>::max();
  constexpr int64_t kMinI64 = std::numeric_limits<int64_t>::min();
  if (nowSec > 0 && maxAgeSec > kMaxI64 - nowSec) {
    e.expirySec = kMaxI64;
  } else if (nowSec < 0 && maxAgeSec < kMinI64 - nowSec) {
    e.expirySec = kMinI64;
  } else {
    e.expirySec = nowSec + maxAgeSec;
  }
  e.includeSubDomains = includeSubDomains;
  e.preloaded = false;
  mDynamicEntries[norm] = std::move(e);
}

bool HstsService::removeHost(std::string_view host) {
  return mDynamicEntries.erase(NormalizeHost(host)) > 0;
}

bool HstsService::isSecureHost(std::string_view host, int64_t nowSec) const {
  std::string norm = NormalizeHost(host);
  if (norm.empty() || IsIpAddress(norm)) return false;

  // Проверяем сам хост и всех его супердоменов (для includeSubDomains)
  std::string cur = norm;
  bool isSubdomain = false;
  while (!cur.empty()) {
    if (auto it = mDynamicEntries.find(cur); it != mDynamicEntries.end()) {
      if (it->second.expirySec > nowSec &&
          (!isSubdomain || it->second.includeSubDomains)) {
        return true;
      }
    }
    if (mPreloadEnabled) {
      if (auto pit = mPreloadEntries.find(cur); pit != mPreloadEntries.end()) {
        if (!isSubdomain || pit->second.includeSubDomains) {
          return true;
        }
      }
    }
    auto dot = cur.find('.');
    if (dot == std::string::npos) break;
    cur.erase(0, dot + 1);
    isSubdomain = true;
  }
  return false;
}

std::string HstsService::upgradeUrlIfNeeded(std::string_view url,
                                            int64_t nowSec) const {
  if (url.size() < 8) return std::string(url);
  if (ToLowerAscii(url.substr(0, 7)) != "http://") {
    return std::string(url);
  }
  size_t authStart = 7;
  size_t authEnd = url.find_first_of("/?#", authStart);
  std::string_view authority =
      (authEnd == std::string_view::npos)
          ? url.substr(authStart)
          : url.substr(authStart, authEnd - authStart);
  // Отбрасываем userinfo@
  if (auto at = authority.rfind('@'); at != std::string_view::npos) {
    authority.remove_prefix(at + 1);
  }
  std::string_view hostPort = authority;
  std::string_view host = hostPort;
  std::string_view port;
  if (!hostPort.empty() && hostPort.front() != '[') {
    if (auto colon = hostPort.rfind(':'); colon != std::string_view::npos) {
      host = hostPort.substr(0, colon);
      port = hostPort.substr(colon + 1);
    }
  }
  if (!isSecureHost(host, nowSec)) return std::string(url);

  // По RFC 6797 §8.3: http://host:80/p -> https://host/p (порт 80 убирается)
  std::string out = "https://";
  out.append(host);
  if (!port.empty() && port != "80") {
    out.push_back(':');
    out.append(port);
  }
  if (authEnd != std::string_view::npos) {
    out.append(url.substr(authEnd));
  }
  return out;
}

std::string HstsService::serializeState(int64_t nowSec) const {
  std::ostringstream oss;
  for (const auto& [host, e] : mDynamicEntries) {
    if (e.expirySec <= nowSec) continue;
    oss << host << ":HSTS\t" << e.expirySec << "\t"
        << (e.includeSubDomains ? "1" : "0") << "\n";
  }
  return oss.str();
}

size_t HstsService::deserializeState(std::string_view data, int64_t nowSec) {
  size_t loaded = 0;
  size_t pos = 0;
  while (pos < data.size()) {
    size_t nl = data.find('\n', pos);
    std::string_view line = TrimAscii(
        nl == std::string_view::npos ? data.substr(pos)
                                     : data.substr(pos, nl - pos));
    pos = (nl == std::string_view::npos) ? data.size() : nl + 1;
    if (line.empty() || line.front() == '#') continue;

    size_t t1 = line.find('\t');
    if (t1 == std::string_view::npos) continue;
    size_t t2 = line.find('\t', t1 + 1);
    if (t2 == std::string_view::npos) continue;

    std::string_view key = line.substr(0, t1);
    constexpr std::string_view kSuffix = ":HSTS";
    if (key.size() <= kSuffix.size() ||
        key.substr(key.size() - kSuffix.size()) != kSuffix) {
      continue;
    }
    std::string host = NormalizeHost(key.substr(0, key.size() - kSuffix.size()));
    if (host.empty() || IsIpAddress(host)) continue;

    int64_t expiry = std::strtoll(std::string(line.substr(t1 + 1, t2 - t1 - 1)).c_str(),
                                  nullptr, 10);
    if (expiry <= nowSec) continue;
    bool incSub = (line.substr(t2 + 1) == "1");

    HstsEntry e;
    e.host = host;
    e.expirySec = expiry;
    e.includeSubDomains = incSub;
    e.preloaded = false;
    mDynamicEntries[host] = std::move(e);
    ++loaded;
  }
  return loaded;
}

//-----------------------------------------------------------------------------
// PasswordManager
//-----------------------------------------------------------------------------

uint64_t PasswordManager::addLogin(LoginEntry entry) {
  if (entry.id == 0) entry.id = mNextId++;
  else if (entry.id >= mNextId &&
           entry.id < std::numeric_limits<uint64_t>::max()) {
    mNextId = entry.id + 1;
  }
  if (entry.createdAtSec == 0) {
    entry.createdAtSec = static_cast<int64_t>(std::time(nullptr));
  }
  if (entry.formActionOrigin.empty()) entry.formActionOrigin = entry.origin;

  // Обновляем существующую запись для того же (origin, username)
  for (auto& ex : mLogins) {
    if (ex.origin == entry.origin && ex.username == entry.username) {
      ex.password = entry.password;
      ex.formActionOrigin = entry.formActionOrigin;
      ex.lastUsedAtSec = static_cast<int64_t>(std::time(nullptr));
      ++ex.timesUsed;
      return ex.id;
    }
  }
  uint64_t id = entry.id;
  mLogins.push_back(std::move(entry));
  return id;
}

bool PasswordManager::updatePassword(uint64_t id, std::string newPassword,
                                     int64_t nowSec) {
  for (auto& e : mLogins) {
    if (e.id == id) {
      e.password = std::move(newPassword);
      e.lastUsedAtSec = nowSec > 0 ? nowSec : static_cast<int64_t>(std::time(nullptr));
      return true;
    }
  }
  return false;
}

bool PasswordManager::removeLogin(uint64_t id) {
  auto before = mLogins.size();
  mLogins.erase(
      std::remove_if(mLogins.begin(), mLogins.end(),
                     [id](const LoginEntry& e) { return e.id == id; }),
      mLogins.end());
  return mLogins.size() != before;
}

std::vector<LoginEntry> PasswordManager::findLoginsForOrigin(
    std::string_view origin) const {
  std::string norm = ToLowerAscii(origin);
  std::vector<LoginEntry> out;
  for (const auto& e : mLogins) {
    if (ToLowerAscii(e.origin) == norm) out.push_back(e);
  }
  return out;
}

std::optional<std::string> PasswordManager::exportEncryptedJson(
    std::string_view primaryPassword, uint32_t pbkdf2Iterations) const {
  if (pbkdf2Iterations < 1000) pbkdf2Iterations = 1000;
  std::vector<uint8_t> salt = crypto::RandomBytes(16);
  auto key = crypto::DerivePbkdf2(crypto::HashAlgorithm::Sha256, primaryPassword,
                                  salt, pbkdf2Iterations, 32);
  if (!key) return std::nullopt;

  std::ostringstream oss;
  oss << "{\"version\":1,\"kdf\":\"PBKDF2-HMAC-SHA256\""
      << ",\"iterations\":" << pbkdf2Iterations
      << ",\"salt\":\"" << crypto::Base64Encode(salt) << "\""
      << ",\"logins\":[";

  for (size_t i = 0; i < mLogins.size(); ++i) {
    const auto& e = mLogins[i];
    std::vector<uint8_t> iv = crypto::RandomBytes(12);
    std::string aadStr = e.origin + "|" + e.username;
    std::vector<uint8_t> aad(aadStr.begin(), aadStr.end());
    std::vector<uint8_t> pt(e.password.begin(), e.password.end());
    auto enc = crypto::AesGcmEncrypt(*key, iv, pt, aad, 16);
    if (!enc) return std::nullopt;

    if (i > 0) oss << ",";
    oss << "{\"id\":" << e.id
        << ",\"origin\":\"" << EscapeJsonStr(e.origin) << "\""
        << ",\"formActionOrigin\":\"" << EscapeJsonStr(e.formActionOrigin) << "\""
        << ",\"usernameField\":\"" << EscapeJsonStr(e.usernameField) << "\""
        << ",\"passwordField\":\"" << EscapeJsonStr(e.passwordField) << "\""
        << ",\"username\":\"" << EscapeJsonStr(e.username) << "\""
        << ",\"iv\":\"" << crypto::Base64Encode(iv) << "\""
        << ",\"ciphertext\":\"" << crypto::Base64Encode(enc->ciphertext) << "\""
        << ",\"tag\":\"" << crypto::Base64Encode(enc->tag) << "\""
        << ",\"createdAtSec\":" << e.createdAtSec
        << ",\"lastUsedAtSec\":" << e.lastUsedAtSec
        << ",\"timesUsed\":" << e.timesUsed << "}";
  }
  oss << "]}";
  return oss.str();
}

bool PasswordManager::importEncryptedJson(std::string_view json,
                                          std::string_view primaryPassword) {
  auto findTopInt = [&](std::string_view key, int64_t& out) -> bool {
    std::string needle = "\"" + std::string(key) + "\"";
    auto p = json.find(needle);
    if (p == std::string_view::npos) return false;
    size_t i = json.find(':', p + needle.size());
    if (i == std::string_view::npos) return false;
    ++i;
    return ReadJsonInt64(json, i, out);
  };
  auto findTopStr = [&](std::string_view key, std::string& out) -> bool {
    std::string needle = "\"" + std::string(key) + "\"";
    auto p = json.find(needle);
    if (p == std::string_view::npos) return false;
    size_t i = json.find(':', p + needle.size());
    if (i == std::string_view::npos) return false;
    ++i;
    return ReadJsonString(json, i, out);
  };

  int64_t iterations = 0;
  std::string saltB64;
  if (!findTopInt("iterations", iterations) || iterations < 1000 ||
      iterations > 10000000 || !findTopStr("salt", saltB64)) {
    return false;
  }
  auto salt = crypto::Base64Decode(saltB64);
  if (!salt || salt->empty()) return false;

  auto key = crypto::DerivePbkdf2(crypto::HashAlgorithm::Sha256, primaryPassword,
                                  *salt, static_cast<uint32_t>(iterations), 32);
  if (!key) return false;

  auto lp = json.find("\"logins\"");
  if (lp == std::string_view::npos) return false;
  size_t i = json.find('[', lp);
  if (i == std::string_view::npos) return false;
  ++i;

  std::vector<LoginEntry> decoded;
  uint64_t maxId = 0;

  while (i < json.size()) {
    SkipWs(json, i);
    if (i >= json.size() || json[i] == ']') break;
    if (json[i] == ',') {
      ++i;
      continue;
    }
    if (json[i] != '{') return false;
    ++i;

    LoginEntry e;
    std::string ivB64, ctB64, tagB64;
    while (i < json.size()) {
      SkipWs(json, i);
      if (i >= json.size() || json[i] == '}') {
        if (i < json.size()) ++i;
        break;
      }
      if (json[i] == ',') {
        ++i;
        continue;
      }
      std::string k;
      if (!ReadJsonString(json, i, k)) return false;
      SkipWs(json, i);
      if (i >= json.size() || json[i] != ':') return false;
      ++i;

      int64_t ivVal = 0;
      if (k == "id" && ReadJsonInt64(json, i, ivVal)) e.id = static_cast<uint64_t>(std::max<int64_t>(0, ivVal));
      else if (k == "origin") ReadJsonString(json, i, e.origin);
      else if (k == "formActionOrigin") ReadJsonString(json, i, e.formActionOrigin);
      else if (k == "usernameField") ReadJsonString(json, i, e.usernameField);
      else if (k == "passwordField") ReadJsonString(json, i, e.passwordField);
      else if (k == "username") ReadJsonString(json, i, e.username);
      else if (k == "iv") ReadJsonString(json, i, ivB64);
      else if (k == "ciphertext") ReadJsonString(json, i, ctB64);
      else if (k == "tag") ReadJsonString(json, i, tagB64);
      else if (k == "createdAtSec" && ReadJsonInt64(json, i, ivVal)) e.createdAtSec = ivVal;
      else if (k == "lastUsedAtSec" && ReadJsonInt64(json, i, ivVal)) e.lastUsedAtSec = ivVal;
      else if (k == "timesUsed" && ReadJsonInt64(json, i, ivVal)) e.timesUsed = static_cast<uint32_t>(std::max<int64_t>(0, ivVal));
      else SkipJsonVal(json, i);
    }

    auto iv = crypto::Base64Decode(ivB64);
    auto ct = crypto::Base64Decode(ctB64);
    auto tag = crypto::Base64Decode(tagB64);
    if (!iv || !ct || !tag) return false;

    std::string aadStr = e.origin + "|" + e.username;
    std::vector<uint8_t> aad(aadStr.begin(), aadStr.end());
    auto pt = crypto::AesGcmDecrypt(*key, *iv, *ct, *tag, aad);
    if (!pt) return false;  // Неверный мастер-пароль или подмена данных!

    e.password.assign(reinterpret_cast<const char*>(pt->data()), pt->size());
    if (e.id > maxId) maxId = e.id;
    decoded.push_back(std::move(e));
  }

  mLogins = std::move(decoded);
  if (maxId < std::numeric_limits<uint64_t>::max()) {
    mNextId = std::max<uint64_t>(mNextId, maxId + 1);
  }
  return true;
}

}  // namespace security
