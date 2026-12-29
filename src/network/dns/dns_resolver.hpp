/* MPL 2.0 - network/dns
 *
 * Перевод на C++20 подсистемы DNS и DoH (TRR) из Mozilla Firefox:
 *   - netwerk/dns/DNS.h / nsDNSService2.cpp / TRR.cpp / DNSByTypeRecord
 * Поддержка бинарного wire-формата RFC 1035 / RFC 8484 (DoH),
 * кэширования с TTL/LRU, негативного кэширования и Happy Eyeballs (RFC 8305).
 */
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace network::dns {

enum class RecordType : uint16_t {
  A = 1,
  NS = 2,
  CNAME = 5,
  SOA = 6,
  PTR = 12,
  MX = 15,
  TXT = 16,
  AAAA = 28,
  SRV = 33,
  SVCB = 64,
  HTTPS = 65,
};

enum class ResponseCode : uint8_t {
  NoError = 0,
  FormErr = 1,
  ServFail = 2,
  NXDomain = 3,
  NotImp = 4,
  Refused = 5,
};

struct DnsQuestion {
  std::string name;
  RecordType qtype{RecordType::A};
  uint16_t qclass{1};  // IN
};

struct DnsRecord {
  std::string name;
  RecordType type{RecordType::A};
  uint16_t rclass{1};
  uint32_t ttl{0};
  std::vector<uint8_t> rdata;
  // Разобранное человекочитаемое значение (IPv4, IPv6, CNAME, TXT, ALPN/HTTPS).
  std::string parsedValue;
};

struct DnsPacket {
  uint16_t txId{0};
  bool isResponse{false};
  uint8_t opcode{0};
  bool authoritative{false};
  bool truncated{false};
  bool recursionDesired{true};
  bool recursionAvailable{false};
  ResponseCode rcode{ResponseCode::NoError};
  std::vector<DnsQuestion> questions;
  std::vector<DnsRecord> answers;
  std::vector<DnsRecord> authorities;
  std::vector<DnsRecord> additionals;
};

enum class AddressFamily : uint8_t {
  IPv4 = 4,
  IPv6 = 6,
};

struct ResolvedAddress {
  AddressFamily family{AddressFamily::IPv4};
  std::string ip;
};

struct HostCacheEntry {
  std::string host;
  std::vector<ResolvedAddress> addresses;
  std::string canonicalName;
  int64_t expiresAtSec{0};
  int64_t lastUsedSeq{0};
  bool negative{false};
};

// Построение DNS-запроса в wire-формате RFC 1035 (пригодно для UDP и DoH RFC 8484).
std::optional<std::vector<uint8_t>> BuildDnsQuery(std::string_view domain,
                                                  RecordType qtype,
                                                  uint16_t txId = 0,
                                                  bool recursionDesired = true);

// Разбор бинарного ответа DNS RFC 1035 с защитой от зацикливания указателей сжатия.
std::optional<DnsPacket> ParseDnsResponse(std::span<const uint8_t> packet);

// Упорядочивание адресов по алгоритму Happy Eyeballs v2 (RFC 8305):
// чередование IPv6 и IPv4 с предпочтением первого семейства.
std::vector<ResolvedAddress> InterleaveHappyEyeballs(
    const std::vector<ResolvedAddress>& addresses,
    bool preferIPv6 = true);

// Системное разрешение имени через POSIX getaddrinfo.
std::vector<ResolvedAddress> ResolveSystem(std::string_view host);

// Кэш DNS-записей с TTL, негативным кэшированием и LRU-вытеснением.
class DnsCache {
 public:
  explicit DnsCache(size_t maxEntries = 1024, uint32_t defaultNegativeTtlSec = 60);

  void Put(std::string_view host,
           std::vector<ResolvedAddress> addresses,
           uint32_t ttlSec,
           int64_t nowSec,
           std::string canonicalName = {});

  void PutNegative(std::string_view host, int64_t nowSec, uint32_t ttlSec = 0);

  std::optional<HostCacheEntry> Lookup(std::string_view host, int64_t nowSec);

  void Invalidate(std::string_view host);
  void Clear();
  size_t Size() const noexcept { return mEntries.size(); }

 private:
  static std::string NormalizeKey(std::string_view host);
  void EvictIfNeeded(int64_t nowSec);

  size_t mMaxEntries;
  uint32_t mDefaultNegativeTtlSec;
  int64_t mSeq{0};
  std::unordered_map<std::string, HostCacheEntry> mEntries;
};

}  // namespace network::dns
