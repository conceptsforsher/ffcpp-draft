/* MPL 2.0 - ipc/ipc
 *
 * Реализация Pickle, UnixSocketChannel (AF_UNIX + SCM_RIGHTS), SharedMemory
 * (memfd_create/mmap), ActorRouter и генератора Linux seccomp-bpf.
 */
#include "ipc/ipc.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cerrno>
#include <cstring>

namespace ipc {

//-----------------------------------------------------------------------------
// PickleWriter / PickleReader
//-----------------------------------------------------------------------------

void PickleWriter::writeBool(bool v) {
  mBuf.push_back(v ? 1 : 0);
}

void PickleWriter::writeInt32(int32_t v) {
  writeUint32(static_cast<uint32_t>(v));
}

void PickleWriter::writeUint32(uint32_t v) {
  mBuf.push_back(static_cast<uint8_t>(v & 0xFF));
  mBuf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
  mBuf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
  mBuf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void PickleWriter::writeUint64(uint64_t v) {
  writeUint32(static_cast<uint32_t>(v & 0xFFFFFFFFULL));
  writeUint32(static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFULL));
}

void PickleWriter::writeDouble(double v) {
  uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof(bits));
  writeUint64(bits);
}

void PickleWriter::writeString(std::string_view s) {
  writeUint32(static_cast<uint32_t>(s.size()));
  mBuf.insert(mBuf.end(), s.begin(), s.end());
}

void PickleWriter::writeBytes(const uint8_t* data, size_t len) {
  writeUint32(static_cast<uint32_t>(len));
  if (len > 0 && data) mBuf.insert(mBuf.end(), data, data + len);
}

bool PickleReader::readBool(bool& out) noexcept {
  if (mPos + 1 > mSize) return false;
  out = (mData[mPos++] != 0);
  return true;
}

bool PickleReader::readUint32(uint32_t& out) noexcept {
  if (mPos + 4 > mSize) return false;
  out = static_cast<uint32_t>(mData[mPos]) |
        (static_cast<uint32_t>(mData[mPos + 1]) << 8) |
        (static_cast<uint32_t>(mData[mPos + 2]) << 16) |
        (static_cast<uint32_t>(mData[mPos + 3]) << 24);
  mPos += 4;
  return true;
}

bool PickleReader::readInt32(int32_t& out) noexcept {
  uint32_t u = 0;
  if (!readUint32(u)) return false;
  out = static_cast<int32_t>(u);
  return true;
}

bool PickleReader::readUint64(uint64_t& out) noexcept {
  uint32_t lo = 0, hi = 0;
  if (!readUint32(lo) || !readUint32(hi)) return false;
  out = static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
  return true;
}

bool PickleReader::readDouble(double& out) noexcept {
  uint64_t bits = 0;
  if (!readUint64(bits)) return false;
  std::memcpy(&out, &bits, sizeof(out));
  return true;
}

bool PickleReader::readString(std::string& out) {
  uint32_t len = 0;
  if (!readUint32(len) || mPos + len > mSize) return false;
  out.assign(reinterpret_cast<const char*>(mData + mPos), len);
  mPos += len;
  return true;
}

bool PickleReader::readBytes(std::vector<uint8_t>& out) {
  uint32_t len = 0;
  if (!readUint32(len) || mPos + len > mSize) return false;
  out.assign(mData + mPos, mData + mPos + len);
  mPos += len;
  return true;
}

//-----------------------------------------------------------------------------
// UnixSocketChannel (AF_UNIX + SCM_RIGHTS)
//-----------------------------------------------------------------------------

namespace {

struct WireHeader {
  uint16_t protocol;
  uint16_t msgType;
  uint32_t routingId;
  uint32_t payloadSize;
  uint32_t fdCount;
};

bool WriteAll(int fd, const uint8_t* data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = ::send(fd, data + off, len - off, MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

bool ReadAll(int fd, uint8_t* data, size_t len) {
  size_t off = 0;
  while (off < len) {
    ssize_t n = ::recv(fd, data + off, len - off, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    if (n == 0) return false;
    off += static_cast<size_t>(n);
  }
  return true;
}

}  // namespace

UnixSocketChannel::~UnixSocketChannel() { close(); }

UnixSocketChannel::UnixSocketChannel(UnixSocketChannel&& other) noexcept
    : mFd(other.mFd) {
  other.mFd = -1;
}

UnixSocketChannel& UnixSocketChannel::operator=(
    UnixSocketChannel&& other) noexcept {
  if (this != &other) {
    close();
    mFd = other.mFd;
    other.mFd = -1;
  }
  return *this;
}

void UnixSocketChannel::close() noexcept {
  if (mFd >= 0) {
    ::close(mFd);
    mFd = -1;
  }
}

std::pair<UnixSocketChannel, UnixSocketChannel> UnixSocketChannel::createPair() {
  int fds[2] = {-1, -1};
  if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
    return {UnixSocketChannel(-1), UnixSocketChannel(-1)};
  }
  return {UnixSocketChannel(fds[0]), UnixSocketChannel(fds[1])};
}

bool UnixSocketChannel::send(const IpcMessage& msg) {
  if (mFd < 0) return false;
  WireHeader hdr{
      static_cast<uint16_t>(msg.protocol),
      msg.msgType,
      msg.routingId,
      static_cast<uint32_t>(msg.payload.size()),
      static_cast<uint32_t>(msg.attachedFds.size()),
  };

  struct msghdr mh{};
  struct iovec iov{};
  iov.iov_base = &hdr;
  iov.iov_len = sizeof(hdr);
  mh.msg_iov = &iov;
  mh.msg_iovlen = 1;

  // Прикрепляем файловые дескрипторы через вспомогательные данные SCM_RIGHTS
  std::vector<char> cmsgBuf;
  if (!msg.attachedFds.empty()) {
    size_t fdsBytes = msg.attachedFds.size() * sizeof(int);
    cmsgBuf.assign(CMSG_SPACE(fdsBytes), 0);
    mh.msg_control = cmsgBuf.data();
    mh.msg_controllen = cmsgBuf.size();
    struct cmsghdr* cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(fdsBytes);
    std::memcpy(CMSG_DATA(cm), msg.attachedFds.data(), fdsBytes);
  }

  ssize_t sent = ::sendmsg(mFd, &mh, MSG_NOSIGNAL);
  if (sent != static_cast<ssize_t>(sizeof(hdr))) return false;
  if (!msg.payload.empty()) {
    return WriteAll(mFd, msg.payload.data(), msg.payload.size());
  }
  return true;
}

std::optional<IpcMessage> UnixSocketChannel::recv(int timeoutMs) {
  if (mFd < 0) return std::nullopt;
  if (timeoutMs >= 0) {
    struct pollfd pfd{mFd, POLLIN, 0};
    int pr = ::poll(&pfd, 1, timeoutMs);
    if (pr <= 0) return std::nullopt;
  }

  WireHeader hdr{};
  struct msghdr mh{};
  struct iovec iov{};
  iov.iov_base = &hdr;
  iov.iov_len = sizeof(hdr);
  mh.msg_iov = &iov;
  mh.msg_iovlen = 1;

  constexpr size_t kMaxFds = 16;
  char cmsgBuf[CMSG_SPACE(kMaxFds * sizeof(int))];
  std::memset(cmsgBuf, 0, sizeof(cmsgBuf));
  mh.msg_control = cmsgBuf;
  mh.msg_controllen = sizeof(cmsgBuf);

  ssize_t got = ::recvmsg(mFd, &mh, MSG_CMSG_CLOEXEC);
  if (got != static_cast<ssize_t>(sizeof(hdr))) return std::nullopt;

  IpcMessage msg;
  msg.protocol = static_cast<ProtocolId>(hdr.protocol);
  msg.msgType = hdr.msgType;
  msg.routingId = hdr.routingId;

  for (struct cmsghdr* cm = CMSG_FIRSTHDR(&mh); cm != nullptr;
       cm = CMSG_NXTHDR(&mh, cm)) {
    if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS) {
      size_t payloadLen = cm->cmsg_len - CMSG_LEN(0);
      size_t count = payloadLen / sizeof(int);
      const int* fds = reinterpret_cast<const int*>(CMSG_DATA(cm));
      msg.attachedFds.insert(msg.attachedFds.end(), fds, fds + count);
    }
  }

  if (hdr.payloadSize > 0) {
    if (hdr.payloadSize > 64U * 1024U * 1024U) return std::nullopt;
    msg.payload.resize(hdr.payloadSize);
    if (!ReadAll(mFd, msg.payload.data(), hdr.payloadSize)) {
      for (int fd : msg.attachedFds) ::close(fd);
      return std::nullopt;
    }
  }
  return msg;
}

//-----------------------------------------------------------------------------
// SharedMemory (memfd_create / mmap)
//-----------------------------------------------------------------------------

SharedMemory::~SharedMemory() { close(); }

SharedMemory::SharedMemory(SharedMemory&& other) noexcept
    : mFd(other.mFd), mPtr(other.mPtr), mSize(other.mSize) {
  other.mFd = -1;
  other.mPtr = nullptr;
  other.mSize = 0;
}

SharedMemory& SharedMemory::operator=(SharedMemory&& other) noexcept {
  if (this != &other) {
    close();
    mFd = other.mFd;
    mPtr = other.mPtr;
    mSize = other.mSize;
    other.mFd = -1;
    other.mPtr = nullptr;
    other.mSize = 0;
  }
  return *this;
}

void SharedMemory::close() noexcept {
  if (mPtr) {
    ::munmap(mPtr, mSize);
    mPtr = nullptr;
  }
  if (mFd >= 0) {
    ::close(mFd);
    mFd = -1;
  }
  mSize = 0;
}

SharedMemory SharedMemory::create(size_t sizeBytes, const std::string& name) {
  SharedMemory shm;
  if (sizeBytes == 0) return shm;
  int fd = -1;
#ifdef __linux__
  fd = static_cast<int>(::syscall(SYS_memfd_create, name.c_str(), MFD_CLOEXEC));
#endif
  if (fd < 0) {
    // Запасной путь через неименованный временный файл
    std::string tmpl = "/tmp/" + name + "-XXXXXX";
    fd = ::mkstemp(tmpl.data());
    if (fd >= 0) ::unlink(tmpl.c_str());
  }
  if (fd < 0) return shm;
  if (::ftruncate(fd, static_cast<off_t>(sizeBytes)) != 0) {
    ::close(fd);
    return shm;
  }
  void* ptr = ::mmap(nullptr, sizeBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (ptr == MAP_FAILED) {
    ::close(fd);
    return shm;
  }
  shm.mFd = fd;
  shm.mPtr = ptr;
  shm.mSize = sizeBytes;
  return shm;
}

SharedMemory SharedMemory::attachFd(int fd, size_t sizeBytes) {
  SharedMemory shm;
  if (fd < 0 || sizeBytes == 0) return shm;
  void* ptr = ::mmap(nullptr, sizeBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (ptr == MAP_FAILED) return shm;
  shm.mFd = fd;
  shm.mPtr = ptr;
  shm.mSize = sizeBytes;
  return shm;
}

//-----------------------------------------------------------------------------
// ActorRouter
//-----------------------------------------------------------------------------

void ActorRouter::registerHandler(ProtocolId proto, uint16_t msgType,
                                  Handler fn) {
  mHandlers[MakeKey(proto, msgType)] = std::move(fn);
}

bool ActorRouter::dispatch(const IpcMessage& msg,
                           UnixSocketChannel* replyChannel) const {
  auto it = mHandlers.find(MakeKey(msg.protocol, msg.msgType));
  if (it == mHandlers.end()) return false;
  auto reply = it->second(msg);
  if (reply.has_value() && replyChannel && replyChannel->valid()) {
    return replyChannel->send(*reply);
  }
  return true;
}

//-----------------------------------------------------------------------------
// Linux Sandbox (seccomp-bpf фильтр, аналог security/sandbox/linux/)
//-----------------------------------------------------------------------------

std::vector<BpfInstruction> BuildSeccompFilter(SandboxProfile profile) {
  std::vector<BpfInstruction> prog;
#ifdef __linux__
  auto emit = [&](uint16_t code, uint8_t jt, uint8_t jf, uint32_t k) {
    prog.push_back({code, jt, jf, k});
  };
  // Загружаем номер системного вызова seccomp_data.nr (смещение 0)
  emit(BPF_LD | BPF_W | BPF_ABS, 0, 0,
       static_cast<uint32_t>(offsetof(struct seccomp_data, nr)));

  // Запрещённые сисколлы для песочницы контента (возвращаем EPERM вместо убийства процесса)
  std::vector<uint32_t> denied;
#ifdef SYS_ptrace
  denied.push_back(SYS_ptrace);
#endif
#ifdef SYS_mount
  denied.push_back(SYS_mount);
#endif
#ifdef SYS_reboot
  denied.push_back(SYS_reboot);
#endif
#ifdef SYS_kexec_load
  denied.push_back(SYS_kexec_load);
#endif
  if (profile == SandboxProfile::Content) {
#ifdef SYS_execve
    denied.push_back(SYS_execve);
#endif
#ifdef SYS_chroot
    denied.push_back(SYS_chroot);
#endif
  }

  // Для каждого запрещённого сисколла: если совпал -> SECCOMP_RET_ERRNO | EPERM
  for (uint32_t nr : denied) {
    emit(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, nr);
    emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA));
  }
  // Остальные разрешаем
  emit(BPF_RET | BPF_K, 0, 0, SECCOMP_RET_ALLOW);
#else
  (void)profile;
#endif
  return prog;
}

SandboxResult ApplyLinuxSandbox(SandboxProfile profile, bool enforceSeccomp) {
  SandboxResult res;
  auto filter = BuildSeccompFilter(profile);
  res.filterInstructions = filter.size();

#ifdef __linux__
  if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) == 0) {
    res.noNewPrivsApplied = true;
  }
  if (enforceSeccomp && res.noNewPrivsApplied && !filter.empty()) {
    std::vector<struct sock_filter> raw;
    raw.reserve(filter.size());
    for (const auto& ins : filter) {
      raw.push_back({ins.code, ins.jt, ins.jf, ins.k});
    }
    struct sock_fprog fprog{
        static_cast<unsigned short>(raw.size()),
        raw.data(),
    };
    if (::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &fprog) == 0) {
      res.seccompApplied = true;
      res.statusMessage = "seccomp-bpf filter active";
    } else {
      res.statusMessage = std::string("seccomp unavailable: ") + std::strerror(errno);
    }
  } else {
    res.statusMessage = res.noNewPrivsApplied
                            ? "NO_NEW_PRIVS applied (filter prepared)"
                            : "sandbox dry-run";
  }
#else
  res.statusMessage = "non-linux platform";
#endif
  return res;
}

}  // namespace ipc
