// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "app/SetupActions.h"
#include "install/Thumbnails.h"
#include "support/Common.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include <Windows.h>
#include <ShlObj.h>
#include <TlHelp32.h>
#include <WtsApi32.h>
#include <sddl.h>
#include <UserEnv.h>
#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "userenv.lib")
#pragma comment(lib, "advapi32.lib")

namespace WN::SetupActions {
namespace {

constexpr int kOk = 0, kFailed = 1, kUsage = 2, kUnavailable = 3;  // as the command line's

// The sessions Windows has now (WTSEnumerateSessions), as ids.
std::vector<DWORD> Sessions() {
    std::vector<DWORD> ids;
    PWTS_SESSION_INFOW list = nullptr;
    DWORD count = 0;
    if (!WTSEnumerateSessionsW(WTS_CURRENT_SERVER_HANDLE, 0, 1, &list, &count)) return ids;
    for (DWORD i = 0; i < count; ++i) ids.push_back(list[i].SessionId);
    WTSFreeMemory(list);
    return ids;
}

// After Setup changed the file types (the thumbnail handler): Explorer reads them again. Runs as
// the user, in the user's session - Explorer's change notifications are per session.
int AssociationsChanged() {
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return kOk;
}

// The other processes that run this WSA-Next.exe - the installed one, which Setup replaces or removes
// next: background hosts, a window, a command still running. Copies elsewhere (a zip's) do not hold
// the file and are left alone, also one that waits for this Setup (`uninstall` from such a copy).
struct Copy {
    DWORD id = 0;
    DWORD session = 0;
    KernelHandle process;  // to wait for it and, when it comes to that, to end it
};

std::vector<Copy> RunningCopies() {
    std::vector<Copy> copies;
    const std::wstring self = ModulePath();
    const FileHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));  // INVALID_HANDLE_VALUE on failure
    if (!snapshot) return copies;
    PROCESSENTRY32W entry{sizeof entry};
    for (BOOL more = Process32FirstW(snapshot.get(), &entry); more; more = Process32NextW(snapshot.get(), &entry)) {
        if (entry.th32ProcessID == GetCurrentProcessId() || _wcsicmp(entry.szExeFile, Config::kExeName) != 0) continue;
        Copy copy{entry.th32ProcessID};
        copy.process.reset(OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, copy.id));
        wchar_t image[1024];
        DWORD length = static_cast<DWORD>(std::size(image));
        if (!copy.process || !QueryFullProcessImageNameW(copy.process.get(), 0, image, &length) || _wcsicmp(image, self.c_str()) != 0 ||
            !ProcessIdToSessionId(copy.id, &copy.session))
            continue;
        copies.push_back(std::move(copy));
    }
    return copies;
}

// Nothing may run WSA-Next.exe when Windows Installer replaces or removes it: it would rename the
// file in use and ask for a restart. Each copy that listens for Setup (the host, the window: their
// close event, support/HostEvents.h - "Global\Session\<id>\..." from session 0, where Setup runs) is
// asked to end and waited for, 10 s at most; one that does not listen is ended at once, one that is
// still running after the 10 s too.
int StopHosts() {
    std::vector<Copy> copies = RunningCopies();
    std::vector<HANDLE> asked;
    int result = kOk;
    const auto end = [&result](const Copy& copy) {
        if (!TerminateProcess(copy.process.get(), ERROR_PROCESS_ABORTED) || WaitForSingleObject(copy.process.get(), 5000) != WAIT_OBJECT_0)
            result = kFailed;  // Windows Installer replaces the file at the next restart
    };
    for (const Copy& copy : copies) {
        const std::wstring name = copy.session == 0 ? L"Global\\" + CloseEventName(copy.id)
                                                    : std::format(L"Global\\Session\\{}\\{}", copy.session, CloseEventName(copy.id));
        const KernelHandle close(OpenEventW(EVENT_MODIFY_STATE, FALSE, name.c_str()));
        if (close && SetEvent(close.get())) asked.push_back(copy.process.get());
        else end(copy);
    }
    const ULONGLONG deadline = GetTickCount64() + 10000;
    for (const Copy& copy : copies) {
        if (std::ranges::find(asked, copy.process.get()) == asked.end()) continue;
        const ULONGLONG now = GetTickCount64();
        if (WaitForSingleObject(copy.process.get(), now < deadline ? static_cast<DWORD>(deadline - now) : 0) != WAIT_OBJECT_0) end(copy);
    }
    // Explorer's surrogates keep the thumbnail handler loaded for minutes: they end, so Windows
    // Installer replaces or removes the DLL without asking for a restart.
    Install::ReleaseThumbnailHandler(std::filesystem::path(ModulePath()).parent_path() / Install::kThumbnailDll);
    return result;
}

bool EnablePrivilege(const wchar_t* name) {
    KernelHandle token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, token.put())) return false;
    TOKEN_PRIVILEGES privileges{1, {{{}, SE_PRIVILEGE_ENABLED}}};
    if (!LookupPrivilegeValueW(nullptr, name, &privileges.Privileges[0].Luid)) return false;
    return AdjustTokenPrivileges(token.get(), FALSE, &privileges, 0, nullptr, nullptr) && GetLastError() == ERROR_SUCCESS;
}

bool TokenIsUser(HANDLE token, PSID user) {
    alignas(TOKEN_USER) unsigned char buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    return GetTokenInformation(token, TokenUser, buffer, sizeof buffer, &size) &&
           EqualSid(reinterpret_cast<TOKEN_USER*>(buffer)->User.Sid, user);
}

// The token of the user with `sid` in one of the user's sessions (an active one first), the full
// one when UAC filtered it: the removal changes %ProgramFiles%, HKLM and Windows features.
KernelHandle UserToken(PSID sid, DWORD& session) {
    KernelHandle found;
    for (const bool activeOnly : {true, false}) {
        for (const DWORD id : Sessions()) {
            if (activeOnly) {
                WTS_CONNECTSTATE_CLASS* state = nullptr;
                DWORD bytes = 0;
                if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, id, WTSConnectState, reinterpret_cast<LPWSTR*>(&state), &bytes))
                    continue;
                const bool active = *state == WTSActive;
                WTSFreeMemory(state);
                if (!active) continue;
            }
            KernelHandle token;
            if (!WTSQueryUserToken(id, token.put()) || !TokenIsUser(token.get(), sid)) continue;
            session = id;
            found = std::move(token);
            break;
        }
        if (found) break;
    }
    if (!found) return found;
    TOKEN_ELEVATION_TYPE type{};
    DWORD size = 0;
    if (GetTokenInformation(found.get(), TokenElevationType, &type, sizeof type, &size) && type == TokenElevationTypeLimited) {
        TOKEN_LINKED_TOKEN linked{};
        if (GetTokenInformation(found.get(), TokenLinkedToken, &linked, sizeof linked, &size)) return KernelHandle(linked.LinkedToken);
    }
    return found;
}

int UninstallAsUser(const wchar_t* sidText, bool everything) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText, &sid)) return kUsage;
    EnablePrivilege(SE_TCB_NAME);  // WTSQueryUserToken
    EnablePrivilege(SE_ASSIGNPRIMARYTOKEN_NAME);
    EnablePrivilege(SE_INCREASE_QUOTA_NAME);
    // Failures here exit with a Win32 error code, so that Setup's log tells them from the exit codes
    // (0-5) of the removal itself.
    DWORD session = 0;
    const KernelHandle token = UserToken(sid, session);
    LocalFree(sid);
    if (!token) return ERROR_NO_TOKEN;  // not signed in (or not running as LocalSystem)

    void* environment = nullptr;
    if (!CreateEnvironmentBlock(&environment, token.get(), FALSE)) environment = nullptr;
    // Output nowhere: no console window appears in the user's session.
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    const KernelHandle nul(CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, 0, nullptr));
    STARTUPINFOW si{sizeof si};
    si.lpDesktop = const_cast<wchar_t*>(L"winsta0\\default");
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = si.hStdOutput = si.hStdError = nul.get();
    const std::wstring exe = ModulePath();
    std::wstring command = std::format(L"\"{}\" uninstall --yes --from-setup{}", exe, everything ? L" --all" : L"");
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessAsUserW(token.get(), exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                                              CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, environment, system, &si, &pi);
    const DWORD error = GetLastError();
    if (environment) DestroyEnvironmentBlock(environment);
    if (!started) return static_cast<int>(error);
    CloseHandle(pi.hThread);
    const KernelHandle process(pi.hProcess);
    WaitForSingleObject(process.get(), INFINITE);
    DWORD code = kFailed;
    GetExitCodeProcess(process.get(), &code);
    return static_cast<int>(code);
}

}  // namespace

int Run(int argc, wchar_t** argv) {
    if (argc == 3 && _wcsicmp(argv[2], L"associations-changed") == 0) return AssociationsChanged();
    if (!IsElevated()) return kUnavailable;
    if (argc == 3 && _wcsicmp(argv[2], L"stop-hosts") == 0) return StopHosts();
    if (argc >= 4 && argc <= 5 && _wcsicmp(argv[2], L"uninstall") == 0) {
        const bool everything = argc == 5 && _wcsicmp(argv[4], L"--all") == 0;
        if (argc == 5 && !everything) return kUsage;
        return UninstallAsUser(argv[3], everything);
    }
    return kUsage;
}

}  // namespace WN::SetupActions
