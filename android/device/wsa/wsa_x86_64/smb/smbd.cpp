// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's storage as a drive in Windows (github.com/wesmar/wsa-next/discussions/90).
//
// The kernel's SMB server (ksmbd, CONFIG_SMB_SERVER) does the protocol, the signing and the file
// I/O. It asks user space for its settings, accounts and shares over generic netlink ("SMBD_GENL",
// fs/smb/server/ksmbd_netlink.h of our kernel). Samba's ksmbd-tools answer that on Linux but need
// glib; this daemon answers the few questions one share needs:
// - the server: SMB 3.0 to 3.1.1, listening on lo only, started the first time WSA-Next on Windows
//   turns the drive on (an installation that never does has no SMB server running);
// - one account, protocol.h kAccount, with the NT hash the Windows host sends (it derives the
//   password from the seed DPAPI keeps there). Files are touched as media_rw with ext_data_rw and
//   ext_obb_rw, the ids MediaProvider uses, so apps' own folders in Android/data can be read;
// - one share, protocol.h kShare: /data/media/0, the storage apps see as /sdcard. Mounts below it
//   are not followed and the Windows folder WSA mounts there is hidden: the drive would show
//   Windows its own user folder again;
// - no RPC over IPC$ (lists of shares): Windows maps the share by its name.
// Windows reaches the server over vsock (protocol.h): WSA-Next's host listens on a loopback port of
// its own and relays each connection here, and it goes on to 127.0.0.1:445. Nothing on any network
// sees the server, whatever WSA's network mode. All waits block on descriptors, without timeouts.
#define LOG_TAG "wsa-smbd"

#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>  // before linux/vm_sockets.h, which needs struct sockaddr
#include <unistd.h>

#include <linux/genetlink.h>
#include <linux/netlink.h>
#include <linux/vm_sockets.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "log/log.h"
#include "protocol.h"

namespace {

using namespace wsa::smb;

// ---- The kernel's side (fs/smb/server/ksmbd_netlink.h), the parts used here ----

constexpr char kFamilyName[] = "SMBD_GENL";
constexpr uint8_t kFamilyVersion = 1;
constexpr size_t kAccountSize = 48, kHashSize = 18, kShareNameSize = 64;

enum Event : uint8_t {
  kStartingUp = 2,
  kLoginRequest = 4,
  kLoginResponse = 5,
  kShareConfigRequest = 6,
  kShareConfigResponse = 7,
  kTreeConnectRequest = 8,
  kTreeConnectResponse = 9,
  kRpcRequest = 12,
  kRpcResponse = 13,
  kLoginRequestExt = 16,
  kLoginResponseExt = 17,
};

constexpr uint32_t kGlobalSmb2EncryptionOff = 1u << 3;  // loopback and vsock: signing is enough
constexpr int32_t kSigningAuto = 2;
constexpr uint16_t kUserOk = 1u << 0, kUserBadUser = 1u << 3, kUserExtension = 1u << 6;
constexpr uint32_t kShareAvailable = 1u << 0, kShareBrowseable = 1u << 1, kShareWriteable = 1u << 2,
                   kShareOplocks = 1u << 7, kSharePipe = 1u << 8, kShareHideDotFiles = 1u << 9;
constexpr uint16_t kShareNoForcedId = 0xFFFF;
constexpr uint16_t kTreeOk = 0, kTreeNoShare = 2;
constexpr uint16_t kTreeWritable = 1u << 2;
constexpr uint32_t kRpcNotImplemented = 0x40;

struct __attribute__((packed)) StartupRequest {
  uint32_t flags;
  int32_t signing;
  char min_prot[16];
  char max_prot[16];
  char netbios_name[16];
  char work_group[64];
  char server_string[64];
  uint16_t tcp_port;
  uint16_t ipc_timeout;  // seconds; 0: no heartbeat from the kernel
  uint32_t deadtime;
  uint32_t file_max;
  uint32_t smb2_max_write;
  uint32_t smb2_max_read;
  uint32_t smb2_max_trans;
  uint32_t share_fake_fscaps;
  uint32_t sub_auth[3];
  uint32_t smb2_max_credits;
  uint32_t smbd_max_io_size;
  uint32_t max_connections;
  int8_t bind_interfaces_only;
  uint32_t max_ip_connections;
  int8_t reserved[499];
  uint32_t ifc_list_sz;  // followed by the interface names, each with its NUL
};
static_assert(sizeof(StartupRequest) == 744);

struct LoginRequest {
  uint32_t handle;
  char account[kAccountSize];
  uint32_t reserved[16];
};

struct LoginResponse {
  uint32_t handle;
  uint32_t gid;
  uint32_t uid;
  char account[kAccountSize];
  uint16_t status;
  uint16_t hash_sz;
  uint8_t hash[kHashSize];
  uint32_t reserved[16];
};
static_assert(sizeof(LoginResponse) == 148);

struct LoginResponseExt {
  uint32_t handle;
  int32_t ngroups;
  int8_t reserved[128];  // followed by ngroups gid_t
};
static_assert(sizeof(LoginResponseExt) == 136);

struct ShareConfigRequest {
  uint32_t handle;
  char share_name[kShareNameSize];
  uint32_t reserved[16];
};

struct ShareConfigResponse {
  uint32_t handle;
  uint32_t flags;
  uint16_t create_mask;
  uint16_t directory_mask;
  uint16_t force_create_mode;
  uint16_t force_directory_mode;
  uint16_t force_uid;
  uint16_t force_gid;
  char share_name[kShareNameSize];
  uint32_t reserved[111];
  uint32_t payload_sz;
  uint32_t veto_list_sz;  // followed by the veto list, a NUL, then the path and its NUL
};
static_assert(sizeof(ShareConfigResponse) == 536);

struct TreeConnectRequest {
  uint32_t handle;
  uint16_t account_flags;
  uint16_t flags;
  uint64_t session_id;
  uint64_t connect_id;
  char account[kAccountSize];
  char share[kShareNameSize];
  char peer_addr[64];
  uint32_t reserved[16];
};
static_assert(sizeof(TreeConnectRequest) == 264);

struct TreeConnectResponse {
  uint32_t handle;
  uint16_t status;
  uint16_t connection_flags;
  uint32_t reserved[16];
};

struct RpcCommand {
  uint32_t handle;
  uint32_t flags;
  uint32_t payload_sz;
};

// ---- The share ----

constexpr uint32_t kMediaRw = 1023, kExtDataRw = 1078, kExtObbRw = 1079;
// An Android path: WSA runs Android in a container (mount and PID namespaces of its own, made by
// WSA's init from WSL), and the server resolves share paths from the root of the process that
// started it, this one (kernel patch 0004; its kernel threads alone would look in the VM's root).
constexpr char kSharePath[] = "/data/media/0";
// Hidden from Windows: WSA's mount of the Windows user folder. Every folder of /sdcard that Windows
// folders get mounted on belongs here too (the server does not cross mounts anyway).
constexpr char kVetoList[] = "Windows";
constexpr char kIpcShare[] = "IPC$";

std::mutex g_lock;
bool g_active = false;              // a control connection is open
uint64_t g_generation = 0;          // of the newest control connection
std::array<uint8_t, kPasswordHashSize> g_hash{};  // the account's NT hash while active
std::array<uint8_t, kServerSidSize> g_sid{};      // the server SID's sub-authorities, from the host

bool Active() {
  std::lock_guard guard(g_lock);
  return g_active;
}

bool SendAll(int fd, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  while (size > 0) {
    const ssize_t n = TEMP_FAILURE_RETRY(send(fd, p, size, MSG_NOSIGNAL));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

bool RecvAll(int fd, void* data, size_t size) {
  auto* p = static_cast<uint8_t*>(data);
  while (size > 0) {
    const ssize_t n = TEMP_FAILURE_RETRY(recv(fd, p, size, 0));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

template <size_t N>
void Copy(char (&target)[N], const char* text) {
  strlcpy(target, text, N);
}

// ---- Generic netlink ----

constexpr size_t kMessageHeader = NLMSG_HDRLEN, kGenlHeader = GENL_HDRLEN, kAttributeHeader = NLA_HDRLEN;

// Each netlink message in `size` bytes of `data`.
template <class Visitor>
void ForEachMessage(const uint8_t* data, size_t size, Visitor visit) {
  while (size >= sizeof(nlmsghdr)) {
    const auto* h = reinterpret_cast<const nlmsghdr*>(data);
    if (h->nlmsg_len < sizeof(nlmsghdr) || h->nlmsg_len > size) break;
    visit(h);
    const size_t step = NLMSG_ALIGN(h->nlmsg_len);
    if (step >= size) break;
    data += step;
    size -= step;
  }
}

class Netlink {
 public:
  ~Netlink() {
    if (mFd >= 0) close(mFd);
  }

  // Opens the socket and finds the ksmbd family; false on a kernel without the SMB server.
  bool Open() {
    mFd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_GENERIC);
    sockaddr_nl self{};
    self.nl_family = AF_NETLINK;
    if (mFd < 0 || bind(mFd, reinterpret_cast<sockaddr*>(&self), sizeof self) != 0) {
      ALOGE("No generic netlink socket: %s", strerror(errno));
      return false;
    }
    std::vector<uint8_t> name(kFamilyName, kFamilyName + sizeof kFamilyName);
    if (!Send(GENL_ID_CTRL, CTRL_CMD_GETFAMILY, CTRL_ATTR_FAMILY_NAME, name.data(), name.size(), NLM_F_ACK)) return false;
    bool done = false, failed = false;
    while (!done) {
      const ssize_t n = TEMP_FAILURE_RETRY(recv(mFd, mBuffer.data(), mBuffer.size(), 0));
      if (n <= 0) return false;
      ForEachMessage(mBuffer.data(), static_cast<size_t>(n), [&](const nlmsghdr* h) {
        if (h->nlmsg_type == NLMSG_ERROR) {
          const auto* error = reinterpret_cast<const nlmsgerr*>(reinterpret_cast<const uint8_t*>(h) + kMessageHeader);
          if (error->error != 0) {
            ALOGE("No %s family in the kernel (%s): no SMB server", kFamilyName, strerror(-error->error));
            failed = true;
          }
          done = true;
        } else if (h->nlmsg_type == GENL_ID_CTRL) {
          ForEachAttribute(h, [this](uint16_t type, const uint8_t* data, size_t size) {
            if (type == CTRL_ATTR_FAMILY_ID && size >= sizeof(uint16_t)) memcpy(&mFamily, data, sizeof mFamily);
          });
        }
      });
    }
    return !failed && mFamily != 0;
  }

  // One ksmbd message: the attribute's type is the event, as the kernel's handlers expect.
  bool Send(uint8_t event, const void* data, size_t size, uint16_t flags = 0) {
    return Send(mFamily, event, event, data, size, flags);
  }

  // Waits for the kernel's answer to the last request sent with NLM_F_ACK: 0 or -errno.
  int WaitAck() {
    for (;;) {
      const ssize_t n = TEMP_FAILURE_RETRY(recv(mFd, mBuffer.data(), mBuffer.size(), 0));
      if (n <= 0) return -EIO;
      bool answered = false;
      int result = 0;
      ForEachMessage(mBuffer.data(), static_cast<size_t>(n), [&](const nlmsghdr* h) {
        if (h->nlmsg_type == NLMSG_ERROR && h->nlmsg_seq == mSeq) {
          result = reinterpret_cast<const nlmsgerr*>(reinterpret_cast<const uint8_t*>(h) + kMessageHeader)->error;
          answered = true;
        }
      });
      if (answered) return result;
    }
  }

  // Hands each ksmbd request to `handle(event, payload, size)` until the socket fails.
  template <class Handler>
  void Serve(Handler handle) {
    for (;;) {
      const ssize_t n = TEMP_FAILURE_RETRY(recv(mFd, mBuffer.data(), mBuffer.size(), 0));
      if (n < 0 && errno == ENOBUFS) {
        ALOGW("Netlink receive buffer overrun: requests of the SMB server were lost");
        continue;
      }
      if (n <= 0) {
        ALOGE("Netlink receive failed: %s", strerror(errno));
        return;
      }
      ForEachMessage(mBuffer.data(), static_cast<size_t>(n), [&](const nlmsghdr* h) {
        if (h->nlmsg_type != mFamily || h->nlmsg_len < kMessageHeader + kGenlHeader) return;
        const uint8_t event = reinterpret_cast<const genlmsghdr*>(reinterpret_cast<const uint8_t*>(h) + kMessageHeader)->cmd;
        ForEachAttribute(h, [&](uint16_t type, const uint8_t* data, size_t size) {
          if (type == event) handle(event, data, size);
        });
      });
    }
  }

 private:
  bool Send(uint16_t family, uint8_t command, uint16_t attribute, const void* data, size_t size, uint16_t flags) {
    const size_t length = kMessageHeader + kGenlHeader + kAttributeHeader + size;
    std::vector<uint8_t> message(length + 8, 0);
    auto* h = reinterpret_cast<nlmsghdr*>(message.data());
    h->nlmsg_len = static_cast<uint32_t>(length);
    h->nlmsg_type = family;
    h->nlmsg_flags = static_cast<uint16_t>(NLM_F_REQUEST | flags);
    std::lock_guard guard(mSendLock);
    h->nlmsg_seq = ++mSeq;
    auto* g = reinterpret_cast<genlmsghdr*>(message.data() + kMessageHeader);
    g->cmd = command;
    g->version = family == GENL_ID_CTRL ? 1 : kFamilyVersion;
    auto* a = reinterpret_cast<nlattr*>(message.data() + kMessageHeader + kGenlHeader);
    a->nla_len = static_cast<uint16_t>(kAttributeHeader + size);
    a->nla_type = attribute;
    memcpy(message.data() + kMessageHeader + kGenlHeader + kAttributeHeader, data, size);
    sockaddr_nl kernel{};
    kernel.nl_family = AF_NETLINK;
    const ssize_t n = TEMP_FAILURE_RETRY(sendto(mFd, message.data(), length, 0, reinterpret_cast<sockaddr*>(&kernel), sizeof kernel));
    if (n != static_cast<ssize_t>(length)) {
      ALOGE("Netlink send of event %u failed: %s", command, strerror(errno));
      return false;
    }
    return true;
  }

  template <class Visitor>
  static void ForEachAttribute(const nlmsghdr* h, Visitor visit) {
    if (h->nlmsg_len < kMessageHeader + kGenlHeader) return;
    const auto* start = reinterpret_cast<const uint8_t*>(h) + kMessageHeader + kGenlHeader;
    size_t left = h->nlmsg_len - kMessageHeader - kGenlHeader;
    while (left >= kAttributeHeader) {
      const auto* a = reinterpret_cast<const nlattr*>(start);
      if (a->nla_len < kAttributeHeader || a->nla_len > left) break;
      visit(static_cast<uint16_t>(a->nla_type & NLA_TYPE_MASK), start + kAttributeHeader, a->nla_len - kAttributeHeader);
      const size_t step = NLA_ALIGN(a->nla_len);
      if (step >= left) break;
      start += step;
      left -= step;
    }
  }

  int mFd = -1;
  uint16_t mFamily = 0;
  uint32_t mSeq = 0;
  std::mutex mSendLock;
  std::vector<uint8_t> mBuffer = std::vector<uint8_t>(256 * 1024);
};

Netlink g_netlink;

// ---- ksmbd's questions ----

void Login(const uint8_t* data, size_t size, bool extended) {
  if (size < sizeof(LoginRequest)) return;
  LoginRequest request;
  memcpy(&request, data, sizeof request);
  request.account[kAccountSize - 1] = '\0';
  if (extended) {
    // The groups that come with the account (KSMBD_USER_FLAG_EXTENSION below).
    struct {
      LoginResponseExt header;
      uint32_t groups[2];  // gid_t
    } response{};
    static_assert(sizeof response == sizeof(LoginResponseExt) + 2 * sizeof(uint32_t));
    response.header.handle = request.handle;
    response.header.ngroups = 2;
    response.groups[0] = kExtDataRw;
    response.groups[1] = kExtObbRw;
    g_netlink.Send(kLoginResponseExt, &response, sizeof response);
    return;
  }
  LoginResponse response{};
  response.handle = request.handle;
  Copy(response.account, request.account);
  {
    std::lock_guard guard(g_lock);
    if (g_active && strcasecmp(request.account, kAccount) == 0) {
      response.status = kUserOk | kUserExtension;
      response.uid = kMediaRw;
      response.gid = kMediaRw;
      response.hash_sz = static_cast<uint16_t>(g_hash.size());
      memcpy(response.hash, g_hash.data(), g_hash.size());
    } else {
      response.status = kUserBadUser;
    }
  }
  if (response.status == kUserBadUser) ALOGW("Sign-in as \"%s\" refused", request.account);
  g_netlink.Send(kLoginResponse, &response, sizeof response);
}

void ShareConfig(const uint8_t* data, size_t size) {
  if (size < sizeof(ShareConfigRequest)) return;
  ShareConfigRequest request;
  memcpy(&request, data, sizeof request);
  request.share_name[kShareNameSize - 1] = '\0';
  std::vector<uint8_t> message(sizeof(ShareConfigResponse));
  ShareConfigResponse response{};
  response.handle = request.handle;
  response.force_uid = kShareNoForcedId;
  response.force_gid = kShareNoForcedId;
  Copy(response.share_name, request.share_name);
  if (strcasecmp(request.share_name, kIpcShare) == 0) {
    response.flags = kShareAvailable | kSharePipe;
  } else if (strcasecmp(request.share_name, kShare) == 0) {
    response.flags = kShareAvailable | kShareBrowseable | kShareWriteable | kShareOplocks | kShareHideDotFiles;
    response.create_mask = 0660;
    response.directory_mask = 0770;
    response.force_create_mode = 0660;
    response.force_directory_mode = 0770;
    response.veto_list_sz = sizeof kVetoList - 1;
    message.insert(message.end(), kVetoList, kVetoList + sizeof kVetoList);  // with its NUL
    message.insert(message.end(), kSharePath, kSharePath + sizeof kSharePath);
    response.payload_sz = static_cast<uint32_t>(message.size() - sizeof response);
  }  // any other name: flags 0, "no such share"
  memcpy(message.data(), &response, sizeof response);
  g_netlink.Send(kShareConfigResponse, message.data(), message.size());
}

void TreeConnect(const uint8_t* data, size_t size) {
  if (size < sizeof(TreeConnectRequest)) return;
  TreeConnectRequest request;
  memcpy(&request, data, sizeof request);
  request.share[kShareNameSize - 1] = '\0';
  TreeConnectResponse response{};
  response.handle = request.handle;
  response.status = kTreeNoShare;
  if (Active()) {
    if (strcasecmp(request.share, kShare) == 0) {
      response.status = kTreeOk;
      response.connection_flags = kTreeWritable;
    } else if (strcasecmp(request.share, kIpcShare) == 0) {
      response.status = kTreeOk;
    }
  }
  g_netlink.Send(kTreeConnectResponse, &response, sizeof response);
}

void Rpc(const uint8_t* data, size_t size) {
  if (size < sizeof(RpcCommand)) return;
  RpcCommand response{};
  memcpy(&response.handle, data, sizeof response.handle);
  response.flags = kRpcNotImplemented;
  g_netlink.Send(kRpcResponse, &response, sizeof response);
}

void Handle(uint8_t event, const uint8_t* data, size_t size) {
  switch (event) {
    case kLoginRequest: Login(data, size, false); break;
    case kLoginRequestExt: Login(data, size, true); break;
    case kShareConfigRequest: ShareConfig(data, size); break;
    case kTreeConnectRequest: TreeConnect(data, size); break;
    case kRpcRequest: Rpc(data, size); break;
    default: break;  // heartbeats, tree disconnects and logouts need no answer
  }
}

// Starts the kernel's server once; later calls report how that went.
bool StartServer() {
  static std::once_flag once;
  static bool started = false;
  std::call_once(once, [] {
    if (!g_netlink.Open()) return;
    std::vector<uint8_t> message(sizeof(StartupRequest));
    StartupRequest request{};
    request.flags = kGlobalSmb2EncryptionOff;
    request.signing = kSigningAuto;
    Copy(request.min_prot, "SMB3_00");
    Copy(request.max_prot, "SMB3_11");
    Copy(request.netbios_name, "ANDROID");
    Copy(request.work_group, "WORKGROUP");
    Copy(request.server_string, "WSA-Next Android");
    request.tcp_port = 445;
    request.file_max = 10000;
    request.share_fake_fscaps = 64;  // FILE_SUPPORTS_SPARSE_FILES, as ksmbd-tools
    {
      std::lock_guard guard(g_lock);
      static_assert(sizeof request.sub_auth == kServerSidSize);
      memcpy(request.sub_auth, g_sid.data(), sizeof request.sub_auth);  // the server's SID, stable per installation
    }
    request.bind_interfaces_only = 1;
    static constexpr char kInterfaces[] = "lo";
    request.ifc_list_sz = sizeof kInterfaces;
    memcpy(message.data(), &request, sizeof request);
    message.insert(message.end(), kInterfaces, kInterfaces + sizeof kInterfaces);
    if (!g_netlink.Send(kStartingUp, message.data(), message.size(), NLM_F_ACK)) return;
    if (const int error = g_netlink.WaitAck(); error != 0) {
      ALOGE("The SMB server refused to start: %s", strerror(-error));
      return;
    }
    started = true;
    ALOGI("SMB server started on lo:445 (share %s = %s)", kShare, kSharePath);
    std::thread([] { g_netlink.Serve(Handle); }).detach();
  });
  return started;
}

// ---- Connections from the Windows host ----

void Control(int fd) {
  std::array<uint8_t, kPasswordHashSize> hash{};
  std::array<uint8_t, kServerSidSize> sid{};
  if (!RecvAll(fd, hash.data(), hash.size()) || !RecvAll(fd, sid.data(), sid.size())) return;
  uint64_t generation;
  {
    std::lock_guard guard(g_lock);
    g_hash = hash;
    g_sid = sid;  // used by the first start only: the server keeps its SID until Android restarts
    g_active = true;
    generation = ++g_generation;
  }
  hash.fill(0);
  const uint8_t reply = StartServer() ? kStarted : kNotStarted;
  if (reply == kStarted) ALOGI("Drive in Windows turned on");
  if (SendAll(fd, &reply, 1)) {
    char rest;
    while (TEMP_FAILURE_RETRY(read(fd, &rest, 1)) > 0) {
    }
  }
  std::lock_guard guard(g_lock);
  if (g_generation == generation) {
    g_active = false;
    g_hash.fill(0);
    ALOGI("Drive in Windows turned off");
  }
}

// Copies `from` to `to` until `from` ends, then ends the sending direction of `to`.
void Pump(int from, int to) {
  std::vector<uint8_t> buffer(256 * 1024);
  for (;;) {
    const ssize_t n = TEMP_FAILURE_RETRY(read(from, buffer.data(), buffer.size()));
    if (n <= 0 || !SendAll(to, buffer.data(), static_cast<size_t>(n))) break;
  }
  shutdown(to, SHUT_WR);
  shutdown(from, SHUT_RD);
}

void Data(int fd) {
  if (!Active()) return;
  // ::1, not 127.0.0.1: with WSA's mirrored networking, connections from 127.0.0.1 to 127.0.0.1 are
  // routed to Windows (ip rule "from 127.0.0.1 iif lo lookup 127"), to Windows' own SMB server.
  const int server = socket(AF_INET6, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_in6 address{};
  address.sin6_family = AF_INET6;
  address.sin6_port = htons(445);
  address.sin6_addr = in6addr_loopback;
  if (server < 0 || TEMP_FAILURE_RETRY(connect(server, reinterpret_cast<sockaddr*>(&address), sizeof address)) != 0) {
    ALOGE("Cannot reach the SMB server on [::1]:445: %s", strerror(errno));
    if (server >= 0) close(server);
    return;
  }
  std::thread back(Pump, server, fd);
  Pump(fd, server);
  back.join();
  close(server);
}

void Serve(int fd) {
  uint32_t magic = 0;
  if (RecvAll(fd, &magic, sizeof magic)) {
    if (magic == kControlMagic) Control(fd);
    else if (magic == kDataMagic) Data(fd);
    else ALOGW("Unknown connection 0x%08x refused", magic);
  }
  close(fd);
}

}  // namespace

int main() {
  signal(SIGPIPE, SIG_IGN);
  const int listener = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
  sockaddr_vm addr{};
  addr.svm_family = AF_VSOCK;
  addr.svm_cid = VMADDR_CID_ANY;
  addr.svm_port = kPort;
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(listener, 16) != 0) {
    ALOGE("Cannot listen on vsock port 0x%08x: %s", kPort, strerror(errno));
    return 1;
  }
  for (;;) {
    sockaddr_vm peer{};
    socklen_t size = sizeof peer;
    const int fd = TEMP_FAILURE_RETRY(accept4(listener, reinterpret_cast<sockaddr*>(&peer), &size, SOCK_CLOEXEC));
    if (fd < 0) continue;
    if (peer.svm_cid != VMADDR_CID_HOST) {
      ALOGW("Connection from CID %u refused", peer.svm_cid);
      close(fd);
      continue;
    }
    std::thread(Serve, fd).detach();
  }
}
