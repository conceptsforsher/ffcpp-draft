/* MPL 2.0 - tests/network_protocols_test.cpp
 *
 * Комплексные модульные тесты для подсистем Necko:
 *   - CookieService (RFC 6265bis, SameSite, __Secure-/__Host-, даты, вытеснение)
 *   - DnsResolver & DnsCache (RFC 1035/8484 wire-кодек, защита от петель, Happy Eyeballs)
 *   - HttpCacheStorage (RFC 9111 Cache-Control, свежесть, Vary, 304, LRU)
 *   - Neqo QUIC & HTTP/3 (RFC 9000/9002/9114 varint, заголовки, фреймы, RTT, NewReno)
 *   - Neqo QPACK (RFC 9204 статическая и динамическая таблицы, roundtrip)
 */

#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "network/cache/http_cache.hpp"
#include "network/cookie/cookie_service.hpp"
#include "network/dns/dns_resolver.hpp"
#include "network/quic/neqo_qpack.hpp"
#include "network/quic/neqo_quic.hpp"

namespace {

int gChecks = 0;
int gFailures = 0;

void CheckImpl(bool ok, const char* expr, const char* file, int line) {
  ++gChecks;
  if (!ok) {
    ++gFailures;
    std::cerr << "FAIL: " << expr << " (" << file << ":" << line << ")\n";
  }
}

#define CHECK(cond) CheckImpl((cond), #cond, __FILE__, __LINE__)
#define CHECK_EQ(a, b) CheckImpl((a) == (b), #a " == " #b, __FILE__, __LINE__)

//-----------------------------------------------------------------------------
// 1. CookieService (RFC 6265bis / netwerk/cookie)
//-----------------------------------------------------------------------------

void TestCookieService() {
  using namespace network::cookie;

  // Разбор дат RFC 6265 §5.1.1.
  auto d1 = ParseCookieDate("Sun, 06 Nov 1994 08:49:37 GMT");
  CHECK(d1.has_value());
  CHECK_EQ(*d1, int64_t(784111777));

  auto d2 = ParseCookieDate("Wed, 09-Jun-21 10:18:14 GMT");
  CHECK(d2.has_value());
  CHECK(*d2 > 1623000000LL);

  // 2-значный год: 99 -> 1999, 05 -> 2005.
  auto d99 = ParseCookieDate("Fri, 31-Dec-99 23:59:59 GMT");
  auto d05 = ParseCookieDate("Sat, 01-Jan-05 00:00:00 GMT");
  CHECK(d99.has_value() && d05.has_value());
  CHECK(*d99 < *d05);

  // Невалидные даты.
  CHECK(!ParseCookieDate("not a date").has_value());
  CHECK(!ParseCookieDate("Sun, 31 Feb 2025 12:00:00 GMT").has_value());
  CHECK(!ParseCookieDate("Sun, 06 Nov 1994 25:00:00 GMT").has_value());

  // PathMatches & DefaultCookiePath (аналог CookieCommons).
  CHECK(PathMatches("/", "/"));
  CHECK(PathMatches("/", "/foo/bar"));
  CHECK(PathMatches("/foo", "/foo"));
  CHECK(PathMatches("/foo", "/foo/bar"));
  CHECK(!PathMatches("/foo", "/foobar"));
  CHECK(PathMatches("/foo/", "/foo/bar"));
  CHECK_EQ(DefaultCookiePath("/a/b/c"), "/a/b");
  CHECK_EQ(DefaultCookiePath("/a"), "/");
  CHECK_EQ(DefaultCookiePath(""), "/");

  // Основные операции CookieService.
  CookieService cs;
  const int64_t now = 1700000000LL;

  CHECK_EQ(cs.SetCookieFromHeader("www.example.com", "/app/index.html", true,
                                  "sid=abc123; Path=/app; Secure; HttpOnly; SameSite=Strict",
                                  now),
           SetCookieStatus::Accepted);
  CHECK_EQ(cs.SetCookieFromHeader("www.example.com", "/", true,
                                  "theme=dark; Domain=example.com; Path=/; Max-Age=3600; SameSite=Lax",
                                  now),
           SetCookieStatus::Accepted);
  CHECK_EQ(cs.SetCookieFromHeader("www.example.com", "/", true,
                                  "cross=1; Path=/; Secure; SameSite=None", now),
           SetCookieStatus::Accepted);

  // Сортировка: более длинный путь (/app) идёт перед (/), далее по времени создания.
  std::string hdrSameSite =
      cs.GetCookieHeader("www.example.com", "/app/page", true, true, true, now);
  CHECK_EQ(hdrSameSite, "sid=abc123; theme=dark; cross=1");

  // Небезопасный HTTP не получает Secure-cookies (sid и cross).
  std::string hdrHttp =
      cs.GetCookieHeader("www.example.com", "/app/page", false, true, true, now);
  CHECK_EQ(hdrHttp, "theme=dark");

  // Subdomain получает только domain-cookie (theme).
  std::string hdrSub =
      cs.GetCookieHeader("api.example.com", "/v1", true, true, true, now);
  CHECK_EQ(hdrSub, "theme=dark");

  // Cross-site subresource: Strict и Lax блокируются, остаётся SameSite=None.
  std::string hdrCrossSub =
      cs.GetCookieHeader("www.example.com", "/app/img", true, false, false, now);
  CHECK_EQ(hdrCrossSub, "cross=1");

  // Cross-site top-level navigation: Lax разрешён, Strict блокируется.
  std::string hdrCrossNav =
      cs.GetCookieHeader("www.example.com", "/app/page", true, false, true, now);
  CHECK_EQ(hdrCrossNav, "theme=dark; cross=1");

  // Не-HTTP API (document.cookie) не видит HttpOnly.
  std::string hdrJs = cs.GetCookieHeader("www.example.com", "/app/page", true,
                                         true, true, now, /*forHttpApi=*/false);
  CHECK_EQ(hdrJs, "theme=dark; cross=1");

  // Префиксы __Secure- и __Host-.
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", false,
                                  "__Secure-x=1; Secure", now),
           SetCookieStatus::RejectedSecurePrefixRequiresHttps);
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "__Secure-x=1; Secure", now),
           SetCookieStatus::Accepted);
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "__Host-y=1; Secure; Domain=example.com; Path=/", now),
           SetCookieStatus::RejectedHostPrefixInvalid);
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "__Host-y=1; Secure; Path=/sub", now),
           SetCookieStatus::RejectedHostPrefixInvalid);
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "__Host-y=1; Secure; Path=/", now),
           SetCookieStatus::Accepted);

  // SameSite=None без Secure отклоняется.
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "bad=1; SameSite=None", now),
           SetCookieStatus::RejectedSameSiteNoneRequiresSecure);

  // Отклонение чужого домена и перезаписи Secure из HTTP.
  CHECK_EQ(cs.SetCookieFromHeader("example.com", "/", true,
                                  "x=1; Domain=evil.org", now),
           SetCookieStatus::RejectedDomainMismatch);
  CHECK_EQ(cs.SetCookieFromHeader("www.example.com", "/app/index.html", false,
                                  "sid=hacked; Path=/app", now),
           SetCookieStatus::RejectedSecureOverwriteFromHttp);

  // Истечение Max-Age и удаление cookie.
  CHECK_EQ(cs.SetCookieFromHeader("www.example.com", "/", true,
                                  "theme=bye; Domain=example.com; Path=/; Max-Age=0",
                                  now + 10),
           SetCookieStatus::Deleted);
  CHECK_EQ(cs.GetCookieHeader("api.example.com", "/", true, true, true, now + 10),
           "");

  // Проверка вытеснения при лимите per-host.
  CookieStoreConfig smallCfg;
  smallCfg.maxCookiesPerHost = 3;
  smallCfg.maxTotalCookies = 5;
  CookieService smallCs(smallCfg);
  for (int i = 0; i < 6; ++i) {
    CHECK_EQ(smallCs.SetCookieFromHeader(
                 "limit.test", "/", true,
                 "k" + std::to_string(i) + "=v" + std::to_string(i), now + i),
             SetCookieStatus::Accepted);
  }
  CHECK_EQ(smallCs.Count(), size_t(3));
}

//-----------------------------------------------------------------------------
// 2. DNS/DoH Wire Codec & Cache (RFC 1035 / RFC 8484 / RFC 8305)
//-----------------------------------------------------------------------------

void TestDnsResolver() {
  using namespace network::dns;

  // Сборка DNS-запроса A.
  auto q = BuildDnsQuery("www.example.com", RecordType::A, 0x1234, true);
  CHECK(q.has_value());
  CHECK(q->size() == 33);
  CHECK_EQ((*q)[0], uint8_t(0x12));
  CHECK_EQ((*q)[1], uint8_t(0x34));
  CHECK_EQ((*q)[2], uint8_t(0x01));  // RD=1

  // Недопустимое пустое имя и слишком длинная метка.
  CHECK(!BuildDnsQuery("", RecordType::A).has_value());
  CHECK(!BuildDnsQuery(std::string(64, 'a') + ".com", RecordType::A).has_value());

  // Синтезируем валидный DNS-ответ с указателем сжатия (0xC0 0x0C) для A + AAAA + TXT + CNAME.
  std::vector<uint8_t> resp = *q;
  resp[2] = 0x81;  // QR=1, RD=1
  resp[3] = 0x80;  // RA=1, NOERROR
  resp[6] = 0x00;
  resp[7] = 0x03;  // ANCOUNT = 3

  // Answer 1: pointer 0xC00C -> A 93.184.216.34, TTL=300
  resp.insert(resp.end(), {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01,
                           0x00, 0x00, 0x01, 0x2C, 0x00, 0x04,
                           93, 184, 216, 34});
  // Answer 2: pointer 0xC00C -> AAAA 2606:2800:220:1:248:1893:25c8:1946, TTL=600
  resp.insert(resp.end(), {0xC0, 0x0C, 0x00, 0x1C, 0x00, 0x01,
                           0x00, 0x00, 0x02, 0x58, 0x00, 0x10,
                           0x26, 0x06, 0x28, 0x00, 0x02, 0x20, 0x00, 0x01,
                           0x02, 0x48, 0x18, 0x93, 0x25, 0xc8, 0x19, 0x46});
  // Answer 3: pointer 0xC00C -> TXT "v=spf1"
  resp.insert(resp.end(), {0xC0, 0x0C, 0x00, 0x10, 0x00, 0x01,
                           0x00, 0x00, 0x00, 0x3C, 0x00, 0x07,
                           0x06, 'v', '=', 's', 'p', 'f', '1'});

  auto parsed = ParseDnsResponse(resp);
  CHECK(parsed.has_value());
  CHECK_EQ(parsed->txId, uint16_t(0x1234));
  CHECK(parsed->isResponse);
  CHECK_EQ(parsed->rcode, ResponseCode::NoError);
  CHECK_EQ(parsed->questions.size(), size_t(1));
  CHECK_EQ(parsed->questions[0].name, "www.example.com");
  CHECK_EQ(parsed->answers.size(), size_t(3));
  CHECK_EQ(parsed->answers[0].name, "www.example.com");
  CHECK_EQ(parsed->answers[0].parsedValue, "93.184.216.34");
  CHECK_EQ(parsed->answers[0].ttl, uint32_t(300));
  CHECK_EQ(parsed->answers[1].parsedValue, "2606:2800:220:1:248:1893:25c8:1946");
  CHECK_EQ(parsed->answers[2].parsedValue, "v=spf1");

  // Атака зацикливанием указателя сжатия (0xC0 0x0C указывает сам на себя в offset 12).
  std::vector<uint8_t> loopPkt = {
      0x00, 0x01, 0x81, 0x80, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01};
  CHECK(!ParseDnsResponse(loopPkt).has_value());

  // Happy Eyeballs interleaving.
  std::vector<ResolvedAddress> addrs = {
      {AddressFamily::IPv4, "1.1.1.1"},
      {AddressFamily::IPv4, "1.0.0.1"},
      {AddressFamily::IPv6, "2606:4700:4700::1111"},
      {AddressFamily::IPv6, "2606:4700:4700::1001"},
  };
  auto he = InterleaveHappyEyeballs(addrs, true);
  CHECK_EQ(he.size(), size_t(4));
  CHECK_EQ(he[0].family, AddressFamily::IPv6);
  CHECK_EQ(he[1].family, AddressFamily::IPv4);
  CHECK_EQ(he[2].family, AddressFamily::IPv6);
  CHECK_EQ(he[3].family, AddressFamily::IPv4);

  // DnsCache TTL, negative cache и LRU-вытеснение.
  DnsCache cache(2, 30);
  cache.Put("Example.COM.", {{AddressFamily::IPv4, "93.184.216.34"}}, 100, 1000);
  auto hit = cache.Lookup("example.com", 1050);
  CHECK(hit.has_value() && !hit->negative);
  CHECK_EQ(hit->addresses[0].ip, "93.184.216.34");
  // После истечения TTL промах.
  CHECK(!cache.Lookup("example.com", 1100).has_value());

  cache.PutNegative("nx.invalid", 2000);
  auto neg = cache.Lookup("nx.invalid", 2010);
  CHECK(neg.has_value() && neg->negative);
  CHECK(!cache.Lookup("nx.invalid", 2030).has_value());

  // Локальный системный резолвер для loopback.
  auto localAddrs = ResolveSystem("127.0.0.1");
  CHECK(!localAddrs.empty());
  CHECK_EQ(localAddrs[0].ip, "127.0.0.1");
}

//-----------------------------------------------------------------------------
// 3. HTTP Cache2 (RFC 9111)
//-----------------------------------------------------------------------------

void TestHttpCache() {
  using namespace network::cache;

  // Разбор Cache-Control.
  auto cc = ParseCacheControl("public, max-age=120, stale-while-revalidate=60, immutable");
  CHECK(cc.isPublic);
  CHECK(cc.immutable);
  CHECK(cc.maxAge.has_value() && *cc.maxAge == 120);
  CHECK(cc.staleWhileRevalidate.has_value() && *cc.staleWhileRevalidate == 60);

  // Разбор 3 форматов HTTP-дат.
  auto imf = ParseHttpDate("Sun, 06 Nov 1994 08:49:37 GMT");
  auto rfc850 = ParseHttpDate("Sunday, 06-Nov-94 08:49:37 GMT");
  auto asct = ParseHttpDate("Sun Nov  6 08:49:37 1994");
  CHECK(imf.has_value() && rfc850.has_value() && asct.has_value());
  CHECK_EQ(*imf, *rfc850);
  CHECK_EQ(*imf, *asct);

  HttpCacheStorage cache(4096);
  const int64_t t0 = 1700000000LL;

  // no-store не кэшируется.
  CHECK(!cache.Store("https://ex.test/secret", 200, {},
                     {{"Cache-Control", "no-store"}}, "secret", t0));

  // Кэширование с max-age=60, ETag и Vary: Accept-Encoding.
  CHECK(cache.Store("https://ex.test/app.js", 200,
                    {{"Accept-Encoding", "gzip"}},
                    {{"Cache-Control", "max-age=60"},
                     {"ETag", "\"v1\""},
                     {"Vary", "Accept-Encoding"}},
                    "console.log(1);", t0));

  // Попадание с тем же Vary-заголовком в пределах max-age.
  auto hit = cache.Lookup("https://ex.test/app.js",
                          {{"Accept-Encoding", "gzip"}}, t0 + 30);
  CHECK_EQ(hit.kind, CacheLookupKind::FreshHit);
  CHECK_EQ(hit.entry->body, "console.log(1);");

  // Несовпадение Vary -> Miss.
  auto missVary = cache.Lookup("https://ex.test/app.js",
                               {{"Accept-Encoding", "br"}}, t0 + 30);
  CHECK_EQ(missVary.kind, CacheLookupKind::Miss);

  // Устаревание после max-age -> StaleNeedsValidation + If-None-Match.
  auto stale = cache.Lookup("https://ex.test/app.js",
                            {{"Accept-Encoding", "gzip"}}, t0 + 65);
  CHECK_EQ(stale.kind, CacheLookupKind::StaleNeedsValidation);
  CHECK(!stale.conditionalHeaders.empty());
  CHECK_EQ(stale.conditionalHeaders[0].first, "If-None-Match");
  CHECK_EQ(stale.conditionalHeaders[0].second, "\"v1\"");

  // Применение 304 Not Modified с новым max-age=300 обновляет свежесть.
  CHECK(cache.ApplyNotModified("https://ex.test/app.js",
                               {{"Accept-Encoding", "gzip"}},
                               {{"Cache-Control", "max-age=300"},
                                {"ETag", "\"v2\""}},
                               t0 + 65));
  auto freshAgain = cache.Lookup("https://ex.test/app.js",
                                 {{"Accept-Encoding", "gzip"}}, t0 + 200);
  CHECK_EQ(freshAgain.kind, CacheLookupKind::FreshHit);
  CHECK_EQ(freshAgain.entry->etag, "\"v2\"");

  // Эвристическая свежесть: 10% от (Date - Last-Modified).
  CHECK(cache.Store("https://ex.test/static.png", 200, {},
                    {{"Date", "Mon, 21 Oct 2013 20:00:00 GMT"},
                     {"Last-Modified", "Mon, 21 Oct 2013 10:00:00 GMT"}},
                    "PNGDATA", t0));
  auto heur = cache.Lookup("https://ex.test/static.png", {}, t0 + 1800);
  CHECK_EQ(heur.kind, CacheLookupKind::FreshHit);  // 10% от 10 часов = 3600с
  auto heurStale = cache.Lookup("https://ex.test/static.png", {}, t0 + 3700);
  CHECK_EQ(heurStale.kind, CacheLookupKind::StaleNeedsValidation);

  // Инвалидация при POST.
  cache.OnUnsafeMethod("https://ex.test/app.js", "POST");
  auto afterPost = cache.Lookup("https://ex.test/app.js",
                                {{"Accept-Encoding", "gzip"}}, t0 + 201);
  CHECK_EQ(afterPost.kind, CacheLookupKind::Miss);

  // LRU-вытеснение по бюджету памяти (4096 байт).
  HttpCacheStorage lruCache(1200);
  CHECK(lruCache.Store("https://a", 200, {}, {{"Cache-Control", "max-age=60"}},
                       std::string(300, 'A'), t0));
  CHECK(lruCache.Store("https://b", 200, {}, {{"Cache-Control", "max-age=60"}},
                       std::string(300, 'B'), t0));
  // Обращаемся к "https://a", чтобы "https://b" стал наименее используемым.
  CHECK_EQ(lruCache.Lookup("https://a", {}, t0 + 1).kind, CacheLookupKind::FreshHit);
  CHECK(lruCache.Store("https://c", 200, {}, {{"Cache-Control", "max-age=60"}},
                       std::string(300, 'C'), t0 + 2));
  CHECK_EQ(lruCache.Lookup("https://b", {}, t0 + 3).kind, CacheLookupKind::Miss);
  CHECK_EQ(lruCache.Lookup("https://a", {}, t0 + 3).kind, CacheLookupKind::FreshHit);
}

//-----------------------------------------------------------------------------
// 4. Neqo QUIC, RFC 9002 RTT/NewReno, HTTP/3 & QPACK (RFC 9204)
//-----------------------------------------------------------------------------

void TestNeqoQuicAndQpack() {
  using namespace network::quic;

  // Граничные значения QUIC varint (RFC 9000 §16 / §A.1).
  const uint64_t varintSamples[] = {
      0ULL, 37ULL, 63ULL, 64ULL, 15293ULL, 16383ULL, 16384ULL,
      494878333ULL, 1073741823ULL, 1073741824ULL, 151288809941952652ULL,
      kMaxVarint};
  for (uint64_t v : varintSamples) {
    std::vector<uint8_t> buf;
    CHECK(EncodeVarint(v, buf));
    CHECK_EQ(buf.size(), VarintEncodedLength(v));
    size_t off = 0;
    uint64_t dec = 0;
    CHECK(DecodeVarint(buf, off, dec));
    CHECK_EQ(dec, v);
    CHECK_EQ(off, buf.size());
  }
  {
    std::vector<uint8_t> bad;
    CHECK(!EncodeVarint(kMaxVarint + 1, bad));
  }

  // Кодирование/декодирование Initial Long Header и Short Header.
  {
    PacketHeader init;
    init.type = PacketType::Initial;
    init.version = kQuicVersion1;
    init.dcid = {1, 2, 3, 4, 5, 6, 7, 8};
    init.scid = {9, 10, 11, 12};
    init.token = {0xAA, 0xBB};
    init.payloadLength = 1200;
    init.packetNumberLen = 2;
    init.packetNumber = 0x0123;
    std::vector<uint8_t> wire;
    CHECK(EncodePacketHeader(init, wire));
    size_t off = 0;
    auto dec = DecodePacketHeader(wire, off);
    CHECK(dec.has_value());
    CHECK_EQ(off, wire.size());
    CHECK_EQ(dec->type, PacketType::Initial);
    CHECK_EQ(dec->version, kQuicVersion1);
    CHECK_EQ(dec->dcid, init.dcid);
    CHECK_EQ(dec->scid, init.scid);
    CHECK_EQ(dec->token, init.token);
    CHECK_EQ(dec->payloadLength, uint64_t(1200));
    CHECK_EQ(dec->packetNumber, uint32_t(0x0123));

    PacketHeader sh;
    sh.type = PacketType::Short;
    sh.dcid = {1, 2, 3, 4, 5, 6, 7, 8};
    sh.keyPhase = true;
    sh.spinBit = true;
    sh.packetNumberLen = 4;
    sh.packetNumber = 0x12345678;
    wire.clear();
    CHECK(EncodePacketHeader(sh, wire));
    off = 0;
    auto decSh = DecodePacketHeader(wire, off, 8);
    CHECK(decSh.has_value());
    CHECK_EQ(decSh->type, PacketType::Short);
    CHECK(decSh->keyPhase && decSh->spinBit);
    CHECK_EQ(decSh->packetNumber, uint32_t(0x12345678));
  }

  // Roundtrip фреймов QUIC: STREAM, ACK, CRYPTO, CONNECTION_CLOSE, HANDSHAKE_DONE.
  {
    std::vector<uint8_t> wire;
    StreamFrame sf;
    sf.streamId = 4;
    sf.offset = 128;
    sf.hasOffset = true;
    sf.hasLength = true;
    sf.fin = true;
    sf.data = {'H', '3', '!'};
    CHECK(EncodeQuicFrame(sf, wire));

    AckFrame ack;
    ack.largestAcknowledged = 42;
    ack.ackDelay = 10;
    ack.firstAckRange = 5;
    ack.additionalRanges.push_back({2, 3});
    CHECK(EncodeQuicFrame(ack, wire));

    CryptoFrame cf;
    cf.offset = 0;
    cf.data = {0x16, 0x03, 0x03};
    CHECK(EncodeQuicFrame(cf, wire));

    ConnectionCloseFrame cc;
    cc.isApplication = true;
    cc.errorCode = 0x0100;  // H3_NO_ERROR
    cc.reasonPhrase = "clean shutdown";
    CHECK(EncodeQuicFrame(cc, wire));

    CHECK(EncodeQuicFrame(HandshakeDoneFrame{}, wire));

    size_t off = 0;
    auto f1 = DecodeQuicFrame(wire, off);
    CHECK(f1.has_value() && std::holds_alternative<StreamFrame>(*f1));
    CHECK_EQ(std::get<StreamFrame>(*f1).streamId, uint64_t(4));
    CHECK_EQ(std::get<StreamFrame>(*f1).offset, uint64_t(128));
    CHECK(std::get<StreamFrame>(*f1).fin);
    CHECK_EQ(std::get<StreamFrame>(*f1).data.size(), size_t(3));

    auto f2 = DecodeQuicFrame(wire, off);
    CHECK(f2.has_value() && std::holds_alternative<AckFrame>(*f2));
    CHECK_EQ(std::get<AckFrame>(*f2).largestAcknowledged, uint64_t(42));
    CHECK_EQ(std::get<AckFrame>(*f2).additionalRanges.size(), size_t(1));

    auto f3 = DecodeQuicFrame(wire, off);
    CHECK(f3.has_value() && std::holds_alternative<CryptoFrame>(*f3));
    CHECK_EQ(std::get<CryptoFrame>(*f3).data.size(), size_t(3));

    auto f4 = DecodeQuicFrame(wire, off);
    CHECK(f4.has_value() && std::holds_alternative<ConnectionCloseFrame>(*f4));
    CHECK(std::get<ConnectionCloseFrame>(*f4).isApplication);
    CHECK_EQ(std::get<ConnectionCloseFrame>(*f4).reasonPhrase, "clean shutdown");

    auto f5 = DecodeQuicFrame(wire, off);
    CHECK(f5.has_value() && std::holds_alternative<HandshakeDoneFrame>(*f5));
    CHECK_EQ(off, wire.size());
  }

  // RFC 9002 RTT Estimator & NewReno Congestion Controller.
  {
    RttEstimator rtt;
    rtt.Update(50000, 0, true);
    CHECK_EQ(rtt.MinRttUs(), uint64_t(50000));
    CHECK_EQ(rtt.SmoothedRttUs(), uint64_t(50000));
    rtt.Update(60000, 5000, true);  // adjusted = 55000
    CHECK_EQ(rtt.MinRttUs(), uint64_t(50000));
    CHECK(rtt.SmoothedRttUs() > 50000 && rtt.SmoothedRttUs() < 55000);
    CHECK(rtt.PtoUs() > rtt.SmoothedRttUs());

    NewRenoCongestionController cc(1200);
    uint64_t initialCwnd = cc.CongestionWindow();
    cc.OnPacketSent(1200);
    cc.OnPacketAcked(1200, 1000);  // Slow Start -> +1200
    CHECK_EQ(cc.CongestionWindow(), initialCwnd + 1200);
    cc.OnPacketSent(1200);
    cc.OnPacketsLost(1200, 2000, 3000);  // Потеря -> уменьшение cwnd вдвое
    CHECK_EQ(cc.CongestionWindow(), (initialCwnd + 1200) / 2);
    CHECK(cc.InRecovery(2500));
    CHECK(!cc.InRecovery(3500));
  }

  // HTTP/3 фрейминг (SETTINGS, HEADERS, DATA, GOAWAY).
  {
    std::vector<uint8_t> h3;
    CHECK(EncodeH3SettingsFrame(
        {{static_cast<uint64_t>(H3SettingId::QpackMaxTableCapacity), 4096},
         {static_cast<uint64_t>(H3SettingId::QpackBlockedStreams), 100}},
        h3));
    const uint8_t payloadBytes[] = {'o', 'k'};
    CHECK(EncodeH3DataFrame(payloadBytes, h3));
    CHECK(EncodeH3GoawayFrame(8, h3));

    size_t off = 0;
    auto sFrame = DecodeH3Frame(h3, off);
    CHECK(sFrame.has_value());
    CHECK_EQ(sFrame->type, static_cast<uint64_t>(H3FrameType::Settings));
    CHECK_EQ(sFrame->settings.size(), size_t(2));
    CHECK_EQ(sFrame->settings[0].second, uint64_t(4096));

    auto dFrame = DecodeH3Frame(h3, off);
    CHECK(dFrame.has_value());
    CHECK_EQ(dFrame->type, static_cast<uint64_t>(H3FrameType::Data));
    CHECK_EQ(dFrame->payload.size(), size_t(2));

    auto gFrame = DecodeH3Frame(h3, off);
    CHECK(gFrame.has_value());
    CHECK_EQ(gFrame->type, static_cast<uint64_t>(H3FrameType::Goaway));
    CHECK_EQ(gFrame->idValue, uint64_t(8));
    CHECK_EQ(off, h3.size());
  }

  // QPACK (RFC 9204): проверка всех 99 записей статической таблицы + динамический roundtrip.
  {
    using namespace network::quic::qpack;
    const auto& st = StaticTable();
    CHECK_EQ(st.size(), size_t(99));
    CHECK_EQ(st[0].name, ":authority");
    CHECK_EQ(st[17].name, ":method");
    CHECK_EQ(st[17].value, "GET");
    CHECK_EQ(st[25].name, ":status");
    CHECK_EQ(st[25].value, "200");
    CHECK_EQ(st[52].value, "text/html; charset=utf-8");
    CHECK_EQ(st[98].name, "x-frame-options");
    CHECK_EQ(st[98].value, "sameorigin");

    QpackEncoder enc(4096, true);
    QpackDecoder dec(4096);
    std::vector<uint8_t> encStream;
    enc.SetCapacity(512, encStream);

    std::vector<HeaderField> req1 = {
        {":method", "GET"},
        {":scheme", "https"},
        {":authority", "mozilla.org"},
        {":path", "/en-US/firefox/"},
        {"x-custom-token", "alpha-beta-gamma-12345"},
    };
    std::vector<uint8_t> block1;
    CHECK(enc.EncodeHeaderBlock(req1, block1, encStream));
    CHECK(dec.FeedEncoderStream(encStream));
    encStream.clear();

    std::vector<HeaderField> out1;
    CHECK(dec.DecodeHeaderBlock(block1, out1));
    CHECK(out1 == req1);
    CHECK(dec.Table().InsertCount() >= 3);

    // Второй запрос переиспользует записи динамической таблицы через относительные индексы.
    std::vector<HeaderField> req2 = {
        {":method", "GET"},
        {":scheme", "https"},
        {":authority", "mozilla.org"},
        {":path", "/en-US/firefox/"},
        {"x-custom-token", "alpha-beta-gamma-12345"},
        {"x-second", "dynamic-value"},
    };
    std::vector<uint8_t> block2;
    CHECK(enc.EncodeHeaderBlock(req2, block2, encStream));
    CHECK(dec.FeedEncoderStream(encStream));
    std::vector<HeaderField> out2;
    CHECK(dec.DecodeHeaderBlock(block2, out2));
    CHECK(out2 == req2);
  }
}

}  // namespace

int main() {
  TestCookieService();
  TestDnsResolver();
  TestHttpCache();
  TestNeqoQuicAndQpack();

  if (gFailures > 0) {
    std::fprintf(stderr, "network_protocols_test: %d FAILURES out of %d checks\n",
                 gFailures, gChecks);
    return 1;
  }
  std::printf("network_protocols_test: all %d checks passed.\n", gChecks);
  return 0;
}
