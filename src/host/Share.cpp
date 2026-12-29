// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Windows.h>
#include <bcrypt.h>
#include <lm.h>
#include <ShlObj.h>
#include <Dbt.h>
#include "host/Share.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "host/Identity.h"
#include "support/Common.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cwctype>
#include <format>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "netapi32.lib")
#pragma comment(lib, "ws2_32.lib")

namespace WN::Host {
namespace {

// device/wsa/wsa_x86_64/smb/protocol.h
constexpr std::uint32_t kControlMagic = 0x43424D53;  // 'S','M','B','C'
constexpr std::uint32_t kDataMagic = 0x44424D53;     // 'S','M','B','D'
constexpr char kStarted = 'K';
constexpr wchar_t kAccount[] = L"wsa-next";

constexpr char kServer[] = "127.0.0.1";
constexpr wchar_t kRemote[] = L"\\\\127.0.0.1\\Android";
constexpr wchar_t kLabelKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MountPoints2\\##127.0.0.1#Android";
constexpr char kPasswordLabel[] = "WSA-Next Android drive password 1";  // HMAC message (host/Identity.h)
constexpr char kSidLabel[] = "WSA-Next Android drive SID 1";            // the server SID: apart from the password
constexpr std::size_t kSidSize = 12;                                     // its three sub-authorities
constexpr wchar_t kDriveSetting[] = L"AndroidDriveLetter";  // active letter or UNC path
constexpr wchar_t kLastDriveSetting[] = L"AndroidDriveLast";  // the letter mapped last: taken again when free
constexpr wchar_t kPortSetting[] = L"AndroidDrivePort";       // the port used last: taken again when free
constexpr wchar_t kMadeKey[] = L"Software\\KVC\\WSA-Next\\AndroidDriveMade";
constexpr unsigned kConnectLimitMs = 10000;
constexpr unsigned kMapLimitMs = 60000;  // how long the drive is tried again
constexpr int kMapPauseMs = 500;
constexpr unsigned kRemapLimitMs = 2000;
// Windows starts writing out a file's cached data about 3 s after the write: nothing sent for kQuietMs
// means that all of it is out. kWriteOutMs leaves this host's end within the ten seconds Stop() and
// WSA-Next Setup give it.
constexpr ULONGLONG kQuietMs = 4000;
constexpr ULONGLONG kWriteOutMs = 8000;
// How long this host's end waits for Explorer to take the last notice, that the drive is gone. Without
// it This PC would go on showing the drive.
constexpr std::chrono::milliseconds kLastNoticeLimit{1000};
constexpr std::size_t kMaxRelays = 64;
constexpr DWORD kAlternativePortBuild = 26100;

// The share's password: 24 characters from the installation's secret (host/Identity.h).
std::wstring Password() {
    auto key = IdentityKey(kPasswordLabel);
    if (!key) return {};
    static constexpr wchar_t kChars[] = L"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::wstring password;
    for (std::size_t i = 0; i + 2 < 18; i += 3) {
        const std::uint32_t bits = (std::uint32_t{(*key)[i]} << 16) | (std::uint32_t{(*key)[i + 1]} << 8) | (*key)[i + 2];
        for (int shift = 18; shift >= 0; shift -= 6) password += kChars[(bits >> shift) & 63];
    }
    SecureZeroMemory(key->data(), key->size());
    return password;
}

// MD4 of the UTF-16LE password: what the SMB server checks NTLM sign-ins against.
std::optional<std::array<BYTE, 16>> NtHash(const std::wstring& password) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    std::array<BYTE, 16> hash{};
    const bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_MD4_ALGORITHM, nullptr, 0)) &&
                    BCRYPT_SUCCESS(BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(password.data())),
                                              static_cast<ULONG>(password.size() * sizeof(wchar_t)), hash.data(), static_cast<ULONG>(hash.size())));
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return std::nullopt;
    return hash;
}

// The user's shell (Explorer) token, to impersonate: drive letters belong to a logon session, and
// this elevated host has another one than the desktop. Empty when the shell is not this user's or
// is elevated too (UAC off): this process' own session is then the desktop's.
KernelHandle ShellToken() {
    const HWND shell = GetShellWindow();
    DWORD pid = 0;
    if (!shell || !GetWindowThreadProcessId(shell, &pid) || pid == 0) return {};
    const KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    KernelHandle token, impersonation;
    if (!process || !OpenProcessToken(process.get(), TOKEN_DUPLICATE | TOKEN_QUERY, token.put()) || !SameUser(token.get())) return {};
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenElevation, &elevation, sizeof elevation, &size) || elevation.TokenIsElevated) return {};
    if (!DuplicateTokenEx(token.get(), TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation, TokenImpersonation, impersonation.put()))
        return {};
    return impersonation;
}

// One logon session: mappings belong to it. `token` is the shell's to impersonate, or null for
// this process's own session. Windows gives an id once between two starts of the PC.
struct Logon {
    HANDLE token = nullptr;
    std::uint64_t id = 0;
};

Logon LogonOf(HANDLE token) {
    KernelHandle own;
    if (!token && !OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, own.put())) return {};
    TOKEN_STATISTICS statistics{};
    DWORD size = 0;
    if (!GetTokenInformation(token ? token : own.get(), TokenStatistics, &statistics, sizeof statistics, &size)) return {token, 0};
    const LUID& id = statistics.AuthenticationId;
    return {token, (static_cast<std::uint64_t>(static_cast<DWORD>(id.HighPart)) << 32) | id.LowPart};
}

// Runs this thread as the shell's user while it lives (nothing to do for an empty token).
class AsShellUser {
public:
    explicit AsShellUser(HANDLE token) : m_on(token && SetThreadToken(nullptr, token)) {}
    ~AsShellUser() {
        if (m_on) RevertToSelf();
    }
    AsShellUser(const AsShellUser&) = delete;
    AsShellUser& operator=(const AsShellUser&) = delete;

private:
    bool m_on;
};

// The mappings this host made: one value "<logon session> <letter or path>" each, written before the
// mapping and deleted after it. A host that was killed leaves its values, and the next one knows by
// them which mappings are its own. The key is volatile: Windows drops it when the PC restarts, as it
// drops the mappings, and a session's id never comes back before that.
std::wstring MadeName(const Logon& logon, const std::wstring& path) { return std::format(L"{:X} {}", logon.id, path); }

void RememberMade(const Logon& logon, const std::wstring& path) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kMadeKey, 0, nullptr, REG_OPTION_VOLATILE, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    const DWORD one = 1;
    RegSetValueExW(key, MadeName(logon, path).c_str(), 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one);
    RegCloseKey(key);
}

void ForgetMade(const Logon& logon, const std::wstring& path) {
    RegDeleteKeyValueW(HKEY_CURRENT_USER, kMadeKey, MadeName(logon, path).c_str());
}

bool Made(const Logon& logon, const std::wstring& path) {
    return RegGetValueW(HKEY_CURRENT_USER, kMadeKey, MadeName(logon, path).c_str(), RRF_RT_REG_DWORD, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

// The session's mapped drives: their letters, and the mappings of this share.
struct Uses {
    DWORD letters = 0;
    std::vector<std::wstring> ours;
    bool unc = false;
    DWORD open = 0;  // what is open there in any session, a file only read for up to 13 s more
};

Uses SessionUses(const Logon& logon) {
    const AsShellUser asUser(logon.token);
    Uses uses;
    USE_INFO_2* list = nullptr;
    DWORD read = 0, total = 0;
    if (NetUseEnum(nullptr, 2, reinterpret_cast<LPBYTE*>(&list), MAX_PREFERRED_LENGTH, &read, &total, nullptr) == NERR_Success) {
        for (DWORD i = 0; i < read; ++i) {
            const auto& use = list[i];
            // Ours: made with this host's account, which nobody else has. One that lost its server (a
            // host that was killed left it) comes with the Windows user's name in its place: ours
            // then when this host wrote it down. A user's own share of the same name stays alone.
            const wchar_t* local = use.ui2_local;
            const bool letterless = !local || !local[0];
            // Without a letter a lost one is nobody's loss, whoever made it: Windows makes it again when
            // a program goes there, and it would refuse ours. Programs that open the drive by its path
            // instead of the letter leave such ones.
            const bool ours = use.ui2_remote && _wcsicmp(use.ui2_remote, kRemote) == 0 &&
                              ((use.ui2_username && _wcsicmp(use.ui2_username, kAccount) == 0) ||
                               (use.ui2_status != USE_OK && (letterless || Made(logon, local))));
            if (ours) uses.open = (std::max)(uses.open, use.ui2_refcount);
            if (letterless) {
                if (ours) uses.unc = true;
                continue;
            }
            if (local[1] != L':') continue;
            const wchar_t letter = static_cast<wchar_t>(std::towupper(local[0]));
            if (letter < L'A' || letter > L'Z') continue;
            uses.letters |= 1u << (letter - L'A');
            if (ours) uses.ours.emplace_back(local);
        }
    }
    if (list) NetApiBufferFree(list);
    return uses;
}

// The drive letter or UNC path for the log.
std::string Ascii(const std::wstring& text) {
    std::string out;
    for (const wchar_t c : text) out += static_cast<char>(c);
    return out;
}

// A letter free in `used`, from Z: down, the one mapped last first.
std::wstring FreeLetter(DWORD used) {
    const std::wstring last = Settings::Read(kLastDriveSetting);
    if (last.size() == 2 && last[0] >= L'D' && last[0] <= L'Z' && !(used & (1u << (last[0] - L'A')))) return last;
    for (wchar_t c = L'Z'; c >= L'D'; --c)
        if (!(used & (1u << (c - L'A')))) return std::wstring{c, L':'};
    return {};
}

// net use <letter> \\127.0.0.1\Android /TCPPORT:<port> /user:wsa-next <password>, not persistent.
DWORD Map(const std::wstring& letter, const std::wstring& password, std::uint16_t port, TRANSPORT_TYPE type) {
    std::array<BYTE, sizeof(USE_OPTION_TRANSPORT_PARAMETERS) + sizeof(TRANSPORT_INFO)> options{};
    const USE_OPTION_TRANSPORT_PARAMETERS header{USE_OPTION_TRANSPORT_PARAMS, static_cast<USHORT>(options.size()), 0};
    TRANSPORT_INFO transport{};
    transport.Type = type;
    transport.TcpPort = port;
    transport.Flags = TcpPortSetFlag;
    std::memcpy(options.data(), &header, sizeof header);
    std::memcpy(options.data() + sizeof header, &transport, sizeof transport);
    std::wstring local = letter, remote = kRemote, user = kAccount, secret = password;
    USE_INFO_5 info{};
    USE_INFO_2& use = info.ui4_ui3.ui3_ui2;
    // A null local name authenticates this UNC path without reserving a letter.
    use.ui2_local = local.empty() ? nullptr : local.data();
    use.ui2_remote = remote.data();
    use.ui2_password = secret.data();
    use.ui2_asg_type = USE_DISKDEV;
    use.ui2_username = user.data();
    info.ui5_use_options_length = static_cast<DWORD>(options.size());
    info.ui5_use_options = options.data();
    DWORD parameter = 0;
    const DWORD status = NetUseAdd(nullptr, 5, reinterpret_cast<LPBYTE>(&info), &parameter);
    SecureZeroMemory(secret.data(), secret.size() * sizeof(wchar_t));
    return status;
}

// Removes a mapping of this host's own from the session. With USE_NOFORCE Windows refuses while a
// program has a file open through the letter, but takes a path without one away all the same (letGo in
// Session looks first). With USE_LOTS_OF_FORCE it drops what it has not written out of open files yet:
// only for a mapping whose server is gone, or whose time is up. One that stays is still written down
// for the next try.
bool Unmap(const Logon& logon, const std::wstring& letter, DWORD force) {
    std::wstring name = letter.empty() ? kRemote : letter;
    DWORD status;
    {
        const AsShellUser asUser(logon.token);
        status = NetUseDel(nullptr, name.data(), force);
    }
    const bool gone = status == NERR_Success || status == ERROR_NOT_CONNECTED;
    if (gone) ForgetMade(logon, name);
    else if (force != USE_NOFORCE || (status != NERR_OpenFiles && status != NERR_DevInUse))
        Bt::Log("android drive: Windows keeps {} (error {})", Ascii(name), status);
    return gone;
}

// A slow shell must not hold up ReleaseAndroidDrive or the end of the session. One
// callback delivers changes in order, keeping only the latest pending change per
// letter. It owns the data it needs and never calls the shell under the queue lock.
struct DriveChange {
    wchar_t drive;
    bool added;
};
std::mutex g_changesLock;
std::condition_variable g_changesSent;
DriveChange g_changes[26]{};
unsigned g_changeCount = 0;
bool g_notifying = false;

bool Superseded(wchar_t drive) {
    const std::lock_guard guard(g_changesLock);
    return std::any_of(g_changes, g_changes + g_changeCount, [drive](DriveChange c) { return c.drive == drive; });
}

// The drive came or went. NetUseAdd, unlike `net use` (MPR), tells nobody: Explorer learns of a network
// drive from the WM_DEVICECHANGE broadcast MPR sends (the system copies the structure to every
// window; sent without waiting on a window that hangs), and the shell's change notification.
void NotifyExplorer(DriveChange change) {
    const KernelHandle shellToken = ShellToken();
    const AsShellUser asUser(shellToken.get());
    if (Superseded(change.drive)) return;
    DEV_BROADCAST_VOLUME volume{};
    volume.dbcv_size = sizeof volume;
    volume.dbcv_devicetype = DBT_DEVTYP_VOLUME;
    volume.dbcv_unitmask = 1u << (change.drive - L'A');
    volume.dbcv_flags = DBTF_NET;
    DWORD recipients = BSM_APPLICATIONS;
    BroadcastSystemMessageW(BSF_FORCEIFHUNG | BSF_NOHANG | BSF_NOTIMEOUTIFNOTHUNG, &recipients, WM_DEVICECHANGE,
                            change.added ? DBT_DEVICEARRIVAL : DBT_DEVICEREMOVECOMPLETE, reinterpret_cast<LPARAM>(&volume));
    if (Superseded(change.drive)) return;
    const wchar_t root[]{change.drive, L':', L'\\', 0};
    SHChangeNotify(change.added ? SHCNE_DRIVEADD : SHCNE_DRIVEREMOVED, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, root, nullptr);
    // An already open This PC can still show the old list even when a new file
    // picker sees the mapping. Refresh that virtual folder in Explorer's session.
    if (Superseded(change.drive)) return;
    PIDLIST_ABSOLUTE computer = nullptr;
    if (SUCCEEDED(SHGetKnownFolderIDList(FOLDERID_ComputerFolder, KF_FLAG_DEFAULT, nullptr, &computer))) {
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST | SHCNF_FLUSHNOWAIT, computer, nullptr);
        CoTaskMemFree(computer);
    }
}

void CALLBACK SendDriveChanges(PTP_CALLBACK_INSTANCE, void*) {
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        DriveChange change;
        {
            const std::lock_guard guard(g_changesLock);
            if (!g_changeCount) {
                g_notifying = false;
                g_changesSent.notify_all();
                break;
            }
            change = g_changes[0];
            std::move(g_changes + 1, g_changes + g_changeCount, g_changes);
            --g_changeCount;
        }
        NotifyExplorer(change);
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

void TellExplorer(bool added, const std::wstring& letter) {
    if (letter.size() != 2 || letter[0] < L'A' || letter[0] > L'Z' || letter[1] != L':') return;
    const std::lock_guard guard(g_changesLock);
    const auto end = std::remove_if(g_changes, g_changes + g_changeCount, [&](DriveChange c) { return c.drive == letter[0]; });
    *end = {letter[0], added};
    g_changeCount = static_cast<unsigned>(end - g_changes) + 1;
    if (!g_notifying) g_notifying = TrySubmitThreadpoolCallback(SendDriveChanges, nullptr, nullptr) != FALSE;
}

// Copies `from` to `to` until either side ends, then ends the sending direction. Sets `passed`, where
// there is one, for each piece.
void Pump(SOCKET from, SOCKET to, HANDLE passed = nullptr) {
    std::vector<char> buffer(256 * 1024);
    for (;;) {
        const int n = recv(from, buffer.data(), static_cast<int>(buffer.size()), 0);
        if (n <= 0) break;
        for (int done = 0; done < n;) {
            const int sent = send(to, buffer.data() + done, n - done, 0);
            if (sent <= 0) {
                shutdown(from, SD_BOTH);
                return;
            }
            done += sent;
        }
        if (passed) SetEvent(passed);
    }
    shutdown(to, SD_SEND);
}

// One connection of Windows' SMB client: to the server in Android over vsock, then both ways.
void Relay(SOCKET client, HANDLE sent, std::stop_token stop) {
    const auto vm = static_cast<SOCKET>(Guest::ConnectWhenReady(kSharePort, stop, kConnectLimitMs, [] {}));
    if (vm == INVALID_SOCKET) {
        closesocket(client);
        return;
    }
    const std::uint32_t magic = kDataMagic;
    if (send(vm, reinterpret_cast<const char*>(&magic), sizeof magic, 0) == sizeof magic) {
        // A Hyper-V socket's shutdown only tells Android: a read of an Android that does not answer
        // any more ends only when cancelled (see Guest::Serve).
        const std::stop_callback end(stop, [client, vm] {
            for (const SOCKET s : {client, vm}) {
                shutdown(s, SD_BOTH);
                CancelIoEx(reinterpret_cast<HANDLE>(s), nullptr);
            }
        });
        std::jthread back([client, vm] { Pump(vm, client); });
        Pump(client, vm, sent);
    }
    closesocket(vm);
    closesocket(client);
}

// A listener on 127.0.0.1, on the port used last when it is free, else on one Windows picks. Windows
// takes one port per server: while it still holds something of the last connection (a file a program
// kept open), it refuses another port (0xC05D000B) or does not find the server (error 53).
SOCKET Listen(std::uint16_t& port) {
    for (const auto wanted : {static_cast<std::uint16_t>(Settings::ReadDword(kPortSetting, 0)), std::uint16_t{0}}) {
        const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener == INVALID_SOCKET) return listener;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(wanted);
        inet_pton(AF_INET, kServer, &address.sin_addr);
        int size = sizeof address;
        if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0 && listen(listener, SOMAXCONN) == 0 &&
            getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0) {
            port = ntohs(address.sin_port);
            Settings::WriteDword(kPortSetting, port);
            return listener;
        }
        const int error = WSAGetLastError();
        closesocket(listener);
        WSASetLastError(error);
    }
    return INVALID_SOCKET;
}

// Blocks until the control connection ends (Android or WSA ended, or a stop shut it down).
void WaitForEnd(SOCKET control) {
    char rest;
    while (recv(control, &rest, 1, 0) > 0) {
    }
}

// Whether the control connection ends within `ms`.
bool Ended(SOCKET control, int ms) {
    WSAPOLLFD poll{control, POLLRDNORM, 0};
    return WSAPoll(&poll, 1, ms) != 0;
}

// Takes the SMB client's connections until the listener is closed (`closed` set first), each one
// relayed to Android on a thread of its own, which sets `sent` for what Windows sends. Returning stops
// and joins the relays.
void Accept(SOCKET listener, HANDLE sent, const std::atomic<bool>& closed) {
    struct Running {
        std::jthread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::list<Running> relays;
    for (;;) {
        const SOCKET client = accept(listener, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (closed) break;
            if (const int error = WSAGetLastError(); error != WSAECONNRESET) {
                Bt::Log("android drive: accept failed (error {})", error);
                break;
            }
            continue;
        }
        std::erase_if(relays, [](const Running& r) { return r.done->load(); });
        if (relays.size() >= kMaxRelays) {
            closesocket(client);
            continue;
        }
        auto done = std::make_shared<std::atomic<bool>>(false);
        relays.push_back({std::jthread([client, sent, done](std::stop_token s) {
                              Relay(client, sent, s);
                              *done = true;
                          }),
                          done});
    }
}

// How the drive lets go of its mappings without force, while it has them (ReleaseAndroidDrive).
std::mutex g_letGoLock;
std::function<DriveRelease()> g_letGo;

// One control connection to wsa-smbd: the drive while it lasts.
void Session(SOCKET control, std::stop_token stop, const std::array<BYTE, 16>& hash, const std::array<BYTE, kSidSize>& sid,
             const std::wstring& password, bool unc) {
    std::array<char, sizeof kControlMagic + 16 + kSidSize> hello{};
    std::memcpy(hello.data(), &kControlMagic, sizeof kControlMagic);
    std::memcpy(hello.data() + sizeof kControlMagic, hash.data(), hash.size());
    std::memcpy(hello.data() + sizeof kControlMagic + hash.size(), sid.data(), sid.size());
    char reply = 0;
    const bool sent = send(control, hello.data(), static_cast<int>(hello.size()), 0) == static_cast<int>(hello.size());
    SecureZeroMemory(hello.data(), hello.size());
    if (!sent || recv(control, &reply, 1, 0) != 1) return;
    if (reply != kStarted) {
        Bt::Log("android drive: Android's kernel has no SMB server");
        WaitForEnd(control);  // a session that ends would be connected again at once
        return;
    }

    std::uint16_t port = 0;
    const SOCKET listener = Listen(port);
    if (listener == INVALID_SOCKET) {
        Bt::Log("android drive: cannot listen on {} (error {})", kServer, WSAGetLastError());
        WaitForEnd(control);
        return;
    }
    std::atomic<bool> closed{false};
    // Windows' SMB client connects while NetUseAdd runs: connections are taken from the start.
    std::jthread acceptor([listener, &closed] { Accept(listener, AndroidDriveTraffic(), closed); });
    const std::stop_callback onStop(stop, [control] { shutdown(control, SD_BOTH); });

    // Connect in both the desktop and elevated logon sessions. Drive mode needs
    // a letter free in both. With UAC off or for a standard user the two are one.
    // Remove stale connections from an earlier host before connecting again.
    const KernelHandle shellToken = ShellToken();
    const Logon desktop = LogonOf(shellToken.get()), elevated = LogonOf(nullptr);
    const bool separate = desktop.id != elevated.id;
    // The letters the session uses, after removing our mappings there: their server is gone, or their
    // time is up.
    auto clearIn = [](const Logon& logon) {
        Uses uses = SessionUses(logon);
        if (uses.unc) (void)Unmap(logon, {}, USE_LOTS_OF_FORCE);
        for (const std::wstring& old : uses.ours)
            if (Unmap(logon, old, USE_LOTS_OF_FORCE)) uses.letters &= ~(1u << (std::towupper(old[0]) - L'A'));
        const AsShellUser asUser(logon.token);
        return uses.letters | GetLogicalDrives();
    };
    DWORD used = clearIn(elevated);
    if (separate) used |= clearIn(desktop);
    const std::wstring letter = unc ? std::wstring{} : FreeLetter(used);
    const std::wstring path = unc ? kRemote : letter;
    auto mapOnce = [&](const Logon& logon, const std::wstring& to) {
        const AsShellUser asUser(logon.token);
        const DWORD status = Map(to, password, port, UseTransportType_Wsk);
        return status == ERROR_INVALID_PARAMETER ? Map(to, password, port, UseTransportType_None) : status;
    };
    auto mapIn = [&](const Logon& logon, unsigned limitMs) {
        // Android answers a moment before its SMB server takes connections (5 of 373 starts): the
        // connection then ends at once, and only another try brings the drive. Windows also says for
        // a while that there is no such server (error 53) after it lost one without a goodbye, or that
        // the account differs (1219) until the last mapping is gone altogether, and tells nobody when
        // that is over.
        RememberMade(logon, path);
        const ULONGLONG begun = GetTickCount64();
        for (DWORD last = NERR_Success;;) {
            DWORD status = mapOnce(logon, letter);
            const bool early = status == ERROR_BAD_NETPATH || status == ERROR_NETNAME_DELETED || status == ERROR_SESSION_CREDENTIAL_CONFLICT;
            if (early && status != last) Bt::Log("android drive: {} not yet (error {})", Ascii(path), status);
            last = status;
            if (early && GetTickCount64() - begun <= limitMs && !Ended(control, kMapPauseMs)) continue;
            // With Windows' EnableLinkedConnections the desktop's mapping is in the elevated session
            // already, and the letter, free a moment ago, is taken.
            if (status == ERROR_ALREADY_ASSIGNED && !unc && !logon.token && separate) status = NERR_Success;
            if (status != NERR_Success) ForgetMade(logon, path);
            return status;
        }
    };
    bool mappedElevated = false;  // guarded by g_letGoLock while g_letGo is set
    // Takes the mappings away without losing anything, or leaves the drive as it was.
    auto letGo = [&] {
        std::vector<const Logon*> sessions{&desktop};
        if (mappedElevated) sessions.push_back(&elevated);
        // A program that goes there by the path has a mapping without a letter, in the drive mode too.
        std::vector<const Logon*> paths;
        for (const Logon* logon : sessions) {
            const Uses uses = SessionUses(*logon);
            if (uses.unc && uses.open) return DriveRelease::Later;
            if (uses.unc) paths.push_back(logon);
        }
        if (!unc && !std::ranges::all_of(sessions, [&](const Logon* logon) { return Unmap(*logon, letter, USE_NOFORCE); })) {
            for (const Logon* logon : sessions) {
                if (std::ranges::contains(SessionUses(*logon).ours, letter)) continue;
                if (const DWORD again = mapIn(*logon, kRemapLimitMs); again != NERR_Success)
                    Bt::Log("android drive: {} did not come back (error {})", Ascii(path), again);
            }
            return DriveRelease::Busy;
        }
        for (const Logon* logon : paths) (void)Unmap(*logon, {}, USE_NOFORCE);
        return DriveRelease::Gone;
    };
    const DWORD status = path.empty() ? static_cast<DWORD>(ERROR_NO_MORE_DEVICES) : mapIn(desktop, kMapLimitMs);
    const bool mapped = status == NERR_Success;
    if (mapped) {
        const std::scoped_lock guard(g_letGoLock);
        g_letGo = letGo;
        Settings::Write(kDriveSetting, path);
        if (!unc) {
            Settings::Write(kLastDriveSetting, letter);
            static constexpr wchar_t kLabel[] = L"Android";
            RegSetKeyValueW(HKEY_CURRENT_USER, kLabelKey, L"_LabelFromReg", REG_SZ, kLabel, sizeof kLabel);
            TellExplorer(true, letter);
        }
        NotifyHostChanged();
        Bt::Log("android drive: {} connected (port {})", Ascii(path), port);
    } else {
        Bt::Log("android drive: mapping {} failed (error {})", Ascii(path), status);
    }
    if (mapped && separate) {
        const DWORD own = mapIn(elevated, kMapLimitMs);
        const std::scoped_lock guard(g_letGoLock);
        mappedElevated = own == NERR_Success;
        if (!mappedElevated) Bt::Log("android drive: {} for programs run as administrator failed (error {})", Ascii(path), own);
    }

    WaitForEnd(control);  // Android or WSA ended, or the drive was turned off (a stop)
    if (mapped) {
        {
            const std::scoped_lock guard(g_letGoLock);
            g_letGo = nullptr;
        }
        // Turned off, the mappings are gone already (ReleaseAndroidDrive). This host may also end itself
        // (an update, Exit) while a program has a file open there: Windows then gets the time to write
        // out what it holds of it, until nothing more goes to Android.
        bool gone = false;
        if (stop.stop_requested()) {
            const ULONGLONG begun = GetTickCount64();
            for (;;) {
                gone = letGo() == DriveRelease::Gone;
                const ULONGLONG spent = GetTickCount64() - begun;
                if (gone || spent >= kWriteOutMs) break;
                const auto wait = static_cast<DWORD>((std::min)(kQuietMs, kWriteOutMs - spent));
                if (WaitForSingleObject(AndroidDriveTraffic(), wait) != WAIT_OBJECT_0) break;
            }
        }
        if (!gone) {
            (void)clearIn(desktop);
            if (mappedElevated) (void)clearIn(elevated);
        }
        Settings::Write(kDriveSetting, L"");
        if (!unc) TellExplorer(false, letter);
        NotifyHostChanged();
        Bt::Log("android drive: {} removed", Ascii(path));
    }
    closed = true;
    closesocket(listener);  // ends the acceptor, which stops and joins the relays
}

}  // namespace

bool AndroidDriveSupported() {
    RTL_OSVERSIONINFOW info{sizeof info};
    using Fn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto fn = reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlGetVersion"))) fn(&info);
    return info.dwBuildNumber >= kAlternativePortBuild;
}

std::wstring AndroidDrivePath() { return Settings::Read(kDriveSetting); }

DriveRelease ReleaseAndroidDrive() {
    const std::scoped_lock guard(g_letGoLock);
    return g_letGo ? g_letGo() : DriveRelease::Gone;
}

void FinishDriveNotices() {
    std::unique_lock lock(g_changesLock);
    (void)g_changesSent.wait_for(lock, kLastNoticeLimit, [] { return !g_notifying; });
}

HANDLE AndroidDriveTraffic() {
    static const KernelHandle event(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    return event.get();
}

void RunAndroidDrive(std::stop_token stop, bool unc) {
    std::wstring password = Password();
    auto hash = password.empty() ? std::nullopt : NtHash(password);
    const auto sidKey = IdentityKey(kSidLabel);
    if (!hash || !sidKey) {
        Bt::Log("android drive: no password (DPAPI failed)");
        return;
    }
    std::array<BYTE, kSidSize> sid{};
    std::memcpy(sid.data(), sidKey->data(), sid.size());
    Settings::Write(kDriveSetting, L"");  // what a host that did not end cleanly left
    Guest::Serve(
        kSharePort, "Android drive",
        [&](std::uintptr_t socket, std::stop_token s) { Session(static_cast<SOCKET>(socket), s, *hash, sid, password, unc); }, stop);
    SecureZeroMemory(password.data(), password.size() * sizeof(wchar_t));
    SecureZeroMemory(hash->data(), hash->size());
}

}  // namespace WN::Host
