/* MPL 2.0 - tests/network_e2e_tls_h2_h3_test
 *
 * Сквозная проверка сетевых протоколов уровня Mozilla Necko / Neqo:
 *   1. Реальный OpenSSL TLS 1.2/1.3 loopback HTTPS-сервер на 127.0.0.1:0
 *      + клиент HttpClient + BrowserEngine: X.509 CA/Leaf верификация + HPKP,
 *      HTTPS-навигация, __Host- Secure cookies, Strict-Transport-Security и gzip over TLS
 *   2. Полный клиент-серверный обмен HTTP/2 (RFC 9113 + HPACK RFC 7541):
 *      preface, SETTINGS/ACK, мультиплексирование 3 потоков (interleaved DATA),
 *      PING/ACK, WINDOW_UPDATE, RST_STREAM и GOAWAY
 *   3. Полный QUIC + HTTP/3 + QPACK (Neqo RFC 9000/9002/9114/9204):
 *      varint, Long/Short Packet Headers, QUIC-фреймы, HTTP/3 HEADERS/DATA/SETTINGS,
 *      QPACK encoder/decoder dynamic table, RTT estimator и NewReno CC
 */
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#ifdef FFCPP_HAS_OPENSSL
#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#endif

#ifdef FFCPP_HAS_ZLIB
#include <zlib.h>
#endif

#include "chrome/chrome.hpp"
#include "network/http/http2.hpp"
#include "network/http/http_client.hpp"
#include "network/quic/neqo_qpack.hpp"
#include "network/quic/neqo_quic.hpp"
#include "security/cert_verifier.hpp"

namespace {

int gPassed = 0;
int gFailed = 0;

void ExpectTrue(bool cond, const char* expr, int line) {
  if (cond) {
    ++gPassed;
  } else {
    ++gFailed;
    std::cerr << "[FAIL] line " << line << ": " << expr << "\n";
  }
}

#define EXPECT_TRUE(x) ExpectTrue(static_cast<bool>(x), #x, __LINE__)

#ifdef FFCPP_HAS_ZLIB
std::string GzipCompress(std::string_view input) {
  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return {};
  }
  zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  zs.avail_in = static_cast<uInt>(input.size());
  char buf[2048];
  std::string out;
  int ret = Z_OK;
  while (ret == Z_OK) {
    zs.next_out = reinterpret_cast<Bytef*>(buf);
    zs.avail_out = sizeof(buf);
    ret = deflate(&zs, Z_FINISH);
    size_t n = sizeof(buf) - zs.avail_out;
    if (n > 0) out.append(buf, n);
  }
  deflateEnd(&zs);
  return ret == Z_STREAM_END ? out : std::string{};
}
#endif

//-----------------------------------------------------------------------------
// 1. Реальный OpenSSL TLS 1.2/1.3 Loopback HTTPS-сервер + BrowserEngine E2E
//-----------------------------------------------------------------------------
void TestRealTlsLoopbackHttpsE2E() {
#ifndef FFCPP_HAS_OPENSSL
  std::cout << "[INFO] OpenSSL disabled, skipping TLS loopback test\n";
  EXPECT_TRUE(true);
#else
  // Генерируем реальный корневой CA и подписанный им листовой сертификат 127.0.0.1
  auto ca = security::certs::GenerateTestCertificatePem(
      "FFCPP Test Root CA", {}, 365, nullptr, true);
  EXPECT_TRUE(ca.has_value());
  auto leaf = security::certs::GenerateTestCertificatePem(
      "127.0.0.1", {"127.0.0.1", "localhost"}, 365, &*ca, false);
  EXPECT_TRUE(leaf.has_value());
  EXPECT_TRUE(ca->spkiSha256Base64 != leaf->spkiSha256Base64);

  // Верификация X.509 цепочки + HPKP-пина
  security::certs::CertPinningService pins;
  int64_t nowSec = 1760000000LL;
  pins.addPin("127.0.0.1", {leaf->spkiSha256Base64}, 3600, false, nowSec);
  auto vr = security::certs::VerifyX509CertificatePem(
      leaf->certPem, "127.0.0.1", 0, {ca->certPem}, &pins);
  EXPECT_TRUE(vr.ok && vr.chainValid && vr.hostnameValid && vr.timeValid && vr.pinValid);

  // Конфигурируем OpenSSL SSL_CTX из сгенерированных PEM-буферов в памяти
  struct SslCtxDeleter { void operator()(SSL_CTX* p) const { SSL_CTX_free(p); } };
  struct BioDeleter { void operator()(BIO* p) const { BIO_free(p); } };
  struct X509Deleter { void operator()(X509* p) const { X509_free(p); } };
  struct PkeyDeleter { void operator()(EVP_PKEY* p) const { EVP_PKEY_free(p); } };

  std::unique_ptr<SSL_CTX, SslCtxDeleter> ctx(SSL_CTX_new(TLS_server_method()));
  EXPECT_TRUE(ctx != nullptr);

  std::unique_ptr<BIO, BioDeleter> certBio(
      BIO_new_mem_buf(leaf->certPem.data(), static_cast<int>(leaf->certPem.size())));
  std::unique_ptr<X509, X509Deleter> cert(
      PEM_read_bio_X509(certBio.get(), nullptr, nullptr, nullptr));
  std::unique_ptr<BIO, BioDeleter> keyBio(
      BIO_new_mem_buf(leaf->keyPem.data(), static_cast<int>(leaf->keyPem.size())));
  std::unique_ptr<EVP_PKEY, PkeyDeleter> pkey(
      PEM_read_bio_PrivateKey(keyBio.get(), nullptr, nullptr, nullptr));

  EXPECT_TRUE(cert != nullptr && pkey != nullptr);
  EXPECT_TRUE(SSL_CTX_use_certificate(ctx.get(), cert.get()) == 1);
  EXPECT_TRUE(SSL_CTX_use_PrivateKey(ctx.get(), pkey.get()) == 1);
  EXPECT_TRUE(SSL_CTX_check_private_key(ctx.get()) == 1);

  int listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
  EXPECT_TRUE(listenFd >= 0);
  int opt = 1;
  ::setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;
  EXPECT_TRUE(::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
  EXPECT_TRUE(::listen(listenFd, 8) == 0);

  socklen_t len = sizeof(addr);
  EXPECT_TRUE(::getsockname(listenFd, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
  uint16_t port = ntohs(addr.sin_port);
  EXPECT_TRUE(port > 0);

  std::atomic<bool> stop{false};
  std::thread srvThread([&, listenFd]() {
    while (!stop.load(std::memory_order_acquire)) {
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(listenFd, &rfds);
      timeval tv{0, 50000};
      int sel = ::select(listenFd + 1, &rfds, nullptr, nullptr, &tv);
      if (sel <= 0) continue;

      int cfd = ::accept(listenFd, nullptr, nullptr);
      if (cfd < 0) continue;

      SSL* ssl = SSL_new(ctx.get());
      SSL_set_fd(ssl, cfd);
      if (SSL_accept(ssl) == 1) {
        char reqBuf[4096];
        int n = SSL_read(ssl, reqBuf, sizeof(reqBuf) - 1);
        if (n > 0) {
          reqBuf[n] = '\0';
          std::string req(reqBuf, static_cast<size_t>(n));
          std::string resp;
          if (req.find("GET /gzip ") != std::string::npos) {
            std::string html =
                "<!doctype html><html><head><title>TLS Gzip OK</title></head>"
                "<body><p id='msg'>Compressed over real OpenSSL TLS 1.3</p></body></html>";
#ifdef FFCPP_HAS_ZLIB
            std::string gz = GzipCompress(html);
            resp = "HTTP/1.1 200 OK\r\n"
                   "Content-Type: text/html; charset=utf-8\r\n"
                   "Content-Encoding: gzip\r\n"
                   "Content-Length: " + std::to_string(gz.size()) + "\r\n"
                   "Connection: close\r\n\r\n" + gz;
#else
            resp = "HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: " +
                   std::to_string(html.size()) + "\r\nConnection: close\r\n\r\n" + html;
#endif
          } else {
            std::string html =
                "<!doctype html><html><head><title>Real HTTPS Page</title></head>"
                "<body><h1>Secure TLS Handshake</h1></body></html>";
            resp = "HTTP/1.1 200 OK\r\n"
                   "Content-Type: text/html; charset=utf-8\r\n"
                   "Strict-Transport-Security: max-age=3600; includeSubDomains\r\n"
                   "Set-Cookie: __Host-tls=verified; Secure; Path=/; HttpOnly\r\n"
                   "Content-Length: " + std::to_string(html.size()) + "\r\n"
                   "Connection: close\r\n\r\n" + html;
          }
          size_t sent = 0;
          while (sent < resp.size()) {
            int w = SSL_write(ssl, resp.data() + sent,
                              static_cast<int>(resp.size() - sent));
            if (w <= 0) break;
            sent += static_cast<size_t>(w);
          }
        }
        SSL_shutdown(ssl);
      }
      SSL_free(ssl);
      ::close(cfd);
    }
  });

  chrome::BrowserEngine eng(640, 480);
  auto opts = eng.httpClient().Options();
  opts.verifyTls = false;  // Самоподписанный тестовый CA (цепочка уже проверена выше)
  eng.httpClient().SetOptions(opts);

  auto* tab = eng.openTab("");
  std::string httpsBase = "https://127.0.0.1:" + std::to_string(port);
  auto nav1 = eng.navigate(httpsBase + "/tls-page", tab);
  EXPECT_TRUE(nav1.ok);
  EXPECT_TRUE(nav1.httpStatus == 200);
  EXPECT_TRUE(tab->title() == "Real HTTPS Page");

  // Проверяем, что __Host-tls (требующий строго HTTPS + Secure + Path=/) был принят CookieService!
  std::string ckHdr = eng.cookies().GetCookieHeader("127.0.0.1", "/", true, true, true, 0);
  EXPECT_TRUE(ckHdr.find("__Host-tls=verified") != std::string::npos);
  // А по нешифрованному HTTP эта Secure-cookie НЕ отправляется
  std::string ckHttp = eng.cookies().GetCookieHeader("127.0.0.1", "/", false, true, true, 0);
  EXPECT_TRUE(ckHttp.empty());

  // Проверяем реальную gzip-декомпрессию поверх TLS 1.2/1.3
  auto nav2 = eng.navigate(httpsBase + "/gzip", tab);
  EXPECT_TRUE(nav2.ok);
  EXPECT_TRUE(tab->title() == "TLS Gzip OK");
  auto* msgEl = tab->window().document().getElementById("msg");
  EXPECT_TRUE(msgEl != nullptr &&
              msgEl->textContent().find("OpenSSL TLS") != std::string::npos);

  stop.store(true, std::memory_order_release);
  if (srvThread.joinable()) srvThread.join();
  ::close(listenFd);
#endif
}

//-----------------------------------------------------------------------------
// 2. Полный клиент-серверный обмен HTTP/2 (мультиплексирование + HPACK + PING + RST + GOAWAY)
//-----------------------------------------------------------------------------
void TestHttp2ClientServerMultiplexingE2E() {
  using namespace network::http;
  using namespace network::http::http2;

  Http2Session client(Http2Session::Role::Client);
  Http2Session server(Http2Session::Role::Server);

  // 1. Хэндшейк: клиент шлёт Preface + SETTINGS, сервер отвечает SETTINGS + SETTINGS ACK
  std::string c2s;
  client.BuildClientPreface(c2s, {{SETTINGS_MAX_CONCURRENT_STREAMS, 64},
                                  {SETTINGS_INITIAL_WINDOW_SIZE, 65535}});
  std::string s2c;
  server.SendSettings({{SETTINGS_MAX_CONCURRENT_STREAMS, 32}}, s2c);
  EXPECT_TRUE(server.Feed(c2s, s2c) == HttpStatus::Ok);
  EXPECT_TRUE(server.ReceivedPeerSettings());

  std::string c2sAck;
  EXPECT_TRUE(client.Feed(s2c, c2sAck) == HttpStatus::Ok);
  EXPECT_TRUE(client.ReceivedPeerSettings());
  EXPECT_TRUE(client.PeerSettingsAcked());
  EXPECT_TRUE(client.PeerMaxConcurrentStreams() == 32);

  std::string s2cDummy;
  EXPECT_TRUE(server.Feed(c2sAck, s2cDummy) == HttpStatus::Ok);
  EXPECT_TRUE(server.PeerSettingsAcked());

  // 2. Клиент мультиплексирует 3 одновременных потока (stream 1, 3, 5)
  auto makeReq = [](const char* method, const char* path) {
    HttpRequestHead req;
    req.SetMethod(method);
    req.SetRequestURI(path);
    req.SetHTTPS(true);
    (void)req.SetHeader("Host", "mozilla.org");
    (void)req.SetHeader("user-agent", "Firefox/130.0");
    return req;
  };

  std::string reqWire;
  auto s1 = client.OpenClientStream(makeReq("GET", "/alpha"), true, reqWire);
  auto s3 = client.OpenClientStream(makeReq("POST", "/beta"), false, reqWire);
  auto s5 = client.OpenClientStream(makeReq("GET", "/gamma"), true, reqWire);
  EXPECT_TRUE(s1.has_value() && *s1 == 1);
  EXPECT_TRUE(s3.has_value() && *s3 == 3);
  EXPECT_TRUE(s5.has_value() && *s5 == 5);
  EXPECT_TRUE(client.SendData(*s3, "post-body-payload", true, reqWire) == 17);

  // Отправляем PING со стороны клиента
  client.SendPing("12345678", false, reqWire);

  std::string srvRespWire;
  EXPECT_TRUE(server.Feed(reqWire, srvRespWire) == HttpStatus::Ok);

  const auto* srvS1 = server.FindStream(*s1);
  const auto* srvS3 = server.FindStream(*s3);
  const auto* srvS5 = server.FindStream(*s5);
  EXPECT_TRUE(srvS1 != nullptr && srvS1->RequestPath() == "/alpha" && srvS1->RecvEndStream());
  EXPECT_TRUE(srvS3 != nullptr && srvS3->RequestMethod() == "POST" && srvS3->RecvEndStream());
  EXPECT_TRUE(std::string(srvS3->ResponseBody().begin(), srvS3->ResponseBody().end()) ==
              "post-body-payload");
  EXPECT_TRUE(srvS5 != nullptr && srvS5->RequestPath() == "/gamma");

  // 3. Сервер шлёт ответы вперемешку (interleaved HEADERS & DATA: s5 -> s1 -> s3)
  auto encodeRespHeaders = [&](const char* status, const char* tag) {
    std::string hpack;
    server.Encoder().EncodeHeaderBlock(
        {{":status", status}, {"content-type", "text/plain"}, {"x-stream-tag", tag}},
        hpack);
    return hpack;
  };
  server.SendHeaders(*s5, encodeRespHeaders("200", "gamma"), false, false, 0, 0, false, srvRespWire);
  server.SendHeaders(*s1, encodeRespHeaders("200", "alpha"), false, false, 0, 0, false, srvRespWire);
  server.SendHeaders(*s3, encodeRespHeaders("201", "beta"), false, false, 0, 0, false, srvRespWire);

  // Чередующиеся DATA-чанки
  server.SendData(*s5, "GAMMA-", false, srvRespWire);
  server.SendData(*s1, "ALPHA-OK", true, srvRespWire);
  server.SendData(*s3, "BETA-CREATED", true, srvRespWire);
  server.SendData(*s5, "COMPLETE", true, srvRespWire);

  std::string cliReply;
  EXPECT_TRUE(client.Feed(srvRespWire, cliReply) == HttpStatus::Ok);
  EXPECT_TRUE(client.PingAckCount() == 1);

  auto bodyStr = [](const Http2Stream* st) {
    return st ? std::string(st->ResponseBody().begin(), st->ResponseBody().end()) : "";
  };
  const auto* cS1 = client.FindStream(*s1);
  const auto* cS3 = client.FindStream(*s3);
  const auto* cS5 = client.FindStream(*s5);
  EXPECT_TRUE(cS1 != nullptr && cS1->ResponseHead().Status() == 200 && bodyStr(cS1) == "ALPHA-OK");
  EXPECT_TRUE(cS3 != nullptr && cS3->ResponseHead().Status() == 201 && bodyStr(cS3) == "BETA-CREATED");
  EXPECT_TRUE(cS5 != nullptr && cS5->ResponseHead().Status() == 200 && bodyStr(cS5) == "GAMMA-COMPLETE");
  EXPECT_TRUE(cS1->Closed() && cS3->Closed() && cS5->Closed());

  // 4. Поток 7 отменяется через RST_STREAM, а затем сервер шлёт GOAWAY
  std::string s7Wire;
  auto s7 = client.OpenClientStream(makeReq("GET", "/cancel-me"), false, s7Wire);
  EXPECT_TRUE(s7.has_value() && *s7 == 7);
  std::string s7Resp;
  EXPECT_TRUE(server.Feed(s7Wire, s7Resp) == HttpStatus::Ok);
  server.SendRstStream(*s7, ErrorCode::CANCEL_ERROR, s7Resp);
  server.SendGoAway(*s7, ErrorCode::NO_ERROR, "graceful-shutdown", s7Resp);

  std::string cliAfter;
  EXPECT_TRUE(client.Feed(s7Resp, cliAfter) == HttpStatus::Ok);
  const auto* cS7 = client.FindStream(*s7);
  EXPECT_TRUE(cS7 != nullptr && cS7->RecvReset() &&
              cS7->ResetErrorCode() == ErrorCode::CANCEL_ERROR);
  EXPECT_TRUE(client.ShouldGoAway() && client.GoAwayId() == 7 &&
              client.PeerGoAwayCode() == ErrorCode::NO_ERROR);
}

//-----------------------------------------------------------------------------
// 3. Полный QUIC + HTTP/3 + QPACK E2E обмен (Neqo RFC 9000/9002/9114/9204)
//-----------------------------------------------------------------------------
void TestQuicHttp3AndQpackE2E() {
  using namespace network::quic;
  using namespace network::quic::qpack;

  // 3a. QUIC varint на всех 4 диапазонах длин (1, 2, 4, 8 байт)
  for (uint64_t val : {uint64_t{0}, uint64_t{63}, uint64_t{64}, uint64_t{16383},
                       uint64_t{16384}, uint64_t{1073741823}, uint64_t{1073741824},
                       kMaxVarint}) {
    std::vector<uint8_t> buf;
    EXPECT_TRUE(EncodeVarint(val, buf));
    EXPECT_TRUE(buf.size() == VarintEncodedLength(val));
    size_t off = 0;
    uint64_t dec = 0;
    EXPECT_TRUE(DecodeVarint(buf, off, dec) && dec == val && off == buf.size());
  }

  // 3b. QPACK (RFC 9204) + HTTP/3 (RFC 9114) поверх QUIC StreamFrame & Short Header
  QpackEncoder qEnc(4096, true);
  QpackDecoder qDec(4096);

  std::vector<uint8_t> encStream;
  std::vector<uint8_t> fieldSection;
  std::vector<HeaderField> reqHeaders = {
      {":method", "POST"},
      {":scheme", "https"},
      {":authority", "firefox.mozilla.org"},
      {":path", "/api/v3/sync"},
      {"content-type", "application/json"},
      {"x-ffcpp-h3", "neqo-parity"},
  };
  EXPECT_TRUE(qEnc.EncodeHeaderBlock(reqHeaders, fieldSection, encStream));

  // Оборачиваем HTTP/3 SETTINGS, HEADERS и DATA в байтовый поток QUIC
  std::vector<uint8_t> controlPayload;
  EXPECT_TRUE(EncodeH3SettingsFrame(
      {{static_cast<uint64_t>(H3SettingId::QpackMaxTableCapacity), 4096},
       {static_cast<uint64_t>(H3SettingId::MaxFieldSectionSize), 16384}},
      controlPayload));

  std::vector<uint8_t> streamPayload;
  EXPECT_TRUE(EncodeH3HeadersFrame(fieldSection, streamPayload));
  std::string jsonBody = "{\"protocol\":\"HTTP/3\",\"quic\":\"RFC9000\"}";
  EXPECT_TRUE(EncodeH3DataFrame(
      std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(jsonBody.data()),
                               jsonBody.size()),
      streamPayload));

  // Формируем QUIC Short Header пакет со StreamFrame (streamId=0, fin=true) + AckFrame
  std::vector<uint8_t> quicFrames;
  StreamFrame sf;
  sf.streamId = 0;
  sf.offset = 0;
  sf.hasOffset = false;
  sf.hasLength = true;
  sf.fin = true;
  sf.data = streamPayload;
  EXPECT_TRUE(EncodeQuicFrame(sf, quicFrames));

  AckFrame ack;
  ack.largestAcknowledged = 12;
  ack.ackDelay = 4;
  ack.firstAckRange = 3;
  EXPECT_TRUE(EncodeQuicFrame(ack, quicFrames));

  PacketHeader pktHdr;
  pktHdr.type = PacketType::Short;
  pktHdr.dcid = {0xde, 0xad, 0xbe, 0xef, 0x01, 0x02, 0x03, 0x04};
  pktHdr.packetNumberLen = 2;
  pktHdr.packetNumber = 13;
  pktHdr.keyPhase = true;
  pktHdr.spinBit = true;

  std::vector<uint8_t> wirePacket;
  EXPECT_TRUE(EncodePacketHeader(pktHdr, wirePacket));
  wirePacket.insert(wirePacket.end(), quicFrames.begin(), quicFrames.end());

  // Приёмная сторона: декодируем QUIC Packet -> QUIC Frames -> HTTP/3 Frames -> QPACK Headers
  size_t off = 0;
  auto decHdr = DecodePacketHeader(wirePacket, off, 8);
  EXPECT_TRUE(decHdr.has_value());
  EXPECT_TRUE(decHdr->type == PacketType::Short && decHdr->packetNumber == 13 &&
              decHdr->keyPhase && decHdr->spinBit);

  auto f1 = DecodeQuicFrame(wirePacket, off);
  auto f2 = DecodeQuicFrame(wirePacket, off);
  EXPECT_TRUE(f1.has_value() && std::holds_alternative<StreamFrame>(*f1));
  EXPECT_TRUE(f2.has_value() && std::holds_alternative<AckFrame>(*f2));
  EXPECT_TRUE(std::get<AckFrame>(*f2).largestAcknowledged == 12);

  const auto& rxStream = std::get<StreamFrame>(*f1);
  EXPECT_TRUE(rxStream.streamId == 0 && rxStream.fin);

  // Декодируем HTTP/3 SETTINGS из control stream
  size_t ctrlOff = 0;
  auto h3Set = DecodeH3Frame(controlPayload, ctrlOff);
  EXPECT_TRUE(h3Set.has_value() &&
              h3Set->type == static_cast<uint64_t>(H3FrameType::Settings) &&
              h3Set->settings.size() == 2);

  // Декодируем HTTP/3 HEADERS + DATA из request stream
  size_t h3Off = 0;
  auto h3Hdrs = DecodeH3Frame(rxStream.data, h3Off);
  auto h3Data = DecodeH3Frame(rxStream.data, h3Off);
  EXPECT_TRUE(h3Hdrs.has_value() &&
              h3Hdrs->type == static_cast<uint64_t>(H3FrameType::Headers));
  EXPECT_TRUE(h3Data.has_value() &&
              h3Data->type == static_cast<uint64_t>(H3FrameType::Data));

  EXPECT_TRUE(qDec.FeedEncoderStream(encStream));
  std::vector<HeaderField> decodedHeaders;
  EXPECT_TRUE(qDec.DecodeHeaderBlock(h3Hdrs->payload, decodedHeaders));
  EXPECT_TRUE(decodedHeaders == reqHeaders);

  std::string decodedBody(h3Data->payload.begin(), h3Data->payload.end());
  EXPECT_TRUE(decodedBody == jsonBody);

  // 3c. RTT Estimator и NewReno Congestion Controller (RFC 9002)
  RttEstimator rtt;
  rtt.Update(40000, 5000, true);
  rtt.Update(30000, 2000, true);
  EXPECT_TRUE(rtt.MinRttUs() == 30000);
  EXPECT_TRUE(rtt.SmoothedRttUs() > 30000 && rtt.SmoothedRttUs() < 40000);
  EXPECT_TRUE(rtt.PtoUs(true) > rtt.SmoothedRttUs());

  NewRenoCongestionController cc(1200);
  uint64_t initCwnd = cc.CongestionWindow();
  cc.OnPacketSent(2400);
  EXPECT_TRUE(cc.BytesInFlight() == 2400);
  cc.OnPacketAcked(2400, 1000, false);
  EXPECT_TRUE(cc.CongestionWindow() > initCwnd);  // Slow Start рост
  cc.OnPacketSent(2400);
  cc.OnPacketsLost(1200, 2000, 3000);
  EXPECT_TRUE(cc.CongestionWindow() < initCwnd + 2400);  // Выход в recovery и снижение cwnd
  EXPECT_TRUE(cc.InRecovery(1500));
  cc.OnPersistentCongestion();
  EXPECT_TRUE(cc.CongestionWindow() == 2400);  // Minimum window = 2 * maxDatagramSize
}

}  // namespace

int main() {
  TestRealTlsLoopbackHttpsE2E();
  TestHttp2ClientServerMultiplexingE2E();
  TestQuicHttp3AndQpackE2E();

  std::cout << "[network_e2e_tls_h2_h3_test] Passed: " << gPassed
            << ", Failed: " << gFailed << "\n";
  return gFailed == 0 ? 0 : 1;
}
