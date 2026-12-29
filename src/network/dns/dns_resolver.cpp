/* MPL 2.0 - network/dns
 *
 * Реализация DNS/DoH wire-кодека RFC 1035/8484, кэша с TTL/LRU,
 * Happy Eyeballs RFC 8305 и системного резолвера.
 */
#include "network/dns/dns_resolver.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

namespace network::dns {

namespace {

uint16_t ReadU16BE(const uint8_t* p) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                               static_cast<uint16_t>(p[1]));
}

uint32_t ReadU32BE(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

void WriteU16BE(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  out.push_back(static_cast<uint8_t>(v & 0xFF));
}

// Декодирование доменного имени RFC 1035 с поддержкой сжатия и защитой от петель.
bool DecodeDomainName(std::span<const uint8_t> packet, size_t& offset,
                      std::string& outName) {
  outName.clear();
  if (offset >= packet.size()) {
    return false;
  }

  size_t cur = offset;
  bool jumped = false;
  size_t endOffset = offset;
  size_t jumps = 0;
  constexpr size_t kMaxJumps = 32;
  constexpr size_t kMaxNameLen = 255;

  // Отслеживаем посещённые смещения указателей, чтобы немедленно пресечь цикл.
  std::vector<size_t> visited;

  while (true) {
    if (cur >= packet.size()) {
      return false;
    }
    uint8_t len = packet[cur];
    if (len == 0) {
      if (!jumped) {
        endOffset = cur + 1;
      }
      break;
    }
    uint8_t tag = static_cast<uint8_t>(len & 0xC0);
    if (tag == 0xC0) {
      // Указатель сжатия (2 байта).
      if (cur + 1 >= packet.size()) {
        return false;
      }
      uint16_t ptr =
          static_cast<uint16_t>(((static_cast<uint16_t>(len) & 0x3FU) << 8) |
                                static_cast<uint16_t>(packet[cur + 1]));
      if (ptr >= packet.size()) {
        return false;
      }
      if (!jumped) {
        endOffset = cur + 2;
        jumped = true;
      }
      if (++jumps > kMaxJumps) {
        return false;
      }
      if (std::find(visited.begin(), visited.end(), static_cast<size_t>(ptr)) !=
          visited.end()) {
        return false;  // Обнаружена петля указателей!
      }
      visited.push_back(static_cast<size_t>(ptr));
      cur = ptr;
      continue;
    }
    if (tag != 0) {
      // Зарезервированные биты 01 / 10 недопустимы в RFC 1035.
      return false;
    }

    // Обычная метка длиной 1..63 байт.
    if (cur + 1 + len > packet.size()) {
      return false;
    }
    if (!outName.empty()) {
      outName.push_back('.');
    }
    if (outName.size() + len > kMaxNameLen) {
      return false;
    }
    for (uint8_t i = 0; i < len; ++i) {
      outName.push_back(static_cast<char>(packet[cur + 1 + i]));
    }
    cur += 1 + len;
  }

  offset = endOffset;
  return true;
}

std::string FormatIPv4(const uint8_t* p) {
  char buf[INET_ADDRSTRLEN] = {};
  if (::inet_ntop(AF_INET, p, buf, sizeof(buf)) != nullptr) {
    return std::string(buf);
  }
  return {};
}

std::string FormatIPv6(const uint8_t* p) {
  char buf[INET6_ADDRSTRLEN] = {};
  if (::inet_ntop(AF_INET6, p, buf, sizeof(buf)) != nullptr) {
    return std::string(buf);
  }
  return {};
}

bool ParseResourceRecords(std::span<const uint8_t> packet, size_t& offset,
                          uint16_t count, std::vector<DnsRecord>& out) {
  out.reserve(count);
  for (uint16_t i = 0; i < count; ++i) {
    DnsRecord rec;
    if (!DecodeDomainName(packet, offset, rec.name)) {
      return false;
    }
    if (offset + 10 > packet.size()) {
      return false;
    }
    rec.type = static_cast<RecordType>(ReadU16BE(packet.data() + offset));
    rec.rclass = ReadU16BE(packet.data() + offset + 2);
    rec.ttl = ReadU32BE(packet.data() + offset + 4);
    uint16_t rdlen = ReadU16BE(packet.data() + offset + 8);
    offset += 10;

    if (offset + rdlen > packet.size()) {
      return false;
    }
    const size_t rdataStart = offset;
    rec.rdata.assign(packet.begin() + static_cast<ptrdiff_t>(offset),
                     packet.begin() + static_cast<ptrdiff_t>(offset + rdlen));

    // Интерпретация типовых записей (A, AAAA, CNAME/NS/PTR, TXT, HTTPS/SVCB).
    switch (rec.type) {
      case RecordType::A:
        if (rdlen == 4) {
          rec.parsedValue = FormatIPv4(packet.data() + rdataStart);
        }
        break;
      case RecordType::AAAA:
        if (rdlen == 16) {
          rec.parsedValue = FormatIPv6(packet.data() + rdataStart);
        }
        break;
      case RecordType::CNAME:
      case RecordType::NS:
      case RecordType::PTR: {
        size_t nameOff = rdataStart;
        std::string target;
        if (DecodeDomainName(packet, nameOff, target)) {
          rec.parsedValue = std::move(target);
        }
        break;
      }
      case RecordType::TXT: {
        size_t tpos = rdataStart;
        const size_t tend = rdataStart + rdlen;
        while (tpos < tend) {
          uint8_t slen = packet[tpos++];
          if (tpos + slen > tend) {
            return false;
          }
          rec.parsedValue.append(
              reinterpret_cast<const char*>(packet.data() + tpos), slen);
          tpos += slen;
        }
        break;
      }
      case RecordType::HTTPS:
      case RecordType::SVCB: {
        // RFC 9460: priority(2) + TargetName + SvcParams
        if (rdlen >= 3) {
          uint16_t prio = ReadU16BE(packet.data() + rdataStart);
          size_t nameOff = rdataStart + 2;
          std::string target;
          if (DecodeDomainName(packet, nameOff, target)) {
            rec.parsedValue =
                std::to_string(prio) + " " + (target.empty() ? "." : target);
          }
        }
        break;
      }
      default:
        break;
    }

    offset += rdlen;
    out.push_back(std::move(rec));
  }
  return true;
}

}  // namespace

std::optional<std::vector<uint8_t>> BuildDnsQuery(std::string_view domain,
                                                  RecordType qtype,
                                                  uint16_t txId,
                                                  bool recursionDesired) {
  // Убираем необязательную конечную точку.
  while (!domain.empty() && domain.back() == '.') {
    domain.remove_suffix(1);
  }
  if (domain.empty() || domain.size() > 253) {
    return std::nullopt;
  }

  std::vector<uint8_t> buf;
  buf.reserve(12 + domain.size() + 6);

  // 12-байтный заголовок DNS RFC 1035 §4.1.1.
  WriteU16BE(buf, txId);
  uint16_t flags = recursionDesired ? 0x0100U : 0x0000U;
  WriteU16BE(buf, flags);
  WriteU16BE(buf, 1);  // QDCOUNT = 1
  WriteU16BE(buf, 0);  // ANCOUNT = 0
  WriteU16BE(buf, 0);  // NSCOUNT = 0
  WriteU16BE(buf, 0);  // ARCOUNT = 0

  // Кодирование меток QNAME.
  size_t pos = 0;
  while (pos < domain.size()) {
    size_t dot = domain.find('.', pos);
    size_t end = (dot == std::string_view::npos) ? domain.size() : dot;
    size_t labelLen = end - pos;
    if (labelLen == 0 || labelLen > 63) {
      return std::nullopt;
    }
    buf.push_back(static_cast<uint8_t>(labelLen));
    for (size_t i = pos; i < end; ++i) {
      buf.push_back(static_cast<uint8_t>(domain[i]));
    }
    if (dot == std::string_view::npos) break;
    pos = dot + 1;
  }
  buf.push_back(0);  // Корневая метка

  WriteU16BE(buf, static_cast<uint16_t>(qtype));
  WriteU16BE(buf, 1);  // QCLASS = IN
  return buf;
}

std::optional<DnsPacket> ParseDnsResponse(std::span<const uint8_t> packet) {
  if (packet.size() < 12) {
    return std::nullopt;
  }

  DnsPacket out;
  out.txId = ReadU16BE(packet.data());
  uint16_t flags = ReadU16BE(packet.data() + 2);
  out.isResponse = (flags & 0x8000U) != 0;
  out.opcode = static_cast<uint8_t>((flags >> 11) & 0x0FU);
  out.authoritative = (flags & 0x0400U) != 0;
  out.truncated = (flags & 0x0200U) != 0;
  out.recursionDesired = (flags & 0x0100U) != 0;
  out.recursionAvailable = (flags & 0x0080U) != 0;
  out.rcode = static_cast<ResponseCode>(flags & 0x000FU);

  uint16_t qdCount = ReadU16BE(packet.data() + 4);
  uint16_t anCount = ReadU16BE(packet.data() + 6);
  uint16_t nsCount = ReadU16BE(packet.data() + 8);
  uint16_t arCount = ReadU16BE(packet.data() + 10);

  size_t offset = 12;
  out.questions.reserve(qdCount);
  for (uint16_t i = 0; i < qdCount; ++i) {
    DnsQuestion q;
    if (!DecodeDomainName(packet, offset, q.name)) {
      return std::nullopt;
    }
    if (offset + 4 > packet.size()) {
      return std::nullopt;
    }
    q.qtype = static_cast<RecordType>(ReadU16BE(packet.data() + offset));
    q.qclass = ReadU16BE(packet.data() + offset + 2);
    offset += 4;
    out.questions.push_back(std::move(q));
  }

  if (!ParseResourceRecords(packet, offset, anCount, out.answers)) {
    return std::nullopt;
  }
  if (!ParseResourceRecords(packet, offset, nsCount, out.authorities)) {
    return std::nullopt;
  }
  if (!ParseResourceRecords(packet, offset, arCount, out.additionals)) {
    return std::nullopt;
  }

  return out;
}

std::vector<ResolvedAddress> InterleaveHappyEyeballs(
    const std::vector<ResolvedAddress>& addresses, bool preferIPv6) {
  std::vector<ResolvedAddress> v6;
  std::vector<ResolvedAddress> v4;
  for (const auto& a : addresses) {
    if (a.family == AddressFamily::IPv6) {
      v6.push_back(a);
    } else {
      v4.push_back(a);
    }
  }
  const auto& first = preferIPv6 ? v6 : v4;
  const auto& second = preferIPv6 ? v4 : v6;

  std::vector<ResolvedAddress> out;
  out.reserve(addresses.size());
  size_t i = 0, j = 0;
  while (i < first.size() || j < second.size()) {
    if (i < first.size()) out.push_back(first[i++]);
    if (j < second.size()) out.push_back(second[j++]);
  }
  return out;
}

std::vector<ResolvedAddress> ResolveSystem(std::string_view host) {
  std::vector<ResolvedAddress> results;
  if (host.empty()) return results;

  std::string hostStr(host);
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;

  struct addrinfo* res = nullptr;
  if (::getaddrinfo(hostStr.c_str(), nullptr, &hints, &res) != 0 || !res) {
    return results;
  }

  for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
    char ipBuf[INET6_ADDRSTRLEN] = {};
    if (p->ai_family == AF_INET) {
      const auto* sin = reinterpret_cast<const struct sockaddr_in*>(p->ai_addr);
      if (::inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf))) {
        results.push_back({AddressFamily::IPv4, std::string(ipBuf)});
      }
    } else if (p->ai_family == AF_INET6) {
      const auto* sin6 =
          reinterpret_cast<const struct sockaddr_in6*>(p->ai_addr);
      if (::inet_ntop(AF_INET6, &sin6->sin6_addr, ipBuf, sizeof(ipBuf))) {
        results.push_back({AddressFamily::IPv6, std::string(ipBuf)});
      }
    }
  }
  ::freeaddrinfo(res);
  return InterleaveHappyEyeballs(results, true);
}

//-----------------------------------------------------------------------------
// DnsCache
//-----------------------------------------------------------------------------

DnsCache::DnsCache(size_t maxEntries, uint32_t defaultNegativeTtlSec)
    : mMaxEntries(maxEntries), mDefaultNegativeTtlSec(defaultNegativeTtlSec) {}

std::string DnsCache::NormalizeKey(std::string_view host) {
  std::string out;
  out.reserve(host.size());
  for (unsigned char c : host) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  if (out.size() > 1 && out.back() == '.') {
    out.pop_back();
  }
  return out;
}

void DnsCache::Put(std::string_view host, std::vector<ResolvedAddress> addresses,
                   uint32_t ttlSec, int64_t nowSec, std::string canonicalName) {
  std::string key = NormalizeKey(host);
  if (key.empty()) return;

  HostCacheEntry entry;
  entry.host = key;
  entry.addresses = std::move(addresses);
  entry.canonicalName = std::move(canonicalName);
  entry.expiresAtSec = nowSec + static_cast<int64_t>(ttlSec);
  entry.lastUsedSeq = ++mSeq;
  entry.negative = false;

  mEntries[key] = std::move(entry);
  EvictIfNeeded(nowSec);
}

void DnsCache::PutNegative(std::string_view host, int64_t nowSec,
                           uint32_t ttlSec) {
  std::string key = NormalizeKey(host);
  if (key.empty()) return;
  uint32_t effTtl = (ttlSec == 0) ? mDefaultNegativeTtlSec : ttlSec;

  HostCacheEntry entry;
  entry.host = key;
  entry.expiresAtSec = nowSec + static_cast<int64_t>(effTtl);
  entry.lastUsedSeq = ++mSeq;
  entry.negative = true;

  mEntries[key] = std::move(entry);
  EvictIfNeeded(nowSec);
}

std::optional<HostCacheEntry> DnsCache::Lookup(std::string_view host,
                                               int64_t nowSec) {
  std::string key = NormalizeKey(host);
  auto it = mEntries.find(key);
  if (it == mEntries.end()) {
    return std::nullopt;
  }
  if (it->second.expiresAtSec <= nowSec) {
    mEntries.erase(it);
    return std::nullopt;
  }
  it->second.lastUsedSeq = ++mSeq;
  return it->second;
}

void DnsCache::Invalidate(std::string_view host) {
  mEntries.erase(NormalizeKey(host));
}

void DnsCache::Clear() { mEntries.clear(); }

void DnsCache::EvictIfNeeded(int64_t nowSec) {
  // Удаляем просроченные записи.
  for (auto it = mEntries.begin(); it != mEntries.end();) {
    if (it->second.expiresAtSec <= nowSec) {
      it = mEntries.erase(it);
    } else {
      ++it;
    }
  }
  // LRU-вытеснение при превышении лимита.
  while (mEntries.size() > mMaxEntries) {
    auto victim = mEntries.begin();
    for (auto it = mEntries.begin(); it != mEntries.end(); ++it) {
      if (it->second.lastUsedSeq < victim->second.lastUsedSeq) {
        victim = it;
      }
    }
    mEntries.erase(victim);
  }
}

}  // namespace network::dns
