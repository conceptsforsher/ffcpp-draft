/* MPL 2.0 - devtools/devtools_server
 *
 * Реализация сервера Firefox Remote Debugging Protocol (RDP) и
 * профилировщика Gecko Profiler.
 */
#include "devtools/devtools_server.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace devtools {

namespace {

std::string EscapeJson(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 8);
  for (char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          out += " ";
        } else {
          out.push_back(c);
        }
        break;
    }
  }
  return out;
}

const char* CategoryName(ProfileCategory cat) noexcept {
  switch (cat) {
    case ProfileCategory::Parse: return "Parse";
    case ProfileCategory::Style: return "Style";
    case ProfileCategory::Layout: return "Layout";
    case ProfileCategory::Paint: return "Paint";
    case ProfileCategory::Composite: return "Composite";
    case ProfileCategory::JavaScript: return "JavaScript";
    case ProfileCategory::Network: return "Network";
    case ProfileCategory::Gc: return "GC";
  }
  return "Other";
}

std::string GetStrProp(js::Runtime& rt, js::JsObject* obj, const char* key) {
  if (!obj) return "";
  auto v = obj->get(key, &rt, obj);
  return v.isUndefined() || v.isNull() ? "" : v.toString();
}

}  // namespace

//-----------------------------------------------------------------------------
// PerformanceProfiler
//-----------------------------------------------------------------------------

void PerformanceProfiler::start() { mRunning = true; }
void PerformanceProfiler::stop() { mRunning = false; }
void PerformanceProfiler::clear() { mMarkers.clear(); }

void PerformanceProfiler::recordMarker(ProfileCategory cat, std::string name,
                                       double startMs, double durationMs,
                                       std::string detail) {
  if (!mRunning) return;
  mMarkers.push_back({cat, std::move(name), startMs, durationMs, std::move(detail)});
}

ProfileCategoryStats PerformanceProfiler::statsFor(ProfileCategory cat) const {
  ProfileCategoryStats st;
  std::vector<double> durs;
  for (const auto& m : mMarkers) {
    if (m.category == cat) {
      durs.push_back(m.durationMs);
      st.totalMs += m.durationMs;
    }
  }
  if (durs.empty()) return st;
  std::sort(durs.begin(), durs.end());
  st.count = durs.size();
  st.p50Ms = durs[durs.size() / 2];
  st.p95Ms = durs[std::min(durs.size() - 1, (durs.size() * 95) / 100)];
  st.maxMs = durs.back();
  return st;
}

std::string PerformanceProfiler::exportGeckoProfileJson() const {
  std::ostringstream oss;
  oss << "{\"meta\":{\"product\":\"Firefox C++\",\"version\":130,\"interval\":1.0},"
      << "\"running\":" << (mRunning ? "true" : "false")
      << ",\"markerCount\":" << mMarkers.size()
      << ",\"markers\":[";
  for (size_t i = 0; i < mMarkers.size(); ++i) {
    if (i > 0) oss << ",";
    const auto& m = mMarkers[i];
    oss << "{\"category\":\"" << CategoryName(m.category)
        << "\",\"name\":\"" << EscapeJson(m.name)
        << "\",\"startMs\":" << m.startMs
        << ",\"durationMs\":" << m.durationMs;
    if (!m.detail.empty()) {
      oss << ",\"detail\":\"" << EscapeJson(m.detail) << "\"";
    }
    oss << "}";
  }
  oss << "]}";
  return oss.str();
}

//-----------------------------------------------------------------------------
// RDP Framing ("<byteLength>:<jsonPayload>")
//-----------------------------------------------------------------------------

std::string FrameRdpPacket(std::string_view jsonPayload) {
  return std::to_string(jsonPayload.size()) + ":" + std::string(jsonPayload);
}

bool UnframeRdpPacket(std::string_view framed, std::string& outJson,
                      size_t* bytesConsumed) {
  auto colon = framed.find(':');
  if (colon == std::string_view::npos || colon == 0) return false;
  for (size_t i = 0; i < colon; ++i) {
    if (framed[i] < '0' || framed[i] > '9') return false;
  }
  size_t len = static_cast<size_t>(std::strtoull(
      std::string(framed.substr(0, colon)).c_str(), nullptr, 10));
  if (colon + 1 + len > framed.size()) return false;
  outJson.assign(framed.substr(colon + 1, len));
  if (bytesConsumed) *bytesConsumed = colon + 1 + len;
  return true;
}

//-----------------------------------------------------------------------------
// DevToolsServer
//-----------------------------------------------------------------------------

DevToolsServer::DevToolsServer(chrome::BrowserEngine& engine)
    : mEngine(engine) {}

void DevToolsServer::profileTabRender(chrome::BrowserTab& tab) {
  auto nowMs = []() {
    auto dur = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<double, std::milli>(dur).count();
  };
  double t0 = nowMs();
  style::Stylist stylist;
  style::stylesheets::MediaEvaluationContext mctx;
  mctx.viewport_width = static_cast<float>(tab.framebuffer().width());
  mctx.viewport_height = static_cast<float>(tab.framebuffer().height());
  stylist.set_media_context(mctx);
  tab.window().document().computeStyles(stylist, true);
  double t1 = nowMs();
  mProfiler.recordMarker(ProfileCategory::Style, "Restyle", t0, t1 - t0, tab.url());

  tab.presShell().reflow(tab.window().document(), mctx.viewport_width,
                         mctx.viewport_height);
  double t2 = nowMs();
  mProfiler.recordMarker(ProfileCategory::Layout, "Reflow", t1, t2 - t1, tab.url());

  tab.compositor().compositeFrame(tab.presShell(), webrender::ColorF::white());
  double t3 = nowMs();
  mProfiler.recordMarker(ProfileCategory::Composite, "WebRenderComposite", t2,
                         t3 - t2, tab.url());
}

std::string DevToolsServer::HandleRoot(const std::string& type) {
  if (type == "getRoot") {
    return R"({"from":"root","inspector":"inspector","console":"console","network":"network","storage":"storage","profiler":"profiler","debugger":"debugger","styleEditor":"styleEditor","memory":"memory"})";
  }
  if (type == "getDeviceDescription") {
    return R"({"from":"root","value":{"apptype":"firefox","brandName":"Firefox C++","version":"130.0","platform":"Linux x86_64"}})";
  }
  if (type == "listTabs") {
    std::ostringstream oss;
    oss << "{\"from\":\"root\",\"tabs\":[";
    const auto& tabs = mEngine.tabs();
    for (size_t i = 0; i < tabs.size(); ++i) {
      if (i > 0) oss << ",";
      oss << "{\"actor\":\"tab" << tabs[i]->id()
          << "\",\"id\":" << tabs[i]->id()
          << ",\"title\":\"" << EscapeJson(tabs[i]->title())
          << "\",\"url\":\"" << EscapeJson(tabs[i]->url()) << "\"}";
    }
    oss << "]}";
    return oss.str();
  }
  return R"({"from":"root","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleInspector(const std::string& type,
                                            js::Runtime& rt, js::JsObject* req,
                                            chrome::BrowserTab* tab) {
  if (!tab) return R"({"from":"inspector","error":"noActiveTab"})";

  if (type == "getDocument") {
    return "{\"from\":\"inspector\",\"html\":\"" + EscapeJson(tab->dumpDom()) + "\"}";
  }
  if (type == "getAccessibilityTree") {
    return "{\"from\":\"inspector\",\"tree\":" + tab->dumpAccessibilityTreeJson() + "}";
  }
  if (type == "querySelector") {
    std::string sel = GetStrProp(rt, req, "selector");
    dom::Element* el = tab->window().document().querySelector(sel);
    if (!el) return R"({"from":"inspector","node":null})";
    std::ostringstream oss;
    oss << "{\"from\":\"inspector\",\"node\":{\"tag\":\""
        << EscapeJson(el->localName()) << "\",\"id\":\""
        << EscapeJson(el->id()) << "\",\"class\":\""
        << EscapeJson(el->className()) << "\",\"text\":\""
        << EscapeJson(el->textContent()) << "\"}}";
    return oss.str();
  }
  if (type == "getBoxModel") {
    std::string sel = GetStrProp(rt, req, "selector");
    return "{\"from\":\"inspector\",\"boxModel\":" + tab->inspectBoxModel(sel) + "}";
  }
  if (type == "setAttribute") {
    std::string sel = GetStrProp(rt, req, "selector");
    std::string attr = GetStrProp(rt, req, "name");
    std::string val = GetStrProp(rt, req, "value");
    dom::Element* el = tab->window().document().querySelector(sel);
    if (!el) return R"({"from":"inspector","ok":false,"error":"elementNotFound"})";
    el->setAttribute(attr, val);
    tab->updateAndRender();
    return R"({"from":"inspector","ok":true})";
  }
  return R"({"from":"inspector","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleConsole(const std::string& type,
                                          js::Runtime& rt, js::JsObject* req,
                                          chrome::BrowserTab* tab) {
  if (!tab) return R"({"from":"console","error":"noActiveTab"})";

  if (type == "evaluateJS") {
    std::string code = GetStrProp(rt, req, "text");
    auto t0 = std::chrono::steady_clock::now();
    auto res = tab->evalJs(code, true);
    double durMs = std::chrono::duration<double, std::milli>(
                       std::chrono::steady_clock::now() - t0)
                       .count();
    mProfiler.recordMarker(ProfileCategory::JavaScript, "ConsoleEval", 0.0, durMs);
    if (!res.ok) {
      return "{\"from\":\"console\",\"ok\":false,\"exception\":\"" +
             EscapeJson(res.error) + "\"}";
    }
    return "{\"from\":\"console\",\"ok\":true,\"result\":\"" +
           EscapeJson(res.value.toString()) + "\"}";
  }
  if (type == "getMessages") {
    std::ostringstream oss;
    oss << "{\"from\":\"console\",\"messages\":[";
    const auto& logs = tab->window().consoleLogs;
    for (size_t i = 0; i < logs.size(); ++i) {
      if (i > 0) oss << ",";
      oss << "\"" << EscapeJson(logs[i]) << "\"";
    }
    oss << "]}";
    return oss.str();
  }
  if (type == "clearMessages") {
    tab->window().consoleLogs.clear();
    return R"({"from":"console","ok":true})";
  }
  return R"({"from":"console","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleNetwork(const std::string& type) {
  if (type == "getRequests") {
    std::ostringstream oss;
    oss << "{\"from\":\"network\",\"requests\":[";
    const auto& log = mEngine.networkLog();
    for (size_t i = 0; i < log.size(); ++i) {
      if (i > 0) oss << ",";
      oss << "{\"method\":\"" << EscapeJson(log[i].method)
          << "\",\"url\":\"" << EscapeJson(log[i].url)
          << "\",\"status\":" << log[i].status
          << ",\"bytes\":" << log[i].bytesReceived
          << ",\"fromCache\":" << (log[i].fromCache ? "true" : "false")
          << ",\"blocked\":" << (log[i].blockedByTracker ? "true" : "false")
          << ",\"durationMs\":" << log[i].durationMs << "}";
    }
    oss << "],\"blockedTrackers\":" << mEngine.trackingProtection().blockedCount() << "}";
    return oss.str();
  }
  return R"({"from":"network","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleStorage(const std::string& type,
                                          chrome::BrowserTab* tab) {
  if (type == "getSummary") {
    size_t lsCount = tab ? tab->window().localStorage.length() : 0;
    size_t ssCount = tab ? tab->window().sessionStorage.length() : 0;
    std::ostringstream oss;
    oss << "{\"from\":\"storage\""
        << ",\"cookies\":" << mEngine.cookies().Count()
        << ",\"httpCacheEntries\":" << mEngine.httpCache().EntryCount()
        << ",\"httpCacheBytes\":" << mEngine.httpCache().CurrentBytes()
        << ",\"localStorageKeys\":" << lsCount
        << ",\"sessionStorageKeys\":" << ssCount << "}";
    return oss.str();
  }
  return R"({"from":"storage","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleProfiler(const std::string& type) {
  if (type == "start") {
    mProfiler.start();
    return R"({"from":"profiler","running":true})";
  }
  if (type == "stop") {
    mProfiler.stop();
    return R"({"from":"profiler","running":false})";
  }
  if (type == "getProfile") {
    return "{\"from\":\"profiler\",\"profile\":" +
           mProfiler.exportGeckoProfileJson() + "}";
  }
  return R"({"from":"profiler","error":"unrecognizedPacketType"})";
}

namespace {

int GetIntProp(js::Runtime& rt, js::JsObject* obj, const std::string& key, int defVal = 0) {
  if (!obj) return defVal;
  js::Value v = obj->get(key, &rt, obj);
  return v.isNumber() ? v.toInt32() : defVal;
}

size_t CountDomNodesRec(const dom::Node* node) {
  if (!node) return 0;
  size_t total = 1;
  for (const auto& ch : node->childNodes()) total += CountDomNodesRec(ch.get());
  return total;
}

std::vector<std::string> SplitLines(std::string_view text) {
  std::vector<std::string> lines;
  size_t pos = 0;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    if (nl == std::string_view::npos) {
      lines.emplace_back(text.substr(pos));
      break;
    }
    std::string ln(text.substr(pos, nl - pos));
    if (!ln.empty() && ln.back() == '\r') ln.pop_back();
    lines.push_back(std::move(ln));
    pos = nl + 1;
  }
  return lines;
}

}  // namespace

std::string DevToolsServer::HandleDebugger(const std::string& type,
                                           js::Runtime& rt, js::JsObject* req,
                                           chrome::BrowserTab* tab) {
  if (!tab) return R"({"from":"debugger","error":"noActiveTab"})";

  if (type == "getSources") {
    std::ostringstream oss;
    oss << "{\"from\":\"debugger\",\"sources\":[";
    auto scripts = tab->window().document().getElementsByTagName("script");
    for (size_t i = 0; i < scripts.size(); ++i) {
      if (i > 0) oss << ",";
      std::string srcUrl = scripts[i]->getAttribute("src");
      if (srcUrl.empty()) srcUrl = tab->url() + "#inline-" + std::to_string(i);
      std::string code = scripts[i]->textContent();
      size_t lc = SplitLines(code).size();
      oss << "{\"id\":\"source-" << i << "\",\"url\":\"" << EscapeJson(srcUrl)
          << "\",\"lineCount\":" << lc << "}";
    }
    oss << "]}";
    return oss.str();
  }

  if (type == "setBreakpoint") {
    std::string sourceId = GetStrProp(rt, req, "sourceId");
    if (sourceId.empty()) sourceId = "source-0";
    int line = std::max(1, GetIntProp(rt, req, "line", 1));
    std::string cond = GetStrProp(rt, req, "condition");
    DebuggerBreakpoint bp;
    bp.id = mDebugger.nextBreakpointId++;
    bp.sourceId = sourceId;
    bp.line = line;
    bp.condition = cond;
    mDebugger.breakpoints.push_back(bp);
    std::ostringstream oss;
    oss << "{\"from\":\"debugger\",\"ok\":true,\"id\":" << bp.id
        << ",\"sourceId\":\"" << EscapeJson(bp.sourceId)
        << "\",\"line\":" << bp.line << "}";
    return oss.str();
  }

  if (type == "removeBreakpoint") {
    uint32_t id = static_cast<uint32_t>(std::max(0, GetIntProp(rt, req, "id", 0)));
    auto before = mDebugger.breakpoints.size();
    mDebugger.breakpoints.erase(
        std::remove_if(mDebugger.breakpoints.begin(), mDebugger.breakpoints.end(),
                       [id](const DebuggerBreakpoint& b) { return b.id == id; }),
        mDebugger.breakpoints.end());
    bool removed = mDebugger.breakpoints.size() < before;
    return std::string("{\"from\":\"debugger\",\"ok\":") + (removed ? "true" : "false") + "}";
  }

  if (type == "getBreakpoints") {
    std::ostringstream oss;
    oss << "{\"from\":\"debugger\",\"breakpoints\":[";
    for (size_t i = 0; i < mDebugger.breakpoints.size(); ++i) {
      if (i > 0) oss << ",";
      const auto& bp = mDebugger.breakpoints[i];
      oss << "{\"id\":" << bp.id << ",\"sourceId\":\"" << EscapeJson(bp.sourceId)
          << "\",\"line\":" << bp.line << ",\"hitCount\":" << bp.hitCount << "}";
    }
    oss << "]}";
    return oss.str();
  }

  auto findHitBreakpoint = [&](const std::string& srcId, int line) -> DebuggerBreakpoint* {
    for (auto& bp : mDebugger.breakpoints) {
      if (bp.sourceId == srcId && bp.line == line) {
        if (!bp.condition.empty()) {
          auto cres = tab->evalJs(bp.condition, false);
          if (!cres.ok || !cres.value.toBoolean()) continue;
        }
        return &bp;
      }
    }
    return nullptr;
  };

  auto runFromCurrent = [&](bool singleStep) -> std::string {
    std::string lastVal = "undefined";
    while (mDebugger.nextLineIndex < mDebugger.pendingLines.size()) {
      int lineNo = static_cast<int>(mDebugger.nextLineIndex) + 1;
      const std::string& codeLine = mDebugger.pendingLines[mDebugger.nextLineIndex];
      if (!singleStep) {
        if (auto* bp = findHitBreakpoint(mDebugger.activeSourceId, lineNo)) {
          bp->hitCount++;
          mDebugger.paused = true;
          mDebugger.pauseReason = "breakpoint";
          mDebugger.currentLine = lineNo;
          mDebugger.frames.clear();
          mDebugger.frames.push_back({0, mDebugger.activeSourceId, lineNo, "<script>", codeLine});
          std::ostringstream oss;
          oss << "{\"from\":\"debugger\",\"paused\":true,\"reason\":\"breakpoint\",\"line\":"
              << lineNo << ",\"breakpointId\":" << bp->id << "}";
          return oss.str();
        }
      }
      auto ev = tab->evalJs(codeLine, false);
      ++mDebugger.nextLineIndex;
      if (!ev.ok) {
        mDebugger.paused = true;
        mDebugger.pauseReason = "exception";
        mDebugger.currentLine = lineNo;
        mDebugger.frames.clear();
        mDebugger.frames.push_back({0, mDebugger.activeSourceId, lineNo, "<script>", codeLine});
        return "{\"from\":\"debugger\",\"paused\":true,\"reason\":\"exception\",\"line\":" +
               std::to_string(lineNo) + ",\"exception\":\"" + EscapeJson(ev.error) + "\"}";
      }
      lastVal = ev.value.toString();
      if (singleStep) {
        if (mDebugger.nextLineIndex < mDebugger.pendingLines.size()) {
          int nextLn = static_cast<int>(mDebugger.nextLineIndex) + 1;
          mDebugger.paused = true;
          mDebugger.pauseReason = "step";
          mDebugger.currentLine = nextLn;
          mDebugger.frames.clear();
          mDebugger.frames.push_back({0, mDebugger.activeSourceId, nextLn, "<script>",
                                      mDebugger.pendingLines[mDebugger.nextLineIndex]});
          return "{\"from\":\"debugger\",\"paused\":true,\"reason\":\"step\",\"line\":" +
                 std::to_string(nextLn) + ",\"lastResult\":\"" + EscapeJson(lastVal) + "\"}";
        }
        break;
      }
    }
    mDebugger.paused = false;
    mDebugger.pauseReason.clear();
    mDebugger.frames.clear();
    tab->updateAndRender();
    return "{\"from\":\"debugger\",\"paused\":false,\"finished\":true,\"result\":\"" +
           EscapeJson(lastVal) + "\"}";
  };

  if (type == "runWithBreakpoints") {
    std::string sourceId = GetStrProp(rt, req, "sourceId");
    if (sourceId.empty()) sourceId = "source-0";
    std::string code = GetStrProp(rt, req, "code");
    mDebugger.activeSourceId = sourceId;
    mDebugger.pendingLines = SplitLines(code);
    mDebugger.nextLineIndex = 0;
    mDebugger.paused = false;
    return runFromCurrent(false);
  }

  if (type == "stepOver") {
    if (!mDebugger.paused) return R"({"from":"debugger","error":"notPaused"})";
    return runFromCurrent(true);
  }

  if (type == "resume") {
    if (!mDebugger.paused) return R"({"from":"debugger","error":"notPaused"})";
    // Выполняем текущую строку, на которой стояла точка останова, затем продолжаем до следующей
    if (mDebugger.nextLineIndex < mDebugger.pendingLines.size()) {
      auto ev = tab->evalJs(mDebugger.pendingLines[mDebugger.nextLineIndex], false);
      ++mDebugger.nextLineIndex;
      if (!ev.ok) {
        return "{\"from\":\"debugger\",\"paused\":true,\"reason\":\"exception\",\"exception\":\"" +
               EscapeJson(ev.error) + "\"}";
      }
    }
    return runFromCurrent(false);
  }

  if (type == "getFrames") {
    std::ostringstream oss;
    oss << "{\"from\":\"debugger\",\"paused\":" << (mDebugger.paused ? "true" : "false")
        << ",\"frames\":[";
    for (size_t i = 0; i < mDebugger.frames.size(); ++i) {
      if (i > 0) oss << ",";
      const auto& f = mDebugger.frames[i];
      oss << "{\"index\":" << f.index << ",\"sourceId\":\"" << EscapeJson(f.sourceId)
          << "\",\"line\":" << f.line << ",\"functionName\":\"" << EscapeJson(f.functionName)
          << "\",\"source\":\"" << EscapeJson(f.sourceText) << "\"}";
    }
    oss << "]}";
    return oss.str();
  }

  if (type == "evaluateInFrame") {
    std::string expr = GetStrProp(rt, req, "text");
    auto res = tab->evalJs(expr, false);
    if (!res.ok) {
      return "{\"from\":\"debugger\",\"ok\":false,\"exception\":\"" +
             EscapeJson(res.error) + "\"}";
    }
    return "{\"from\":\"debugger\",\"ok\":true,\"result\":\"" +
           EscapeJson(res.value.toString()) + "\"}";
  }

  return R"({"from":"debugger","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleStyleEditor(const std::string& type,
                                              js::Runtime& rt, js::JsObject* req,
                                              chrome::BrowserTab* tab) {
  if (!tab) return R"({"from":"styleEditor","error":"noActiveTab"})";

  if (type == "getStyleSheets") {
    std::ostringstream oss;
    oss << "{\"from\":\"styleEditor\",\"styleSheets\":[";
    auto styleEls = tab->window().document().getElementsByTagName("style");
    size_t emitted = 0;
    for (size_t i = 0; i < styleEls.size(); ++i) {
      if (emitted++ > 0) oss << ",";
      std::string css = styleEls[i]->textContent();
      auto sheet = style::stylesheets::Stylesheet::parse(css, style::stylesheets::Origin::Author);
      oss << "{\"index\":" << i << ",\"inline\":true,\"ruleCount\":"
          << (sheet ? sheet->style_rules.size() : size_t{0})
          << ",\"text\":\"" << EscapeJson(css) << "\"}";
    }
    const auto& ext = tab->window().document().externalStylesheets;
    for (size_t j = 0; j < ext.size(); ++j) {
      if (emitted++ > 0) oss << ",";
      auto sheet = style::stylesheets::Stylesheet::parse(ext[j], style::stylesheets::Origin::Author);
      oss << "{\"index\":" << (styleEls.size() + j)
          << ",\"inline\":false,\"ruleCount\":"
          << (sheet ? sheet->style_rules.size() : size_t{0})
          << ",\"text\":\"" << EscapeJson(ext[j]) << "\"}";
    }
    oss << "]}";
    return oss.str();
  }

  if (type == "updateStyleSheet") {
    int idx = GetIntProp(rt, req, "index", 0);
    std::string css = GetStrProp(rt, req, "text");
    auto styleEls = tab->window().document().getElementsByTagName("style");
    if (idx < 0 || static_cast<size_t>(idx) >= styleEls.size()) {
      return R"({"from":"styleEditor","ok":false,"error":"invalidStyleSheetIndex"})";
    }
    styleEls[static_cast<size_t>(idx)]->setTextContent(css);
    tab->updateAndRender();
    return R"({"from":"styleEditor","ok":true})";
  }

  if (type == "addStyleSheet") {
    std::string css = GetStrProp(rt, req, "text");
    auto& doc = tab->window().document();
    auto stEl = doc.createElement("style");
    stEl->setTextContent(css);
    if (auto* head = doc.head()) {
      head->appendChild(std::move(stEl));
    } else if (auto* root = doc.documentElement()) {
      root->appendChild(std::move(stEl));
    }
    tab->updateAndRender();
    return "{\"from\":\"styleEditor\",\"ok\":true,\"count\":" +
           std::to_string(doc.getElementsByTagName("style").size()) + "}";
  }

  return R"({"from":"styleEditor","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::HandleMemory(const std::string& type,
                                         chrome::BrowserTab* tab) {
  if (!tab) return R"({"from":"memory","error":"noActiveTab"})";

  if (type == "getStats") {
    auto& jsRt = tab->ensureJsRuntime();
    size_t domNodes = CountDomNodesRec(&tab->window().document());
    std::ostringstream oss;
    oss << "{\"from\":\"memory\""
        << ",\"jsCells\":" << jsRt.heap().cellCount()
        << ",\"jsAllocsSinceGc\":" << jsRt.heap().allocsSinceGc()
        << ",\"jsGcCollections\":" << jsRt.heap().totalCollections()
        << ",\"domNodes\":" << domNodes
        << ",\"openTabs\":" << mEngine.tabs().size()
        << ",\"httpCacheBytes\":" << mEngine.httpCache().CurrentBytes() << "}";
    return oss.str();
  }

  if (type == "forceGC") {
    auto& jsRt = tab->ensureJsRuntime();
    size_t before = jsRt.heap().cellCount();
    size_t freed = jsRt.collectGarbage();
    size_t after = jsRt.heap().cellCount();
    mProfiler.recordMarker(ProfileCategory::Gc, "DevToolsForceGC", 0.0, 0.1,
                           "freed=" + std::to_string(freed));
    std::ostringstream oss;
    oss << "{\"from\":\"memory\",\"ok\":true"
        << ",\"beforeCells\":" << before
        << ",\"afterCells\":" << after
        << ",\"freedCells\":" << freed
        << ",\"totalCollections\":" << jsRt.heap().totalCollections() << "}";
    return oss.str();
  }

  return R"({"from":"memory","error":"unrecognizedPacketType"})";
}

std::string DevToolsServer::handleJsonPacket(std::string_view requestJson) {
  js::Runtime rt;
  js::Value parsed;
  try {
    parsed = js::JsonParse(rt, requestJson);
  } catch (const std::exception& e) {
    return "{\"error\":\"badJson\",\"message\":\"" + EscapeJson(e.what()) + "\"}";
  }
  if (!parsed.isObject() || !parsed.objVal) {
    return R"({"error":"badPacket"})";
  }

  std::string to = GetStrProp(rt, parsed.objVal, "to");
  std::string type = GetStrProp(rt, parsed.objVal, "type");
  chrome::BrowserTab* tab = mEngine.activeTab();

  if (to == "root" || to.empty()) return HandleRoot(type);
  if (to == "inspector") return HandleInspector(type, rt, parsed.objVal, tab);
  if (to == "console") return HandleConsole(type, rt, parsed.objVal, tab);
  if (to == "network") return HandleNetwork(type);
  if (to == "storage") return HandleStorage(type, tab);
  if (to == "profiler") return HandleProfiler(type);
  if (to == "debugger") return HandleDebugger(type, rt, parsed.objVal, tab);
  if (to == "styleEditor") return HandleStyleEditor(type, rt, parsed.objVal, tab);
  if (to == "memory") return HandleMemory(type, tab);

  return "{\"error\":\"noSuchActor\",\"actor\":\"" + EscapeJson(to) + "\"}";
}

std::string DevToolsServer::handleFramedPacket(std::string_view framedRequest) {
  std::string json;
  if (!UnframeRdpPacket(framedRequest, json)) {
    return FrameRdpPacket(R"({"error":"malformedFrame"})");
  }
  return FrameRdpPacket(handleJsonPacket(json));
}

//-----------------------------------------------------------------------------
// DevToolsTcpServer — реальный POSIX TCP-транспорт для Firefox RDP
//-----------------------------------------------------------------------------

namespace {

bool SendAllTcp(int fd, std::string_view data) {
  size_t sent = 0;
  while (sent < data.size()) {
    ssize_t n = ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) return false;
    sent += static_cast<size_t>(n);
  }
  return true;
}

}  // namespace

DevToolsTcpServer::DevToolsTcpServer(DevToolsServer& server) : mServer(server) {}

DevToolsTcpServer::~DevToolsTcpServer() {
  stop();
}

bool DevToolsTcpServer::start(uint16_t port, std::string_view bindHost) {
  if (mRunning.load()) return true;
  mStop.store(false);

  int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) return false;

  int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  std::string hostStr(bindHost);
  if (hostStr.empty() || hostStr == "0.0.0.0") {
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
  } else if (::inet_pton(AF_INET, hostStr.c_str(), &addr.sin_addr) != 1) {
    ::close(fd);
    return false;
  }

  if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    ::close(fd);
    return false;
  }
  if (::listen(fd, 8) != 0) {
    ::close(fd);
    return false;
  }

  sockaddr_in bound{};
  socklen_t boundLen = sizeof(bound);
  if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0) {
    mPort = ntohs(bound.sin_port);
  } else {
    mPort = port;
  }

  mListenFd = fd;
  mRunning.store(true);
  mThread = std::thread([this]() { AcceptLoop(); });
  return true;
}

void DevToolsTcpServer::stop() {
  mStop.store(true);
  if (mThread.joinable()) {
    mThread.join();
  }
  if (mListenFd >= 0) {
    ::close(mListenFd);
    mListenFd = -1;
  }
  mRunning.store(false);
}

void DevToolsTcpServer::AcceptLoop() {
  while (!mStop.load()) {
    pollfd pfd{};
    pfd.fd = mListenFd;
    pfd.events = POLLIN;
    int rc = ::poll(&pfd, 1, 25);
    if (rc <= 0) continue;
    if ((pfd.revents & POLLIN) == 0) continue;

    sockaddr_in peer{};
    socklen_t peerLen = sizeof(peer);
    int clientFd = ::accept(mListenFd, reinterpret_cast<sockaddr*>(&peer), &peerLen);
    if (clientFd < 0) continue;
    ServeClient(clientFd);
    ::close(clientFd);
  }
}

void DevToolsTcpServer::ServeClient(int clientFd) {
  // Стандартное приветствие Firefox Remote Debugging Protocol
  const std::string greeting = FrameRdpPacket(
      R"({"from":"root","applicationType":"browser","testConnectionPrefix":"server0.conn0.","traits":{"sources":true,"networkMonitor":true,"storageInspector":true,"profiler":true,"debugger":true,"styleEditor":true,"memory":true}})");
  if (!SendAllTcp(clientFd, greeting)) return;

  std::string buffer;
  char chunk[4096];
  while (!mStop.load()) {
    pollfd pfd{};
    pfd.fd = clientFd;
    pfd.events = POLLIN;
    int rc = ::poll(&pfd, 1, 25);
    if (rc == 0) continue;
    if (rc < 0) break;

    ssize_t n = ::recv(clientFd, chunk, sizeof(chunk), 0);
    if (n <= 0) break;
    buffer.append(chunk, static_cast<size_t>(n));
    if (buffer.size() > 2 * 1024 * 1024) break;

    std::string reqJson;
    size_t consumed = 0;
    while (UnframeRdpPacket(buffer, reqJson, &consumed)) {
      buffer.erase(0, consumed);
      std::string respJson;
      {
        std::lock_guard<std::mutex> lock(mServerMutex);
        respJson = mServer.handleJsonPacket(reqJson);
      }
      mHandledRequests.fetch_add(1);
      if (!SendAllTcp(clientFd, FrameRdpPacket(respJson))) return;
    }
  }
}

}  // namespace devtools
