/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Набор автономных модульных и интеграционных тестов для подсистем
// network/http и network/websocket.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#ifdef FFCPP_HAS_ZLIB
#include <zlib.h>
#endif

#include "network/http/chunked_decoder.hpp"
#include "network/http/hpack.hpp"
#include "network/http/http2.hpp"
#include "network/http/http_client.hpp"
#include "network/http/http_head.hpp"
#include "network/http/http_header_array.hpp"
#include "network/websocket/websocket.hpp"

namespace {

int gFailures = 0;
int gChecks = 0;

void CheckImpl(bool cond, const char* expr, const char* file, int line) {
  ++gChecks;
  if (!cond) {
    ++gFailures;
    std::cerr << "FAIL: " << expr << " (" << file << ":" << line << ")\n";
  }
}

#define EXPECT(cond) CheckImpl((cond), #cond, __FILE__, __LINE__)
#define EXPECT_EQ(a, b) CheckImpl((a) == (b), #a " == " #b, __FILE__, __LINE__)

std::vector<uint8_t> HexBytes(std::string_view hex) {
  std::vector<uint8_t> out;
  auto val = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  };
  int hi = -1;
  for (char c : hex) {
    if (c == ' ' || c == '\n' || c == '\t' || c == '\r') continue;
    int v = val(c);
    if (v < 0) continue;
    if (hi < 0) {
      hi = v;
    } else {
      out.push_back(static_cast<uint8_t>((hi << 4) | v));
      hi = -1;
    }
  }
  return out;
}

[[maybe_unused]] std::string BytesToString(const std::vector<uint8_t>& v) {
  return std::string(reinterpret_cast<const char*>(v.data()), v.size());
}

//-----------------------------------------------------------------------------
// 1. Тесты HttpHeaderArray
//-----------------------------------------------------------------------------

void TestHttpHeaderArray() {
  using namespace network::http;

  // Регистронезависимый поиск и объединение стандартных заголовков через ", ".
  HttpHeaderArray arr;
  EXPECT(Succeeded(arr.SetHeaderFromNet(headers::Cache_Control, "Cache-Control",
                                        "no-cache", true)));
  EXPECT(Succeeded(arr.SetHeaderFromNet(headers::Cache_Control, "cache-control",
                                        "max-age=60", true)));
  EXPECT(arr.HasHeaderValue(headers::Cache_Control, "no-cache"));
  EXPECT(arr.HasHeaderValue(headers::Cache_Control, "max-age=60"));
  EXPECT_EQ(std::string(arr.PeekHeader(headers::Cache_Control)),
            "no-cache, max-age=60");

  // Singleton заголовки перезаписывают предыдущее значение при SetHeader.
  EXPECT(Succeeded(arr.SetHeader("Content-Type", "text/plain", false,
                                 HttpHeaderArray::HeaderVariety::eVarietyRequestOverride)));
  EXPECT(Succeeded(arr.SetHeader("content-type", "application/json", false,
                                 HttpHeaderArray::HeaderVariety::eVarietyRequestOverride)));
  EXPECT_EQ(std::string(arr.PeekHeader(headers::Content_Type)),
            "application/json");

  // Одинаковые дубли Content-Length допустимы, разные -> CorruptedContent.
  HttpHeaderArray clArr;
  EXPECT(Succeeded(clArr.SetHeaderFromNet(headers::Content_Length,
                                          "Content-Length", "42", true)));
  EXPECT(Succeeded(clArr.SetHeaderFromNet(headers::Content_Length,
                                          "Content-Length", "42, 42", true)));
  EXPECT_EQ(clArr.SetHeaderFromNet(headers::Content_Length, "Content-Length",
                                   "99", true),
            HttpStatus::CorruptedContent);

  // Дубли Location с разными значениями -> CorruptedContent.
  HttpHeaderArray locArr;
  EXPECT(Succeeded(locArr.SetHeaderFromNet(headers::Location, "Location",
                                           "/a", true)));
  EXPECT_EQ(locArr.SetHeaderFromNet(headers::Location, "Location", "/b", true),
            HttpStatus::CorruptedContent);

  // Set-Cookie и WWW-Authenticate разделяются '\n', а не ", ".
  HttpHeaderArray cookieArr;
  EXPECT(Succeeded(cookieArr.SetHeaderFromNet(headers::Set_Cookie, "Set-Cookie",
                                              "a=1", true)));
  EXPECT(Succeeded(cookieArr.SetHeaderFromNet(headers::Set_Cookie, "Set-Cookie",
                                              "b=2", true)));
  EXPECT_EQ(std::string(cookieArr.PeekHeader(headers::Set_Cookie)), "a=1\nb=2");

  // STS: обрабатывается только первый заголовок, последующие игнорируются.
  HttpHeaderArray stsArr;
  EXPECT(Succeeded(stsArr.SetHeaderFromNet(headers::Strict_Transport_Security,
                                           "Strict-Transport-Security",
                                           "max-age=31536000", true)));
  EXPECT(Succeeded(stsArr.SetHeaderFromNet(headers::Strict_Transport_Security,
                                           "Strict-Transport-Security",
                                           "max-age=1", true)));
  EXPECT_EQ(std::string(stsArr.PeekHeader(headers::Strict_Transport_Security)),
            "max-age=31536000");

  // Отклонение CRLF-инъекций, NUL и недопустимых имён заголовков.
  HttpHeaderArray badArr;
  EXPECT_EQ(badArr.SetHeader("X-Test", "val\r\nInjected: 1", false,
                             HttpHeaderArray::HeaderVariety::eVarietyRequestOverride),
            HttpStatus::IllegalValue);
  EXPECT_EQ(badArr.SetHeader("X-Test", "val\nInjected: 1", false,
                             HttpHeaderArray::HeaderVariety::eVarietyRequestOverride),
            HttpStatus::IllegalValue);
  EXPECT_EQ(badArr.SetHeader("X-Test", std::string_view("a\0b", 3), false,
                             HttpHeaderArray::HeaderVariety::eVarietyRequestOverride),
            HttpStatus::IllegalValue);
  EXPECT_EQ(badArr.SetHeader("Bad Header:Name", "v", false,
                             HttpHeaderArray::HeaderVariety::eVarietyRequestOverride),
            HttpStatus::IllegalValue);
  EXPECT(!HttpHeaderArray::ParseHeaderLine("Bad Name: value"));
  EXPECT(!HttpHeaderArray::ParseHeaderLine("NoColonLine"));
  EXPECT(!HttpHeaderArray::ParseHeaderLine("X-CR: val\r\nEvil: 1"));
  EXPECT_EQ(badArr.Count(), size_t(0));

  // Flatten с pruneProxyHeaders и pruneTransients.
  HttpHeaderArray flatArr;
  EXPECT(Succeeded(flatArr.SetHeader("Proxy-Authorization", "Basic abc", false,
                                     HttpHeaderArray::HeaderVariety::eVarietyRequestOverride)));
  EXPECT(Succeeded(flatArr.SetHeader("Connection", "close", false,
                                     HttpHeaderArray::HeaderVariety::eVarietyResponse)));
  EXPECT(Succeeded(flatArr.SetHeader("X-Keep", "yes", false,
                                     HttpHeaderArray::HeaderVariety::eVarietyResponse)));
  std::string wire;
  flatArr.Flatten(wire, /*pruneProxyHeaders=*/true, /*pruneTransients=*/false);
  EXPECT(wire.find("Proxy-Authorization") == std::string::npos);
  EXPECT(wire.find("Connection: close\r\n") != std::string::npos);
  EXPECT(wire.find("X-Keep: yes\r\n") != std::string::npos);

  wire.clear();
  flatArr.Flatten(wire, /*pruneProxyHeaders=*/false, /*pruneTransients=*/true);
  EXPECT(wire.find("Connection: close") == std::string::npos);
  EXPECT(wire.find("X-Keep: yes\r\n") != std::string::npos);

  // VisitHeaders с фильтрами.
  HttpHeaderArray visArr;
  EXPECT(Succeeded(visArr.SetHeader("X-Def", "1", false,
                                    HttpHeaderArray::HeaderVariety::eVarietyRequestDefault)));
  EXPECT(Succeeded(visArr.SetHeader("X-Ovr", "2", false,
                                    HttpHeaderArray::HeaderVariety::eVarietyRequestOverride)));
  int allCount = 0;
  int skipDefCount = 0;
  EXPECT(Succeeded(visArr.VisitHeaders(
      HttpHeaderArray::VisitorFilter::eFilterAll,
      [&](std::string_view, std::string_view) {
        ++allCount;
        return HttpStatus::Ok;
      })));
  EXPECT(Succeeded(visArr.VisitHeaders(
      HttpHeaderArray::VisitorFilter::eFilterSkipDefault,
      [&](std::string_view, std::string_view) {
        ++skipDefCount;
        return HttpStatus::Ok;
      })));
  EXPECT_EQ(allCount, 2);
  EXPECT_EQ(skipDefCount, 1);
}

//-----------------------------------------------------------------------------
// 2. Тесты HttpResponseHead и HttpRequestHead
//-----------------------------------------------------------------------------

void TestHttpHead() {
  using namespace network::http;

  // Стандартный ответ HTTP/1.1.
  HttpResponseHead head;
  std::string raw =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: text/html; charset=UTF-8\r\n"
      "Content-Length: 1234\r\n"
      "Content-Encoding: gzip\r\n"
      "Transfer-Encoding: chunked\r\n"
      "Cache-Control: public, max-age=3600, stale-while-revalidate=60\r\n"
      "Connection: keep-alive\r\n"
      "Location: https://example.org/next\r\n"
      "\r\n";
  // Подаём инкрементально по 3 байта за раз.
  for (size_t i = 0; i < raw.size(); i += 3) {
    EXPECT(Succeeded(head.ParseHeaderBlock(std::string_view(raw).substr(i, 3))));
  }
  EXPECT(head.HeadersComplete());
  EXPECT_EQ(head.Version(), HttpVersion::V1_1);
  EXPECT_EQ(head.Status(), uint16_t(200));
  EXPECT_EQ(head.StatusText(), "OK");
  EXPECT_EQ(head.ContentLength(), int64_t(1234));
  EXPECT(head.IsChunked());
  EXPECT_EQ(head.ContentEncoding(), "gzip");
  EXPECT_EQ(head.ContentType(), "text/html");
  EXPECT_EQ(head.Charset(), "utf-8");
  EXPECT_EQ(head.Location(), "https://example.org/next");
  EXPECT(head.Public());
  EXPECT(!head.Private());
  EXPECT(!head.NoStore());
  EXPECT(!head.NoCache());
  EXPECT(head.MaxAge().has_value() && *head.MaxAge() == 3600u);
  EXPECT(head.HasKeepAlive());
  EXPECT(!head.MustValidate());

  // Статусная строка без reason-phrase.
  HttpResponseHead noReason;
  EXPECT(Succeeded(noReason.ParseHeaderBlock(
      "HTTP/1.1 204\r\nContent-Length: 0\r\n\r\n")));
  EXPECT_EQ(noReason.Version(), HttpVersion::V1_1);
  EXPECT_EQ(noReason.Status(), uint16_t(204));
  EXPECT_EQ(noReason.StatusText(), "");

  // Свёрнутые (folded) многострочные заголовки.
  HttpResponseHead folded;
  EXPECT(Succeeded(folded.ParseHeaderBlock(
      "HTTP/1.1 200 OK\r\nX-Long: part1\r\n  part2\r\n\tpart3\r\n\r\n")));
  std::string longVal;
  EXPECT(Succeeded(folded.GetHeader(HeaderAtom("X-Long"), longVal)));
  EXPECT_EQ(longVal, "part1 part2 part3");

  // Невалидная статусная строка (> 3 цифр или мусор).
  HttpResponseHead badCode;
  EXPECT(!Succeeded(badCode.ParseStatusLine("HTTP/1.1 2000 OK")));
  EXPECT(!Succeeded(badCode.ParseStatusLine("HTTP/1.1 abc OK")));

  // HTTP/0.9 fallback (данные без статусной строки).
  HttpResponseHead http09;
  EXPECT(Succeeded(http09.ParseHeaderBlock("Hello HTTP/0.9 body")));
  EXPECT_EQ(http09.Version(), HttpVersion::V0_9);
  EXPECT_EQ(http09.Status(), uint16_t(200));
  EXPECT(http09.HeadersComplete());

  // NoStore / NoCache / MustValidate / ExpiresInPast.
  HttpResponseHead noStore;
  EXPECT(Succeeded(noStore.ParseHeaderBlock(
      "HTTP/1.1 200 OK\r\nCache-Control: no-store, no-cache\r\n\r\n")));
  EXPECT(noStore.NoStore());
  EXPECT(noStore.NoCache());
  EXPECT(noStore.MustValidate());

  HttpResponseHead pragmaNoCache;
  EXPECT(Succeeded(pragmaNoCache.ParseHeaderBlock(
      "HTTP/1.1 200 OK\r\nPragma: no-cache\r\n\r\n")));
  EXPECT(pragmaNoCache.NoCache());
  EXPECT(pragmaNoCache.MustValidate());

  HttpResponseHead expiresPast;
  EXPECT(Succeeded(expiresPast.ParseHeaderBlock(
      "HTTP/1.1 200 OK\r\n"
      "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
      "Expires: Sat, 05 Nov 1994 08:49:37 GMT\r\n\r\n")));
  EXPECT(expiresPast.ExpiresInPast());
  EXPECT(expiresPast.MustValidate());

  // HTTP/1.0 без Connection: keep-alive -> HasKeepAlive() == false.
  HttpResponseHead http10;
  EXPECT(Succeeded(http10.ParseHeaderBlock("HTTP/1.0 200 OK\r\n\r\n")));
  EXPECT_EQ(http10.Version(), HttpVersion::V1_0);
  EXPECT(!http10.HasKeepAlive());

  // Флаттенинг HttpResponseHead.
  HttpResponseHead flatHead;
  EXPECT(Succeeded(flatHead.ParseHeaderBlock(
      "HTTP/1.1 404 Not Found\r\nContent-Length: 9\r\nX-Test: ok\r\n\r\n")));
  std::string flatBuf;
  flatHead.Flatten(flatBuf, false);
  EXPECT(flatBuf.find("HTTP/1.1 404 Not Found\r\n") == 0);
  EXPECT(flatBuf.find("Content-Length: 9\r\n") != std::string::npos);
  EXPECT(flatBuf.find("X-Test: ok\r\n") != std::string::npos);

  // HttpRequestHead.
  HttpRequestHead req;
  req.SetMethod("POST");
  req.SetRequestURI("https://example.com/api/v1?x=1");
  req.SetPath("/api/v1?x=1");
  req.SetVersion(HttpVersion::V1_1);
  req.SetHTTPS(true);
  req.SetOrigin("https", "example.com", 443);
  EXPECT(req.IsPost());
  EXPECT(!req.IsSafeMethod());
  EXPECT_EQ(req.Origin(), "https://example.com:443");
  EXPECT(Succeeded(req.SetHeader("Host", "example.com")));
  EXPECT(Succeeded(req.SetHeader("Content-Length", "5")));
  std::string reqWire;
  req.Flatten(reqWire, false);
  EXPECT(reqWire.find("POST /api/v1?x=1 HTTP/1.1\r\n") == 0);
  EXPECT(reqWire.find("Host: example.com\r\n") != std::string::npos);
  EXPECT(reqWire.find("Content-Length: 5\r\n") != std::string::npos);
  reqWire.clear();
  req.FlattenComplete(reqWire, false);
  EXPECT(reqWire.size() >= 4 &&
         reqWire.substr(reqWire.size() - 4) == "\r\n\r\n");
}

//-----------------------------------------------------------------------------
// 3. Тесты ChunkedDecoder
//-----------------------------------------------------------------------------

void TestChunkedDecoder() {
  using namespace network::http;

  // Побайтовое потоковое декодирование с расширениями и trailer-заголовками.
  const std::string encoded =
      "5;ext=foo;bar=\"baz\"\r\n"
      "Hello\r\n"
      "1\r\n"
      " \r\n"
      "6;chunk-ext\r\n"
      "World!\r\n"
      "0\r\n"
      "X-Trailer: trailer-value\r\n"
      "\r\n";

  ChunkedDecoder dec(ChunkedDecoder::Connection::Direct, true);
  std::string decoded;
  for (char ch : encoded) {
    EXPECT(!dec.ReachedEOF());
    EXPECT(Succeeded(dec.Feed(std::string_view(&ch, 1), decoded)));
  }
  EXPECT(dec.ReachedEOF());
  EXPECT_EQ(decoded, "Hello World!");
  EXPECT(dec.Trailers() != nullptr);
  std::string trailerVal;
  EXPECT(Succeeded(dec.Trailers()->GetHeader(HeaderAtom("X-Trailer"),
                                             trailerVal)));
  EXPECT_EQ(trailerVal, "trailer-value");

  // Переполнение 32-битного размера chunk отвергается.
  ChunkedDecoder overflowDec;
  std::string out;
  EXPECT(!Succeeded(overflowDec.Feed("100000000\r\nabcd\r\n", out)));
  EXPECT(!ChunkedDecoder::ParseChunkSize("fffffffff", true).has_value());
  EXPECT(!ChunkedDecoder::ParseChunkSize(" 5", true).has_value());
  EXPECT_EQ(ChunkedDecoder::ParseChunkSize("1a ; ext=1", true).value(), 26u);
  // Управляющий символ в расширении при strict=true отвергается.
  EXPECT(!ChunkedDecoder::ParseChunkSize("5;\x01", true).has_value());
  // Проверка bare LF при requireCRLF=true.
  ChunkedDecoder strictDec(ChunkedDecoder::Connection::Direct, true);
  out.clear();
  EXPECT(!Succeeded(strictDec.Feed("5\nHello\r\n0\r\n\r\n", out)));
  // Тот же вход с requireCRLF=false принимается.
  ChunkedDecoder lenientDec(ChunkedDecoder::Connection::Direct, false);
  out.clear();
  EXPECT(Succeeded(lenientDec.Feed("5\nHello\r\n0\r\n\r\n", out)));
  EXPECT_EQ(out, "Hello");
  EXPECT(lenientDec.SawBareLF());
}

//-----------------------------------------------------------------------------
// 4. Тесты HPACK (RFC 7541 C.1 .. C.6)
//-----------------------------------------------------------------------------

void TestHpack() {
  using namespace network::http::hpack;

  // C.1.1: 10 в 5-битном префиксе -> 0x0a
  {
    std::string enc;
    EncodeInteger(5, 10, enc);
    std::vector<uint8_t> encBytes(enc.begin(), enc.end());
    EXPECT_EQ(encBytes, HexBytes("0a"));
    auto bytes = HexBytes("0a");
    uint64_t val = 999;
    size_t off = 0;
    EXPECT(DecodeInteger(bytes.data(), bytes.size(), off, 5, val));
    EXPECT_EQ(val, uint64_t(10));
    EXPECT_EQ(off, size_t(1));
  }
  // C.1.2: 1337 в 5-битном префиксе -> 1f 9a 0a
  {
    std::string enc;
    EncodeInteger(5, 1337, enc);
    std::vector<uint8_t> encBytes(enc.begin(), enc.end());
    EXPECT_EQ(encBytes, HexBytes("1f 9a 0a"));
    auto bytes = HexBytes("1f 9a 0a");
    uint64_t val = 0;
    size_t off = 0;
    EXPECT(DecodeInteger(bytes.data(), bytes.size(), off, 5, val));
    EXPECT_EQ(val, uint64_t(1337));
    EXPECT_EQ(off, size_t(3));
  }
  // C.1.3: 42 в 8-битном префиксе -> 2a
  {
    std::string enc;
    EncodeInteger(8, 42, enc);
    std::vector<uint8_t> encBytes(enc.begin(), enc.end());
    EXPECT_EQ(encBytes, HexBytes("2a"));
    auto bytes = HexBytes("2a");
    uint64_t val = 0;
    size_t off = 0;
    EXPECT(DecodeInteger(bytes.data(), bytes.size(), off, 8, val));
    EXPECT_EQ(val, uint64_t(42));
  }

  // Проверка Хаффмана (включая валидацию padding и EOS).
  {
    auto huff = HexBytes("f1e3c2e5f23a6ba0ab90f4ff");
    std::string decoded;
    EXPECT(HuffmanDecode(huff.data(), huff.size(), decoded));
    EXPECT_EQ(decoded, std::string("www.example.com"));
  }
  std::string dummy;
  // Некорректный паддинг (не все единицы в хвосте) должен отвергаться.
  auto badPad = HexBytes("f1e3c2e5f23a6ba0ab90f4fe");
  EXPECT(!HuffmanDecode(badPad.data(), badPad.size(), dummy));
  // Полный символ EOS (30 единиц) недопустим.
  auto eosBytes = HexBytes("ffffffff");
  EXPECT(!HuffmanDecode(eosBytes.data(), eosBytes.size(), dummy));

  // C.6.1 First response with Huffman coding (table size 256).
  {
    HpackDecoder dec(256);
    HpackDecoder::DecodeResult res;
    auto bytes = HexBytes("488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3");
    EXPECT(dec.DecodeHeaderBlock(bytes.data(), bytes.size(), res));
    EXPECT(!res.compressionError && !res.streamError);
    EXPECT_EQ(res.headers.size(), size_t(4));
    EXPECT_EQ(res.headers[0].name, ":status");
    EXPECT_EQ(res.headers[0].value, "302");
    EXPECT_EQ(res.headers[1].name, "cache-control");
    EXPECT_EQ(res.headers[1].value, "private");
    EXPECT_EQ(res.headers[2].name, "date");
    EXPECT_EQ(res.headers[2].value, "Mon, 21 Oct 2013 20:13:21 GMT");
    EXPECT_EQ(res.headers[3].name, "location");
    EXPECT_EQ(res.headers[3].value, "https://www.example.com");
    EXPECT_EQ(dec.Table().Count(), size_t(4));
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));
  }

  // C.6.2 Second response on same decoder (indexed references c1 c0 bf).
  {
    HpackDecoder dec(256);
    HpackDecoder::DecodeResult r1;
    auto b1 = HexBytes(
        "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r1));

    HpackDecoder::DecodeResult r2;
    auto b2 = HexBytes("4883640effc1c0bf");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r2));
    EXPECT_EQ(r2.headers.size(), size_t(4));
    EXPECT_EQ(r2.headers[0].name, ":status");
    EXPECT_EQ(r2.headers[0].value, "307");
    EXPECT_EQ(r2.headers[1].name, "cache-control");
    EXPECT_EQ(r2.headers[1].value, "private");
    EXPECT_EQ(r2.headers[2].name, "date");
    EXPECT_EQ(r2.headers[2].value, "Mon, 21 Oct 2013 20:13:21 GMT");
    EXPECT_EQ(r2.headers[3].name, "location");
    EXPECT_EQ(r2.headers[3].value, "https://www.example.com");
    EXPECT_EQ(dec.Table().Count(), size_t(4));
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));
  }

  // C.6.3 Third response on same decoder (:status: 200, gzip, set-cookie).
  {
    HpackDecoder dec(256);
    HpackDecoder::DecodeResult r;
    auto b1 = HexBytes(
        "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r));
    auto b2 = HexBytes("4883640effc1c0bf");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r));
    auto b3 = HexBytes(
        "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007");
    EXPECT(dec.DecodeHeaderBlock(b3.data(), b3.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(6));
    EXPECT_EQ(r.headers[0].name, ":status");
    EXPECT_EQ(r.headers[0].value, "200");
    EXPECT_EQ(r.headers[4].name, "content-encoding");
    EXPECT_EQ(r.headers[4].value, "gzip");
    EXPECT_EQ(r.headers[5].name, "set-cookie");
    EXPECT_EQ(r.headers[5].value,
              "foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1");
    EXPECT_EQ(dec.Table().Count(), size_t(3));
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(215));
  }

  // C.3.1 / C.3.2 / C.3.3 Request sequence without Huffman.
  {
    HpackDecoder dec;
    HpackDecoder::DecodeResult r;
    auto b1 = HexBytes("828684410f7777772e6578616d706c652e636f6d");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(r.method, "GET");
    EXPECT_EQ(r.scheme, "http");
    EXPECT_EQ(r.path, "/");
    EXPECT_EQ(r.host, "www.example.com");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(57));

    auto b2 = HexBytes("828684be58086e6f2d6361636865");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(5));
    EXPECT_EQ(r.headers[4].name, "cache-control");
    EXPECT_EQ(r.headers[4].value, "no-cache");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(110));

    auto b3 = HexBytes(
        "828785bf400a637573746f6d2d6b65790c637573746f6d2d76616c7565");
    EXPECT(dec.DecodeHeaderBlock(b3.data(), b3.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(5));
    EXPECT_EQ(r.scheme, "https");
    EXPECT_EQ(r.path, "/index.html");
    EXPECT_EQ(r.headers[4].name, "custom-key");
    EXPECT_EQ(r.headers[4].value, "custom-value");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(164));
  }

  // C.4.1 / C.4.2 / C.4.3 Request sequence WITH Huffman.
  {
    HpackDecoder dec;
    HpackDecoder::DecodeResult r;
    auto b1 = HexBytes("828684418cf1e3c2e5f23a6ba0ab90f4ff");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(r.method, "GET");
    EXPECT_EQ(r.scheme, "http");
    EXPECT_EQ(r.path, "/");
    EXPECT_EQ(r.host, "www.example.com");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(57));

    auto b2 = HexBytes("828684be5886a8eb10649cbf");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(5));
    EXPECT_EQ(r.headers[4].name, "cache-control");
    EXPECT_EQ(r.headers[4].value, "no-cache");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(110));

    auto b3 = HexBytes(
        "828785bf408825a849e95ba97d7f8925a849e95bb8e8b4bf");
    EXPECT(dec.DecodeHeaderBlock(b3.data(), b3.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(5));
    EXPECT_EQ(r.scheme, "https");
    EXPECT_EQ(r.path, "/index.html");
    EXPECT_EQ(r.headers[4].name, "custom-key");
    EXPECT_EQ(r.headers[4].value, "custom-value");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(164));
  }

  // C.5.1 / C.5.2 / C.5.3 Response sequence without Huffman.
  {
    HpackDecoder dec(256);
    HpackDecoder::DecodeResult r;
    auto b1 = HexBytes(
        "4803333032580770726976617465611d4d6f6e2c203231204f637420323031352032303a31333a323120474d546e1768747470733a2f2f7777772e6578616d706c652e636f6d");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));

    auto b2 = HexBytes("4803333037c1c0bf");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(r.headers[0].value, "307");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));

    auto b3 = HexBytes(
        "88c1611d4d6f6e2c203231204f637420323031352032303a31333a323220474d54c05a04677a69707738666f6f3d4153444a4b48514b425a584f5157454f50495541585157454f49553b206d61782d6167653d333630303b2076657273696f6e3d31");
    EXPECT(dec.DecodeHeaderBlock(b3.data(), b3.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(6));
    EXPECT_EQ(r.headers[5].name, "set-cookie");
    EXPECT_EQ(r.headers[5].value,
              "foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(215));
  }

  // C.6.1 / C.6.2 / C.6.3 Response sequence WITH Huffman.
  {
    HpackDecoder dec(256);
    HpackDecoder::DecodeResult r;
    auto b1 = HexBytes(
        "488264025885aec3771a4b6196d07abe941054d444a8200595040b8166e082a62d1bff6e919d29ad171863c78f0b97c8e9ae82ae43d3");
    EXPECT(dec.DecodeHeaderBlock(b1.data(), b1.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(r.headers[2].value, "Mon, 21 Oct 2013 20:13:21 GMT");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));

    auto b2 = HexBytes("4883640effc1c0bf");
    EXPECT(dec.DecodeHeaderBlock(b2.data(), b2.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(4));
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(222));

    auto b3 = HexBytes(
        "88c16196d07abe941054d444a8200595040b8166e084a62d1bffc05a839bd9ab77ad94e7821dd7f2e6c7b335dfdfcd5b3960d5af27087f3672c1ab270fb5291f9587316065c003ed4ee5b1063d5007");
    EXPECT(dec.DecodeHeaderBlock(b3.data(), b3.size(), r));
    EXPECT_EQ(r.headers.size(), size_t(6));
    EXPECT_EQ(r.headers[5].value,
              "foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1");
    EXPECT_EQ(dec.Table().CurrentSize(), uint32_t(215));
  }

  // Roundtrip HpackEncoder -> HpackDecoder с Dynamic Table Size Update.
  {
    HpackEncoder enc;
    HpackDecoder dec;
    enc.SetMaxTableSize(128);
    dec.SetMaxAllowedTableSize(4096);

    HpackDecoder::DecodeResult r;
    std::string block;
    enc.EncodeHeaderBlock({{":method", "GET"},
                           {":path", "/test"},
                           {"x-custom-header", "some-value-here"}},
                          block);
    EXPECT(dec.DecodeHeaderBlock(block, r));
    EXPECT_EQ(r.headers.size(), size_t(3));
    EXPECT_EQ(r.headers[2].name, "x-custom-header");
    EXPECT_EQ(r.headers[2].value, "some-value-here");
    EXPECT_EQ(dec.CurrentTableSize(), 128u);
    EXPECT_EQ(dec.Table().CurrentSize(), enc.Table().CurrentSize());

    // Никогда не индексируемый заголовок authorization.
    block.clear();
    enc.EncodeHeaderBlock({{"authorization", "Bearer secret"}}, block);
    EXPECT(dec.DecodeHeaderBlock(block, r));
    EXPECT_EQ(r.headers[0].name, "authorization");
    EXPECT_EQ(r.headers[0].value, "Bearer secret");
    // authorization не должен попасть в динамическую таблицу.
    EXPECT(enc.Table().Count() == dec.Table().Count());
  }
}

//-----------------------------------------------------------------------------
// 5. Тесты HTTP/2 фрейминга, сессии, потоков и управления потоком
//-----------------------------------------------------------------------------

void TestHttp2() {
  using namespace network::http::http2;
  using network::http::HttpRequestHead;
  using network::http::HttpStatus;
  using network::http::Succeeded;

  // Кодек 9-байтного заголовка фрейма.
  uint8_t hdr[9];
  EncodeFrameHeader(hdr, 0x1234, FrameType::DATA, kFlag_END_STREAM, 0x7fffffff);
  FrameHeader dec = DecodeFrameHeader(hdr);
  EXPECT_EQ(dec.length, uint32_t(0x1234));
  EXPECT_EQ(dec.type, FrameType::DATA);
  EXPECT_EQ(dec.flags, kFlag_END_STREAM);
  EXPECT_EQ(dec.streamId, uint32_t(0x7fffffff));

  // Автомат состояний Http2Stream.
  Http2Stream stream(1, 65535, 65535, Http2Stream::State::Idle);
  EXPECT(stream.OnSendHeaders(false, false));
  EXPECT_EQ(stream.GetState(), Http2Stream::State::Open);
  EXPECT(stream.OnRecvHeaders(false, false));
  EXPECT_EQ(stream.GetState(), Http2Stream::State::Open);
  EXPECT(stream.OnSendData(true));
  EXPECT_EQ(stream.GetState(), Http2Stream::State::HalfClosedLocal);
  EXPECT(!stream.OnSendData(true));  // повторная отправка данных запрещена
  EXPECT(stream.OnRecvData(true));
  EXPECT_EQ(stream.GetState(), Http2Stream::State::Closed);
  EXPECT(!stream.OnRecvData(false));  // в Closed приём данных запрещён

  // Сценарий клиент <-> сервер: preface, SETTINGS ACK, HEADERS + CONTINUATION,
  // DATA, PING, WINDOW_UPDATE, GOAWAY, RST_STREAM.
  Http2Session client(Http2Session::Role::Client);
  Http2Session server(Http2Session::Role::Server);

  std::string clientOut;
  client.BuildClientPreface(clientOut, {{SETTINGS_MAX_CONCURRENT_STREAMS, 100}});
  EXPECT(clientOut.size() > 24);
  // Сервер отвечает своими SETTINGS.
  std::string serverOut;
  server.SendSettings({{SETTINGS_INITIAL_WINDOW_SIZE, 65535}}, serverOut);

  std::string clientOutbound;
  std::string serverOutbound;
  EXPECT(Succeeded(server.Feed(clientOut, serverOutbound)));
  // Сервер должен был отослать SETTINGS ACK на клиентский SETTINGS.
  EXPECT(serverOutbound.size() >= 9);
  EXPECT(server.ReceivedPeerSettings());

  // Клиент принимает серверные SETTINGS и отвечает ACK.
  EXPECT(Succeeded(client.Feed(serverOut, clientOutbound)));
  EXPECT(client.ReceivedPeerSettings());
  EXPECT(clientOutbound.size() >= 9);

  // Сервер принимает ACK клиента.
  EXPECT(Succeeded(server.Feed(clientOutbound, serverOutbound)));
  EXPECT(server.PeerSettingsAcked());

  // Клиент открывает поток 1 с большим заголовком -> HEADERS + CONTINUATION.
  HttpRequestHead req;
  req.SetMethod("GET");
  req.SetRequestURI("http://127.0.0.1/hello");
  req.SetPath("/hello");
  req.SetVersion(network::http::HttpVersion::V1_1);
  EXPECT(Succeeded(req.SetHeader("Host", "127.0.0.1")));
  // Добавим большой заголовок, превышающий 16KB, чтобы вызвать CONTINUATION.
  EXPECT(Succeeded(req.SetHeader("X-Big", std::string(17000, 'a'))));

  std::string openWire;
  auto sid = client.OpenClientStream(req, /*endStream=*/true, openWire);
  EXPECT(sid.has_value() && *sid == 1u);
  EXPECT(!openWire.empty());

  // Сервер принимает HEADERS + CONTINUATION и декодирует заголовки.
  std::string srvReply;
  EXPECT(Succeeded(server.Feed(openWire, srvReply)));
  Http2Stream* srvStream = server.FindStream(1);
  EXPECT(srvStream != nullptr);
  EXPECT_EQ(srvStream->RequestMethod(), "GET");
  EXPECT_EQ(srvStream->RequestPath(), "/hello");
  EXPECT_EQ(srvStream->RequestHost(), "127.0.0.1");

  // Сервер отправляет ответ HEADERS (:status 200) + DATA "Hello HTTP/2" с
  // END_STREAM через HPACK-кодировщик сервера.
  std::string respHpack;
  server.Encoder().EncodeHeaderBlock({{":status", "200"},
                                      {"content-type", "text/plain"},
                                      {"content-length", "12"}},
                                     respHpack);
  std::string respWire;
  server.SendHeaders(1, respHpack, /*endStream=*/false, false, 0, 0, false,
                     respWire);
  size_t sentData =
      server.SendData(1, "Hello HTTP/2", /*endStream=*/true, respWire);
  EXPECT_EQ(sentData, size_t(12));

  // Клиент принимает ответ.
  std::string cliReply;
  EXPECT(Succeeded(client.Feed(respWire, cliReply)));
  Http2Stream* cliStream = client.FindStream(1);
  EXPECT(cliStream != nullptr);
  EXPECT_EQ(cliStream->ResponseHead().Status(), uint16_t(200));
  EXPECT_EQ(cliStream->ResponseHead().ContentType(), "text/plain");
  EXPECT_EQ(cliStream->ResponseHead().ContentLength(), int64_t(12));
  EXPECT_EQ(std::string(cliStream->ResponseBody().begin(),
                        cliStream->ResponseBody().end()),
            "Hello HTTP/2");
  EXPECT_EQ(cliStream->GetState(), Http2Stream::State::Closed);
  EXPECT(cliStream->RecvEndStream());

  // PING -> PING ACK.
  std::string pingFrame;
  client.SendPing("12345678", /*ack=*/false, pingFrame);
  std::string serverPong;
  EXPECT(Succeeded(server.Feed(pingFrame, serverPong)));
  EXPECT(serverPong.size() == 17);  // 9 header + 8 opaque
  std::string clientAckDrain;
  EXPECT(Succeeded(client.Feed(serverPong, clientAckDrain)));
  EXPECT_EQ(client.PingAckCount(), 1u);

  // WINDOW_UPDATE: обновление окна соединения и потока.
  int64_t prevConn = client.ConnSendWindow();
  std::string wu;
  server.SendWindowUpdate(0, 1024, wu);
  std::string drain;
  EXPECT(Succeeded(client.Feed(wu, drain)));
  EXPECT_EQ(client.ConnSendWindow(), prevConn + 1024);

  // GOAWAY: поток с ID > lastStreamId помечается для рестарта, сессия goes away.
  std::string clientGoAway;
  server.SendGoAway(0, ErrorCode::NO_ERROR, "shutdown", clientGoAway);
  EXPECT(Succeeded(client.Feed(clientGoAway, drain)));
  EXPECT(client.ShouldGoAway());
  EXPECT_EQ(client.GoAwayId(), 0u);
  EXPECT(client.PeerGoAwayCode().has_value() &&
         *client.PeerGoAwayCode() == ErrorCode::NO_ERROR);

  // Некорректный поток 0 для DATA -> ошибка соединения PROTOCOL_ERROR.
  Http2Session badClient(Http2Session::Role::Client);
  std::string streamZeroData;
  EncodeFrame(FrameType::DATA, 0, 0, "bad", streamZeroData);
  EXPECT(!Succeeded(badClient.Feed(streamZeroData, drain)));
  EXPECT(badClient.IsSessionError() &&
         *badClient.SessionErrorCode() == ErrorCode::PROTOCOL_ERROR);
}

//-----------------------------------------------------------------------------
// 6. Тесты WebSocket (RFC 6455)
//-----------------------------------------------------------------------------

void TestWebSocket() {
  using namespace network::websocket;

  // RFC 6455 §1.3 официальный вектор ComputeAcceptKey.
  EXPECT_EQ(ComputeAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="),
            "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");

  // Base64 roundtrip.
  std::string decodedB64;
  EXPECT(Base64Decode("dGhlIHNhbXBsZSBub25jZQ==", decodedB64));
  EXPECT_EQ(decodedB64, "the sample nonce");
  EXPECT_EQ(Base64Encode("the sample nonce"), "dGhlIHNhbXBsZSBub25jZQ==");

  // Проверка валидации UTF-8.
  EXPECT(IsValidUtf8("Hello, мир! 🦊"));
  EXPECT(!IsValidUtf8(std::string("\xC0\xAF", 2)));        // overlong
  EXPECT(!IsValidUtf8(std::string("\xED\xA0\x80", 3)));    // surrogate
  EXPECT(!IsValidUtf8(std::string("\xFF", 1)));            // invalid byte

  // Рукопожатие: запрос, ответ, валидация.
  HandshakeRequestOptions opts;
  opts.hostHeader = "example.com";
  opts.path = "/chat";
  opts.protocols = {"chat", "superchat"};
  std::string reqWire;
  BuildHandshakeRequest(opts, "dGhlIHNhbXBsZSBub25jZQ==", reqWire);
  EXPECT(reqWire.find("GET /chat HTTP/1.1\r\n") == 0);
  EXPECT(reqWire.find("Upgrade: websocket\r\n") != std::string::npos);
  EXPECT(reqWire.find("Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n") !=
         std::string::npos);

  std::string respWire;
  BuildHandshakeResponse("dGhlIHNhbXBsZSBub25jZQ==", "chat", respWire);
  network::http::HttpResponseHead respHead;
  network::http::HttpHeaderArray respHeaders;
  EXPECT(network::http::Succeeded(
      respHead.ParseHeaderBlock(respWire.substr(0, respWire.find("\r\n\r\n")) +
                                "\r\n\r\n")));
  (void)respHead.VisitHeaders(
      [&](std::string_view n, std::string_view v) -> network::http::HttpStatus {
        return respHeaders.SetHeader(
            network::http::HeaderAtom{n}, n, v, false,
            network::http::HttpHeaderArray::HeaderVariety::eVarietyResponse);
      });
  auto check = ValidateHandshakeResponse(
      respHead, respHeaders, ComputeAcceptKey("dGhlIHNhbXBsZSBub25jZQ=="),
      opts.protocols);
  EXPECT(check.Ok());
  EXPECT_EQ(check.selectedProtocol, "chat");

  // Маскирование и восстановление.
  uint8_t maskSample[] = {0x48, 0x65, 0x6c, 0x6c, 0x6f};  // "Hello"
  ApplyMask(0x37fa213d, maskSample, sizeof(maskSample));
  ApplyMask(0x37fa213d, maskSample, sizeof(maskSample));
  EXPECT_EQ(std::string(reinterpret_cast<char*>(maskSample), 5), "Hello");

  // Проверка всех длин полезной нагрузки: <126, 126 (16-bit), 65536 (64-bit).
  {
    // 1) Короткий текстовый фрейм (клиент -> сервер, замаскирован).
    FrameDecoder srvDec(/*isServerSide=*/true);
    std::vector<DecodedMessage> msgs;
    std::string pongs;
    std::string wire;
    EncodeTextFrame("hello", /*isServerSide=*/false, wire, true, 0x12345678U);
    EXPECT(wire.size() == 2 + 4 + 5);
    EXPECT_EQ(static_cast<uint8_t>(wire[1]), uint8_t(0x80 | 5));
    EXPECT_EQ(srvDec.Feed(wire, msgs, pongs), FrameError::None);
    EXPECT_EQ(msgs.size(), size_t(1));
    EXPECT_EQ(msgs[0].kind, DecodedMessage::Kind::Text);
    EXPECT_EQ(msgs[0].payload, "hello");

    // 2) 16-битная длина (200 байт > 125).
    std::string payload200(200, 'B');
    wire.clear();
    EncodeBinaryFrame(payload200, /*isServerSide=*/true, wire);
    EXPECT_EQ(static_cast<uint8_t>(wire[1]), uint8_t(126));
    FrameDecoder cliDec(/*isServerSide=*/false);
    msgs.clear();
    EXPECT_EQ(cliDec.Feed(wire, msgs, pongs), FrameError::None);
    EXPECT_EQ(msgs.size(), size_t(1));
    EXPECT_EQ(msgs[0].kind, DecodedMessage::Kind::Binary);
    EXPECT_EQ(msgs[0].payload, payload200);

    // 3) 64-битная длина (65536 байт).
    std::string payload65536(65536, 'C');
    wire.clear();
    EncodeBinaryFrame(payload65536, /*isServerSide=*/true, wire);
    EXPECT_EQ(static_cast<uint8_t>(wire[1]), uint8_t(127));
    EXPECT_EQ(wire.size(), size_t(2 + 8 + 65536));
    msgs.clear();
    EXPECT_EQ(cliDec.Feed(wire, msgs, pongs), FrameError::None);
    EXPECT_EQ(msgs.size(), size_t(1));
    EXPECT_EQ(msgs[0].payload.size(), size_t(65536));
  }

  // Фрагментация + вклинивающийся Ping/Pong + Close с кодом и причиной.
  {
    FrameDecoder dec(/*isServerSide=*/false);
    std::vector<DecodedMessage> msgs;
    std::string pongs;
    std::string wire;

    // Фрагмент 1: Text, FIN=0, "Привет, "
    EncodeTextFrame("Привет, ", /*isServerSide=*/true, wire, /*fin=*/false);
    // Вклинивающийся Ping (non-fragmented control) с телом "ping-data"
    EncodePingFrame("ping-data", /*isServerSide=*/true, wire);
    // Фрагмент 2: Continuation, FIN=1, "мир!"
    Frame cont;
    cont.fin = true;
    cont.opcode = Opcode::Continuation;
    cont.payload = "мир!";
    EncodeFrame(cont, /*isServerSide=*/true, wire);
    // Close-фрейм: код 1000, причина "bye".
    EncodeCloseFrame(CLOSE_NORMAL, "bye", /*isServerSide=*/true, wire);

    // Подаём всё одним куском и проверяем порядок и реассемблирование.
    EXPECT_EQ(dec.Feed(wire, msgs, pongs), FrameError::None);
    EXPECT_EQ(msgs.size(), size_t(3));
    // Первым пришёл Ping -> сгенерирован Pong (клиент маскирует Pong).
    EXPECT_EQ(msgs[0].kind, DecodedMessage::Kind::Ping);
    EXPECT_EQ(msgs[0].payload, "ping-data");
    EXPECT(msgs[0].autoPongQueued);
    EXPECT(!pongs.empty());
    // Вторым — собранный фрагментированный Text.
    EXPECT_EQ(msgs[1].kind, DecodedMessage::Kind::Text);
    EXPECT_EQ(msgs[1].payload, "Привет, мир!");
    // Третьим — Close.
    EXPECT_EQ(msgs[2].kind, DecodedMessage::Kind::Close);
    EXPECT_EQ(msgs[2].closeCode, CLOSE_NORMAL);
    EXPECT_EQ(msgs[2].closeReason, "bye");

    // Проверим, что сгенерированный Pong декодируется серверным декодером.
    FrameDecoder srvDec(true);
    std::vector<DecodedMessage> srvMsgs;
    std::string srvPongs;
    EXPECT_EQ(srvDec.Feed(pongs, srvMsgs, srvPongs), FrameError::None);
    EXPECT_EQ(srvMsgs.size(), size_t(1));
    EXPECT_EQ(srvMsgs[0].kind, DecodedMessage::Kind::Pong);
    EXPECT_EQ(srvMsgs[0].payload, "ping-data");
  }

  // Негативные проверки RFC 6455:
  // - немаскированный фрейм от клиента отвергается сервером;
  // - фрагментированный control-фрейм отвергается;
  // - control-фрейм > 125 байт отвергается;
  // - неминмальная длина (126 для 10 байт) отвергается;
  // - невалидный UTF-8 в текстовом фрейме отвергается.
  {
    FrameDecoder srvDec(true);
    std::vector<DecodedMessage> msgs;
    std::string pongs;
    std::string wire;
    EncodeTextFrame("unmasked", /*isServerSide=*/true, wire);  // сервер не маскирует
    EXPECT_EQ(srvDec.Feed(wire, msgs, pongs), FrameError::UnmaskedClientFrame);

    FrameDecoder cliDec(false);
    wire.clear();
    Frame ping;
    ping.fin = false;  // нарушение: control-фрейм фрагментирован
    ping.opcode = Opcode::Ping;
    EncodeFrame(ping, true, wire);
    EXPECT_EQ(cliDec.Feed(wire, msgs, pongs),
              FrameError::FragmentedControlFrame);

    wire.clear();
    EncodePingFrame(std::string(126, 'x'), true, wire);
    // EncodePingFrame обрезает до 125, соберём вручную >125:
    wire.clear();
    Frame bigPing;
    bigPing.opcode = Opcode::Ping;
    bigPing.payload.assign(126, 'x');
    EncodeFrame(bigPing, true, wire);
    FrameDecoder cliDecBig(false);
    EXPECT_EQ(cliDecBig.Feed(wire, msgs, pongs),
              FrameError::ControlFrameTooLarge);

    // Неминимальная длина: заголовок 0x81 0x7e 0x00 0x05 (len=5 в 16-бит поле).
    wire.assign("\x81\x7e\x00\x05hello", 9);
    FrameDecoder cliDec2(false);
    EXPECT_EQ(cliDec2.Feed(wire, msgs, pongs), FrameError::NonMinimalLength);

    // Невалидный UTF-8 в text-фрейме.
    wire.clear();
    std::string badUtf8("\xC0\xAF", 2);
    EncodeTextFrame(badUtf8, true, wire);
    FrameDecoder cliDec3(false);
    EXPECT_EQ(cliDec3.Feed(wire, msgs, pongs), FrameError::InvalidUtf8);
  }
}

//-----------------------------------------------------------------------------
// 7. Сквозные тесты локального HTTP/1.1 TCP-сервера и HttpClient
//-----------------------------------------------------------------------------

void TestLiveHttpClientAndServer() {
  using namespace network::http;

  LocalHttpServer server;
  EXPECT(server.Start(0));
  EXPECT(server.IsRunning());
  EXPECT(server.Port() != 0);

  server.RegisterRoute("GET", "/ok", [](const HttpServerRequest& req) {
    HttpServerResponse resp;
    resp.statusCode = 200;
    resp.statusText = "OK";
    resp.body = "Hello from LocalHttpServer! UA=" +
                std::string(req.headers.PeekHeader(headers::User_Agent));
    (void)resp.headers.SetHeader(
        "Content-Type", "text/plain; charset=utf-8", false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    (void)resp.headers.SetHeader(
        "X-Echo-Custom", req.headers.PeekHeader(HeaderAtom("X-Custom")), false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    return resp;
  });

  server.RegisterRoute("POST", "/echo", [](const HttpServerRequest& req) {
    HttpServerResponse resp;
    resp.statusCode = 201;
    resp.statusText = "Created";
    resp.body = req.body;
    (void)resp.headers.SetHeader(
        "Content-Type",
        req.headers.PeekHeader(headers::Content_Type), false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    return resp;
  });

  server.RegisterRoute("GET", "/chunked", [](const HttpServerRequest&) {
    HttpServerResponse resp;
    resp.statusCode = 200;
    resp.statusText = "OK";
    resp.chunked = true;
    resp.chunkSizes = {5, 1, 6};
    resp.body = "Chunked-Test-Body";
    (void)resp.headers.SetHeader(
        "Content-Type", "text/plain", false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    return resp;
  });

  server.RegisterRoute("GET", "/redirect", [](const HttpServerRequest&) {
    HttpServerResponse resp;
    resp.statusCode = 302;
    resp.statusText = "Found";
    (void)resp.headers.SetHeader(
        headers::Location, "/ok", false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    return resp;
  });

  server.RegisterRoute("GET", "/gzip", [](const HttpServerRequest&) {
    HttpServerResponse resp;
    resp.statusCode = 200;
    resp.statusText = "OK";
    (void)resp.headers.SetHeader(
        headers::Content_Encoding, "gzip", false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
    (void)resp.headers.SetHeader(
        "Content-Type", "text/plain", false,
        HttpHeaderArray::HeaderVariety::eVarietyResponse);
#ifdef FFCPP_HAS_ZLIB
    const std::string plain = "Здравствуй, сжатый gzip-ответ Firefox-CPP!";
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8,
                     Z_DEFAULT_STRATEGY) == Z_OK) {
      zs.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(plain.data()));
      zs.avail_in = static_cast<uInt>(plain.size());
      unsigned char outBuf[1024];
      zs.next_out = outBuf;
      zs.avail_out = sizeof(outBuf);
      int r = deflate(&zs, Z_FINISH);
      if (r == Z_STREAM_END) {
        resp.body.assign(reinterpret_cast<const char*>(outBuf),
                         sizeof(outBuf) - zs.avail_out);
      }
      deflateEnd(&zs);
    }
#else
    resp.body = "plain-fallback";
#endif
    return resp;
  });

  std::string base = server.BaseUrl();
  HttpClient client;

  // 1) GET 200 + проверка User-Agent и кастомного заголовка.
  {
    auto resp = client.Get(base + "/ok", {{"X-Custom", "firefox-test"}});
    EXPECT(resp.ok);
    EXPECT_EQ(resp.statusCode, uint16_t(200));
    EXPECT(resp.body.find("Hello from LocalHttpServer!") == 0);
    EXPECT(resp.body.find("Firefox/130.0") != std::string::npos);
    std::string hdrEcho;
    EXPECT(Succeeded(resp.headers.GetHeader(HeaderAtom("X-Echo-Custom"),
                                            hdrEcho)));
    EXPECT_EQ(hdrEcho, "firefox-test");
    EXPECT_EQ(resp.head.ContentType(), "text/plain");
    EXPECT_EQ(resp.head.Charset(), "utf-8");
  }

  // 2) POST echo (201 Created).
  {
    std::string payload = "binary\x01\x02\x03" "payload-123";
    auto resp = client.Post(base + "/echo", payload, "application/x-test");
    EXPECT(resp.ok);
    EXPECT_EQ(resp.statusCode, uint16_t(201));
    EXPECT_EQ(resp.body, payload);
  }

  // 3) Chunked ответ от сервера.
  {
    auto resp = client.Get(base + "/chunked");
    EXPECT(resp.ok);
    EXPECT_EQ(resp.statusCode, uint16_t(200));
    EXPECT(resp.wasChunked);
    EXPECT_EQ(resp.body, "Chunked-Test-Body");
  }

  // 4) 302 redirect following.
  {
    auto resp = client.Get(base + "/redirect");
    EXPECT(resp.ok);
    EXPECT(resp.wasRedirected);
    EXPECT_EQ(resp.redirectCount, 1);
    EXPECT_EQ(resp.statusCode, uint16_t(200));
    EXPECT_EQ(resp.finalUrl, base + "/ok");
    EXPECT(resp.body.find("Hello from LocalHttpServer!") == 0);
  }

  // 5) gzip декомпрессия (при сборке с zlib).
  {
    auto resp = client.Get(base + "/gzip");
    EXPECT(resp.ok);
    EXPECT_EQ(resp.statusCode, uint16_t(200));
    EXPECT_EQ(resp.head.ContentEncoding(), "gzip");
#ifdef FFCPP_HAS_ZLIB
    EXPECT_EQ(resp.body, "Здравствуй, сжатый gzip-ответ Firefox-CPP!");
#else
    EXPECT_EQ(resp.body, "plain-fallback");
#endif
  }

  // 6) 404 Not Found.
  {
    auto resp = client.Get(base + "/does-not-exist");
    EXPECT(resp.ok);
    EXPECT_EQ(resp.statusCode, uint16_t(404));
    EXPECT_EQ(resp.body, "Not Found");
  }

  server.Stop();
  EXPECT(!server.IsRunning());
}

}  // namespace

int main() {
  TestHttpHeaderArray();
  TestHttpHead();
  TestChunkedDecoder();
  TestHpack();
  TestHttp2();
  TestWebSocket();
  TestLiveHttpClientAndServer();

  if (gFailures == 0) {
    std::cout << "ALL TESTS PASSED (" << gChecks << " checks)\n";
    return 0;
  }
  std::cerr << gFailures << " FAILURES out of " << gChecks << " checks\n";
  return 1;
}
