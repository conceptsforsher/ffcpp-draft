/* MPL 2.0 - ipc/ipc
 *
 * Межпроцессное взаимодействие (IPC) и песочница Linux для мультипроцессной
 * архитектуры Firefox (Electrolysis / Fission):
 *   - бинарный кодек Pickle / IpcMessage (аналог ipc/chromium/src/base/pickle.h)
 *   - UnixSocketChannel поверх AF_UNIX + SCM_RIGHTS (передача файловых дескрипторов!)
 *   - SharedMemory поверх memfd_create / shm_open + mmap (нулевое копирование фреймов)
 *   - типизированный маршрутизатор акторов ActorRouter (PContent / PBrowser / PGPU / PSocket)
 *   - Linux Sandbox: генератор seccomp-bpf фильтра (sock_filter) и PR_SET_NO_NEW_PRIVS
 */
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ipc {

//-----------------------------------------------------------------------------
// Бинарный сериализатор Pickle (ipc/chromium/src/base/pickle.h)
//-----------------------------------------------------------------------------

class PickleWriter {
 public:
  void writeBool(bool v);
  void writeInt32(int32_t v);
  void writeUint32(uint32_t v);
  void writeUint64(uint64_t v);
  void writeDouble(double v);
  void writeString(std::string_view s);
  void writeBytes(const uint8_t* data, size_t len);

  const std::vector<uint8_t>& data() const noexcept { return mBuf; }
  std::vector<uint8_t> take() noexcept { return std::move(mBuf); }

 private:
  std::vector<uint8_t> mBuf;
};

class PickleReader {
 public:
  PickleReader(const uint8_t* data, size_t size) noexcept
      : mData(data), mSize(size) {}
  explicit PickleReader(const std::vector<uint8_t>& buf) noexcept
      : mData(buf.data()), mSize(buf.size()) {}

  bool readBool(bool& out) noexcept;
  bool readInt32(int32_t& out) noexcept;
  bool readUint32(uint32_t& out) noexcept;
  bool readUint64(uint64_t& out) noexcept;
  bool readDouble(double& out) noexcept;
  bool readString(std::string& out);
  bool readBytes(std::vector<uint8_t>& out);

  size_t remaining() const noexcept { return mSize - mPos; }

 private:
  const uint8_t* mData{nullptr};
  size_t mSize{0};
  size_t mPos{0};
};

//-----------------------------------------------------------------------------
// Сообщение IPC и каналы AF_UNIX с передачей FD через SCM_RIGHTS
//-----------------------------------------------------------------------------

enum class ProtocolId : uint16_t {
  PContent = 1,
  PBrowser = 2,
  PGPU = 3,
  PSocket = 4,
};

struct IpcMessage {
  ProtocolId protocol{ProtocolId::PContent};
  uint16_t msgType{0};
  uint32_t routingId{0};
  std::vector<uint8_t> payload;
  std::vector<int> attachedFds;  // Передаются ядром через SCM_RIGHTS
};

class UnixSocketChannel {
 public:
  UnixSocketChannel() = default;
  explicit UnixSocketChannel(int fd) noexcept : mFd(fd) {}
  ~UnixSocketChannel();

  UnixSocketChannel(const UnixSocketChannel&) = delete;
  UnixSocketChannel& operator=(const UnixSocketChannel&) = delete;
  UnixSocketChannel(UnixSocketChannel&& other) noexcept;
  UnixSocketChannel& operator=(UnixSocketChannel&& other) noexcept;

  // Создаёт связанную пару каналов через socketpair(AF_UNIX, SOCK_STREAM).
  static std::pair<UnixSocketChannel, UnixSocketChannel> createPair();

  bool valid() const noexcept { return mFd >= 0; }
  int fd() const noexcept { return mFd; }
  void close() noexcept;

  bool send(const IpcMessage& msg);
  std::optional<IpcMessage> recv(int timeoutMs = 5000);

 private:
  int mFd{-1};
};

//-----------------------------------------------------------------------------
// Разделяемая память SharedMemory (memfd_create / shm_open + mmap)
//-----------------------------------------------------------------------------

class SharedMemory {
 public:
  SharedMemory() = default;
  ~SharedMemory();

  SharedMemory(const SharedMemory&) = delete;
  SharedMemory& operator=(const SharedMemory&) = delete;
  SharedMemory(SharedMemory&& other) noexcept;
  SharedMemory& operator=(SharedMemory&& other) noexcept;

  static SharedMemory create(size_t sizeBytes, const std::string& name = "ffcpp-shm");
  static SharedMemory attachFd(int fd, size_t sizeBytes);

  bool valid() const noexcept { return mPtr != nullptr && mFd >= 0; }
  int fd() const noexcept { return mFd; }
  size_t size() const noexcept { return mSize; }
  uint8_t* data() noexcept { return static_cast<uint8_t*>(mPtr); }
  const uint8_t* data() const noexcept { return static_cast<const uint8_t*>(mPtr); }
  void close() noexcept;

 private:
  int mFd{-1};
  void* mPtr{nullptr};
  size_t mSize{0};
};

//-----------------------------------------------------------------------------
// Маршрутизатор акторов (IPDL ActorRouter)
//-----------------------------------------------------------------------------

class ActorRouter {
 public:
  using Handler = std::function<std::optional<IpcMessage>(const IpcMessage&)>;

  void registerHandler(ProtocolId proto, uint16_t msgType, Handler fn);
  bool dispatch(const IpcMessage& msg, UnixSocketChannel* replyChannel = nullptr) const;
  size_t handlerCount() const noexcept { return mHandlers.size(); }

 private:
  static uint32_t MakeKey(ProtocolId p, uint16_t t) noexcept {
    return (static_cast<uint32_t>(p) << 16) | static_cast<uint32_t>(t);
  }
  std::unordered_map<uint32_t, Handler> mHandlers;
};

//-----------------------------------------------------------------------------
// Песочница Linux (security/sandbox/linux/SandboxFilter.cpp)
//-----------------------------------------------------------------------------

enum class SandboxProfile : uint8_t {
  Content = 0,  // Запрет execve, ptrace, mount, socket(AF_INET) и записи в ФС
  Gpu,
  Socket,
};

struct BpfInstruction {
  uint16_t code{0};
  uint8_t jt{0};
  uint8_t jf{0};
  uint32_t k{0};
};

struct SandboxResult {
  bool noNewPrivsApplied{false};
  bool seccompApplied{false};
  size_t filterInstructions{0};
  std::string statusMessage;
};

// Генерация реальной BPF-программы seccomp для заданного профиля процесса.
std::vector<BpfInstruction> BuildSeccompFilter(SandboxProfile profile);

// Применение PR_SET_NO_NEW_PRIVS и (опционально) seccomp-bpf к текущему процессу.
SandboxResult ApplyLinuxSandbox(SandboxProfile profile, bool enforceSeccomp = false);

}  // namespace ipc
