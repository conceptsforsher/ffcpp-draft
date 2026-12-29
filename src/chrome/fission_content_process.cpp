/* MPL 2.0 - chrome/fission_content_process
 *
 * Реализация мультипроцессного ContentParent / ContentChild поверх AF_UNIX IPC,
 * SharedMemory (memfd_create + mmap) и Linux seccomp-bpf.
 */
#include "chrome/fission_content_process.hpp"

#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "security/origin.hpp"

namespace chrome::fission {

namespace {

void CopyFramebufferToShm(const webrender::swgl::Framebuffer& fb,
                          ipc::SharedMemory& shm) {
  if (!shm.valid()) return;
  size_t n = std::min(shm.size(), fb.pixels().size());
  std::memcpy(shm.data(), fb.data(), n);
}

}  // namespace

ContentProcess::~ContentProcess() { shutdown(); }

bool ContentProcess::spawn(std::string siteKey, int viewportW, int viewportH,
                           bool enforceSeccomp) {
  shutdown();
  mSiteKey = std::move(siteKey);
  mWidth = std::max(1, viewportW);
  mHeight = std::max(1, viewportH);

  auto [parentChan, childChan] = ipc::UnixSocketChannel::createPair();
  if (!parentChan.valid() || !childChan.valid()) return false;

  size_t fbBytes = static_cast<size_t>(mWidth) * static_cast<size_t>(mHeight) * 4;
  auto shm = ipc::SharedMemory::create(fbBytes, "ffcpp-fission");
  if (!shm.valid()) return false;

  pid_t pid = ::fork();
  if (pid < 0) return false;

  if (pid == 0) {
    // Дочерний изолированный процесс контента (ContentChild)
    parentChan.close();
    RunChildLoop(std::move(childChan), std::move(shm), mWidth, mHeight,
                 enforceSeccomp);
    ::_exit(0);
  }

  // Родительский процесс (Browser / Parent)
  childChan.close();
  mChildPid = pid;
  mChannel = std::move(parentChan);
  mShm = std::move(shm);
  return true;
}

void ContentProcess::RunChildLoop(ipc::UnixSocketChannel channel,
                                  ipc::SharedMemory shm,
                                  int width, int height,
                                  bool enforceSeccomp) {
  auto sb = ipc::ApplyLinuxSandbox(ipc::SandboxProfile::Content, enforceSeccomp);
  BrowserTab tab(1, width, height);

  while (true) {
    auto msgOpt = channel.recv(10000);
    if (!msgOpt) break;
    const auto& msg = *msgOpt;
    auto type = static_cast<PContentMsg>(msg.msgType);

    if (type == PContentMsg::LoadHtml) {
      ipc::PickleReader rd(msg.payload);
      std::string html, url;
      bool parsed = rd.readString(html) && rd.readString(url);

      ipc::PickleWriter wr;
      if (!parsed) {
        wr.writeBool(false);
        wr.writeString("Malformed LoadHtml payload");
      } else {
        tab.loadHtml(html, url);
        CopyFramebufferToShm(tab.framebuffer(), shm);
        wr.writeBool(true);
        wr.writeString(tab.title());
        wr.writeInt32(static_cast<int32_t>(::getpid()));
        wr.writeBool(sb.seccompApplied);
        wr.writeInt32(tab.framebuffer().width());
        wr.writeInt32(tab.framebuffer().height());
      }
      ipc::IpcMessage reply;
      reply.protocol = ipc::ProtocolId::PContent;
      reply.msgType = static_cast<uint16_t>(PContentMsg::LoadHtmlReply);
      reply.payload = wr.take();
      if (!channel.send(reply)) break;
    } else if (type == PContentMsg::EvalJs) {
      ipc::PickleReader rd(msg.payload);
      std::string code;
      ipc::PickleWriter wr;
      if (!rd.readString(code)) {
        wr.writeBool(false);
        wr.writeString("Malformed EvalJs payload");
      } else {
        auto ev = tab.evalJs(code, true);
        CopyFramebufferToShm(tab.framebuffer(), shm);
        wr.writeBool(ev.ok);
        wr.writeString(ev.ok ? ev.value.toString() : ev.error);
      }
      ipc::IpcMessage reply;
      reply.protocol = ipc::ProtocolId::PContent;
      reply.msgType = static_cast<uint16_t>(PContentMsg::EvalJsReply);
      reply.payload = wr.take();
      if (!channel.send(reply)) break;
    } else if (type == PContentMsg::ProbeSandbox) {
      // Пытаемся выполнить запрещённый syscall execve() — seccomp-bpf обязан вернуть EPERM
      char* const argv[] = {const_cast<char*>("/bin/true"), nullptr};
      char* const envp[] = {nullptr};
      errno = 0;
      int rc = ::execve("/bin/true", argv, envp);
      bool blocked = (rc == -1 && errno == EPERM);

      ipc::PickleWriter wr;
      wr.writeBool(blocked);
      ipc::IpcMessage reply;
      reply.protocol = ipc::ProtocolId::PContent;
      reply.msgType = static_cast<uint16_t>(PContentMsg::ProbeSandboxReply);
      reply.payload = wr.take();
      if (!channel.send(reply)) break;
    } else if (type == PContentMsg::Shutdown) {
      ipc::IpcMessage reply;
      reply.protocol = ipc::ProtocolId::PContent;
      reply.msgType = static_cast<uint16_t>(PContentMsg::ShutdownReply);
      (void)channel.send(reply);
      break;
    }
  }
}

RemoteLoadResult ContentProcess::loadHtml(std::string_view html,
                                          std::string_view url) {
  RemoteLoadResult res;
  if (!isAlive()) {
    res.error = "ContentProcess is not running";
    return res;
  }
  ipc::PickleWriter wr;
  wr.writeString(html);
  wr.writeString(url);

  ipc::IpcMessage req;
  req.protocol = ipc::ProtocolId::PContent;
  req.msgType = static_cast<uint16_t>(PContentMsg::LoadHtml);
  req.payload = wr.take();
  if (!mChannel.send(req)) {
    res.error = "Failed to send LoadHtml over IPC";
    return res;
  }
  auto reply = mChannel.recv(10000);
  if (!reply || reply->msgType != static_cast<uint16_t>(PContentMsg::LoadHtmlReply)) {
    res.error = "No LoadHtmlReply from ContentProcess";
    return res;
  }

  ipc::PickleReader rd(reply->payload);
  bool ok = false;
  if (!rd.readBool(ok)) {
    res.error = "Malformed LoadHtmlReply";
    return res;
  }
  if (!ok) {
    (void)rd.readString(res.error);
    return res;
  }
  res.ok = true;
  (void)rd.readString(res.title);
  (void)rd.readInt32(res.childPid);
  (void)rd.readBool(res.seccompActive);
  (void)rd.readInt32(res.fbWidth);
  (void)rd.readInt32(res.fbHeight);
  return res;
}

RemoteJsResult ContentProcess::evalJs(std::string_view code) {
  RemoteJsResult res;
  if (!isAlive()) {
    res.error = "ContentProcess is not running";
    return res;
  }
  ipc::PickleWriter wr;
  wr.writeString(code);

  ipc::IpcMessage req;
  req.protocol = ipc::ProtocolId::PContent;
  req.msgType = static_cast<uint16_t>(PContentMsg::EvalJs);
  req.payload = wr.take();
  if (!mChannel.send(req)) {
    res.error = "Failed to send EvalJs over IPC";
    return res;
  }
  auto reply = mChannel.recv(10000);
  if (!reply || reply->msgType != static_cast<uint16_t>(PContentMsg::EvalJsReply)) {
    res.error = "No EvalJsReply from ContentProcess";
    return res;
  }

  ipc::PickleReader rd(reply->payload);
  bool ok = false;
  std::string text;
  if (!rd.readBool(ok) || !rd.readString(text)) {
    res.error = "Malformed EvalJsReply";
    return res;
  }
  res.ok = ok;
  if (ok) res.value = std::move(text);
  else res.error = std::move(text);
  return res;
}

bool ContentProcess::probeSandboxBlocksExecve() {
  if (!isAlive()) return false;
  ipc::IpcMessage req;
  req.protocol = ipc::ProtocolId::PContent;
  req.msgType = static_cast<uint16_t>(PContentMsg::ProbeSandbox);
  if (!mChannel.send(req)) return false;
  auto reply = mChannel.recv(5000);
  if (!reply || reply->msgType != static_cast<uint16_t>(PContentMsg::ProbeSandboxReply)) {
    return false;
  }
  ipc::PickleReader rd(reply->payload);
  bool blocked = false;
  return rd.readBool(blocked) && blocked;
}

webrender::ColorU ContentProcess::readSharedPixel(int x, int y) const noexcept {
  if (!mShm.valid() || x < 0 || y < 0 || x >= mWidth || y >= mHeight) {
    return {0, 0, 0, 0};
  }
  size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(mWidth) +
                static_cast<size_t>(x)) * 4;
  if (idx + 3 >= mShm.size()) return {0, 0, 0, 0};
  const uint8_t* p = mShm.data();
  return {p[idx], p[idx + 1], p[idx + 2], p[idx + 3]};
}

void ContentProcess::shutdown() {
  if (mChildPid > 0) {
    if (mChannel.valid()) {
      ipc::IpcMessage req;
      req.protocol = ipc::ProtocolId::PContent;
      req.msgType = static_cast<uint16_t>(PContentMsg::Shutdown);
      (void)mChannel.send(req);
      (void)mChannel.recv(2000);
    }
    mChannel.close();
    int status = 0;
    ::waitpid(mChildPid, &status, 0);
    mChildPid = -1;
  } else {
    mChannel.close();
  }
  mShm.close();
}

//-----------------------------------------------------------------------------
// FissionSiteIsolationManager
//-----------------------------------------------------------------------------

FissionSiteIsolationManager::FissionSiteIsolationManager(int viewportW,
                                                         int viewportH,
                                                         bool enforceSeccomp)
    : mViewportW(std::max(1, viewportW)),
      mViewportH(std::max(1, viewportH)),
      mEnforceSeccomp(enforceSeccomp) {}

FissionSiteIsolationManager::~FissionSiteIsolationManager() { shutdownAll(); }

std::string FissionSiteIsolationManager::siteKeyForUrl(std::string_view url) {
  auto origin = security::Origin::fromUrl(url);
  if (origin.opaque) return "opaque";
  return origin.scheme + "://" + origin.host;
}

ContentProcess* FissionSiteIsolationManager::processForUrl(std::string_view url) {
  std::string key = siteKeyForUrl(url);
  auto it = mProcesses.find(key);
  if (it != mProcesses.end() && it->second->isAlive()) {
    return it->second.get();
  }
  auto proc = std::make_unique<ContentProcess>();
  if (!proc->spawn(key, mViewportW, mViewportH, mEnforceSeccomp)) {
    return nullptr;
  }
  ContentProcess* raw = proc.get();
  mProcesses[key] = std::move(proc);
  return raw;
}

void FissionSiteIsolationManager::shutdownAll() {
  for (auto& [_, p] : mProcesses) {
    if (p) p->shutdown();
  }
  mProcesses.clear();
}

}  // namespace chrome::fission
