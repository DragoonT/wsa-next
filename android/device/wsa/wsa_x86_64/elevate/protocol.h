/*
 * Copyright 2026 Marek Wesołowski - wesmar
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Root for apps, confirmed on Windows with Windows Hello.
//
//   0 (in the app's process)  --unix socket /dev/socket/wsa_elevate-->  wsa-elevated (daemon)
//   wsa-elevated  --vsock "WSEV"-->  WSA-Next.exe host (Windows Hello with the app and the command)
//   granted: wsa-elevated starts wsa-elevate-exec, whose executable enters the elevated domain;
//   it takes the client's terminal or stdio from the client process itself (pidfd_getfd) and
//   runs the command. The client relays the terminal, the exit status and, without a terminal,
//   signals - no descriptor of the app ever passes through the daemon.
//
// The daemon learns who asks from the kernel (SO_PEERCRED), never from the request.
//
// What WSA-Next on Windows asks of Android itself (below: apps, the lock, memory, the room for /data,
// Google's ID) goes over vsock ports of its own to the same daemon, which starts wsa-helper for it, root in
// a narrow SELinux domain. Root for apps needs the debug mode (kDebugMagic); all of that does not.
#pragma once

#include <stdint.h>

namespace wsa::elevate {

constexpr char kSocketName[] = "wsa_elevate";  // /dev/socket/wsa_elevate, created by init
constexpr char kSocketPath[] = "/dev/socket/wsa_elevate";
constexpr char kLauncher[] = "/system_ext/bin/wsa-elevate-exec";
constexpr char kHelper[] = "/system_ext/bin/wsa-helper";

constexpr uint32_t kRequestMagic = 0x4c455357;  // 'W','S','E','L'
constexpr uint32_t kVersion = 1;
constexpr uint32_t kMaxStrings = 256 * 1024;
constexpr uint32_t kMaxCount = 4096;

// client -> daemon, followed by `length` bytes: cwd\0, argc arguments\0, envc variables\0.
struct Request {
  uint32_t magic = kRequestMagic;
  uint32_t version = kVersion;
  int32_t fds[3] = {0, 1, 2};  // the client's descriptors that become 0, 1 and 2 of the command
  int32_t terminal = 0;        // 1: fds[0] is a terminal of its own (a pty) to make controlling
  uint32_t argc = 0;           // 0: an interactive shell
  uint32_t envc = 0;
  uint32_t length = 0;
};

// daemon -> client: one byte; kExited is followed by the int32 wait status.
enum Reply : uint8_t {
  kGranted = 'G',
  kDenied = 'D',
  kUnavailable = 'U',  // root for Android apps is off in WSA-Next, or its host is not running
  kBusy = 'B',
  kNoHello = 'H',      // Windows Hello is not set up on Windows
  kInvalid = 'I',
  kFailed = 'F',
  kExited = 'X',
};

// client -> daemon after kGranted (no terminal of its own): kSignal, then the int32 signal.
constexpr uint8_t kSignal = 'S';

// The Google Services Framework ID for WSA-Next's "Register this PC with Google Play"
// notification (device/wsa/wsa_x86_64/registration). Current Play services give it only to
// Google-signed apps, so that app asks here: client -> daemon the four bytes "GFID"; daemon ->
// client kGranted, one length byte and the decimal ID, or kDenied / kFailed. No Windows Hello:
// it is the ID the user copies to Google's registration page, given to that one app only.
constexpr uint32_t kGsfIdMagic = 0x44494647;  // 'G','F','I','D'
constexpr char kRegistrationPackage[] = "org.wsanext.registration";

// The same app asks for the notice on Windows: a click on Android's own notification does not
// come back to Android there. Client -> daemon "RGWN"; the daemon reads the ID itself and hands it
// to WSA-Next on Windows over vsock port "WSRG" (daemon -> host "RGID", one length byte, the
// decimal ID; host -> daemon one byte), whose notification copies the ID and opens Google's page
// in the Windows browser. Daemon -> client: that byte - kRegistrationShown, kRegistrationDone
// (registered from Windows before), kRegistrationNotShown (no icon to show it) - or kUnavailable
// (no WSA-Next host), kDenied, kFailed (no ID yet). The daemon also offers the ID on its own each
// time the host connects, so a host started while Android runs has it too.
constexpr uint32_t kRegisterOnWindowsMagic = 0x4E574752;  // 'R','G','W','N'
constexpr uint32_t kRegistrationPort = 0x57535247;        // "WSRG"
constexpr uint8_t kRegistrationShown = 'S';
constexpr uint8_t kRegistrationDone = 'O';  // not 'D': kDenied
constexpr uint8_t kRegistrationNotShown = 'N';
constexpr char kGsfIdOption[] = "--gsf-id";  // wsa-helper --gsf-id prints it

// After an update of the image the same app asks once, when there is an Internet connection, for what
// "Refresh Google Play" on Windows does (#284): Play services notice the new build first, ask
// Google for a verdict before their check-in has told Google about it, and keep the refusal.
// Client -> daemon "RGGP"; daemon -> client kGranted once it is done, kFailed or kDenied. No
// Windows Hello: it only drops cached answers, and only for that one app.
constexpr uint32_t kRefreshAfterUpdateMagic = 0x50474752;  // 'R','G','G','P'
constexpr char kRefreshGooglePlayOption[] = "--refresh-google-play";  // of wsa-helper

// Installing Android apps from Windows (WSA-Next.exe install-apk, a double click on an .apk, .apks
// or .xapk file): WSA-Next on Windows connects to vsock port "WSAP" and sends an InstallHeader,
// the package name (for its OBB folder), then for each file an InstallFile, its name and its bytes.
// The daemon takes connections from the Windows host only (peer CID 2) and hands the connection to
// wsa-helper --install, which stores the files, installs the APKs with the package manager
// (as `adb install-multiple` does) and moves the OBB files to Android/obb/<package>. It answers
// kInstallReceived alone once every byte arrived, then the result: one status byte, a uint16
// length and the package manager's message.
// All numbers little-endian.
constexpr uint32_t kInstallPort = 0x57534150;   // "WSAP"
constexpr uint32_t kInstallMagic = 0x49415357;  // 'W','S','A','I'
constexpr uint32_t kInstallVersion = 1;
constexpr uint32_t kInstallMaxFiles = 64;
constexpr uint32_t kInstallMaxName = 255;
constexpr uint64_t kInstallMaxBytes = 16ULL << 30;  // in all
constexpr char kInstallOption[] = "--install";

struct InstallHeader {
  uint32_t magic = kInstallMagic;
  uint32_t version = kInstallVersion;
  uint32_t count = 0;          // files that follow
  uint32_t packageLength = 0;  // bytes of the package name right after this header
};

enum InstallKind : uint32_t {
  kInstallApk = 0,  // the base APK or a split
  kInstallObb = 1,  // an expansion file: Android/obb/<package>/<name>
};

struct InstallFile {
  uint32_t kind = kInstallApk;
  uint32_t nameLength = 0;  // then the name: [A-Za-z0-9._-], not starting with '.'
  uint64_t size = 0;        // then that many bytes
};

enum InstallStatus : uint8_t {
  kInstallReceived = 'R',  // every file arrived; the package manager installs them now
  kInstallDone = 'O',
  kInstallFailed = 'F',    // the package manager refused (its message follows)
  kInstallInvalid = 'I',   // the request was malformed
  kNotInstalled = 'N',     // a query: the package is not installed
  kNotReady = 'U',         // a query: Android has not finished starting
};

// Which version of an app is installed, asked before the dialog on Windows shows: the same
// connection with a QueryHeader (an InstallHeader with this magic and no files) and the package
// name. The answer: kInstallDone with "<versionCode>\n<versionName>", or kNotInstalled, or
// kNotReady - a query never waits for the end of the boot.
constexpr uint32_t kQueryMagic = 0x51415357;  // 'W','S','A','Q'

// The user's apps, managed from Windows (WSA-Next.exe apps, uninstall-apk, clear-data): the same
// header with these magics; the package name is empty for the list. They wait for the end of the
// boot as an installation does. Answers: kInstallDone with the list ("<package> <versionCode>
// <label>" lines; the label, last as it may have spaces, is left out when the list would not fit
// in one answer) or the package manager's message, kInstallFailed with its message.
constexpr uint32_t kListMagic = 0x4C415357;       // 'W','S','A','L'
constexpr uint32_t kUninstallMagic = 0x55415357;  // 'W','S','A','U'
constexpr uint32_t kClearMagic = 0x43415357;      // 'W','S','A','C'
// All installed packages for user 0, including system apps. The answer keeps pm's package: lines.
constexpr uint32_t kInstalledPackagesMagic = 0x50415357;  // 'W','S','A','P'
// The apps Android can open (a launcher activity), its own included, whether or not WsaClient has a
// Start menu shortcut for them (#312): "<package> <name>" lines. kNotReady until the user is
// unlocked: before that Android names only the few apps that run while it is locked.
constexpr uint32_t kLaunchableMagic = 0x4E415357;  // 'W','S','A','N'
// Refreshes the compliance verdict caches for Google Play on the primary user after registration
// and has Play services check in with Google at once (the answer waits for the check-in).
// The header has no package name or files. The guest chooses both packages and both cache paths.
// kInstallDone carries Google's answer at that check-in, one "name=value\n" line each:
// android_id, uncertified_status ("1" while Google lets the ID in) and
// uncertified_status_expiration_time_ms (until when); a value is empty when Play services keep
// none. An empty text: the answer could not be read, or an image from before it.
constexpr uint32_t kRefreshGooglePlayMagic = 0x47415357;  // 'W','S','A','G'

// WSA's developer mode switched from WSA-Next while Android runs (no restart): the same header
// with this magic, `count` 1 (on) or 0 (off) and no package name. Android gets what WSA's own
// switch gives it (Microsoft's SettingsRedirectionHandler.setDeveloperMode): Developer options
// and adb on or off, adb over Wi-Fi off; adbd listens on vsock 5555 (WSA's vendor init), which
// WSA-Next's host relays to 127.0.0.1:58526. Answers: kInstallDone, kNotReady (Android is still
// starting: WSA applies its setting itself when it has), kInstallFailed with the message.
constexpr uint32_t kDeveloperMagic = 0x44415357;  // 'W','S','A','D'

// Text or a link handed to an app as Android's Share does it (WSA-Next.exe share --text): the same
// header with this magic, `count` the text's size in bytes (UTF-8, without NUL), the package name,
// then the text. It waits for the end of the boot as an installation does. The app gets
// ACTION_SEND with EXTRA_TEXT; a web link that no activity of it takes that way is opened in it
// (ACTION_VIEW). Answers: kInstallDone, kInstallFailed with kShareNoActivity when the app does
// neither, or with the activity manager's message.
constexpr uint32_t kShareTextMagic = 0x54415357;  // 'W','S','A','T'
constexpr uint32_t kShareMaxText = 64 * 1024;
constexpr char kShareNoActivity[] = "no-activity";

// Android's start with a screen lock (#172). Until the user's PIN, password or pattern is entered
// after a start, Android keeps the user locked and starts no app that is not direct-boot aware -
// Microsoft's SystemApp among them, without which WSA shows no Android window at all. So the
// credential is asked for on Windows: WSA-Next's host connects to vsock port "WSLK" at every start
// of WSA (the daemon takes the Windows host only, peer CID 2, and hands the connection to
// wsa-helper --lock as its descriptors 0 and 1). At the end of the boot the exec tells
// kLockBootComplete and, once SystemApp is initialized, kLockUnlocked, or kLockLocked and the kind
// of credential (one more byte). While locked, the host
// sends kLockVerify, a uint16 length and the credential as typed (UTF-8; a pattern as the numbers
// of its dots, 1 to 9 row by row); the exec checks it with LockSettingsService, as Android's own
// lock screen does (cmd lock_settings verify), and answers kLockVerified, kLockWrong,
// kLockThrottled (too many wrong ones: Android makes the user wait) or kLockError. Once the user
// is unlocked, however that happened, it sends kLockUnlocked, and after a locked start
// kLockBooted once SystemApp is initialized. From the VM's start until then the host keeps WsaClient
// from ending the session for SystemApp's missing heartbeat: it allows two minutes, which a slow PC
// needs for the boot alone (#225). The connection stays open until the host or WSA ends
// it: a closed one would be connected again at once.
constexpr uint32_t kLockPort = 0x57534C4B;  // "WSLK"
constexpr char kLockOption[] = "--lock";
constexpr uint8_t kLockUnlocked = 'U';
constexpr uint8_t kLockLocked = 'L';
constexpr uint8_t kLockPin = 'P';
constexpr uint8_t kLockPassword = 'W';
constexpr uint8_t kLockPattern = 'T';
constexpr uint8_t kLockVerify = 'V';
constexpr uint8_t kLockVerified = 'O';
constexpr uint8_t kLockWrong = 'X';
constexpr uint8_t kLockThrottled = 'R';
constexpr uint8_t kLockBooted = 'B';
constexpr uint8_t kLockBootComplete = 'C';
constexpr uint8_t kLockError = 'F';
constexpr uint32_t kLockMaxCredential = 256;

// The device's serial number (ro.serialno), its own for every installation: WSA-Next on Windows
// keeps a random seed for the Windows user under DPAPI and derives the number from it
// (src/host/Identity.h). At every start of WSA it connects to vsock port "WSID" and sends
// kIdentityMagic, one length byte and the number: 6 to 20 of 0-9 and A-Z. The daemon takes it from
// the Windows host only (peer CID 2), keeps it in persist.wsa.serialno, from which init sets
// ro.serialno (init.wsa-next.rc), and answers kIdentityStored or kIdentityRefused. The host then
// keeps the connection open until it or WSA ends: a closed one would be connected again.
constexpr uint32_t kIdentityPort = 0x57534944;   // "WSID"
constexpr uint32_t kIdentityMagic = 0x4F4E5253;  // 'S','R','N','O'
constexpr uint8_t kIdentityStored = 'K';
constexpr uint8_t kIdentityRefused = 'E';

// Room for Android's data on Windows (D#309, src/host/DataSpace.h). The disk behind /data is a sparse
// file on a Windows drive: it takes space there as Android writes, and once that drive is full Windows
// loses the writes and /data is damaged. So on the identity connection, after the answer, the host
// sends kRoomMagic and a uint64, the bytes Android may still store, at once and again when other
// Windows programs changed the free space of the drive. wsa-helper --data-room=<bytes> makes
// ext4 keep the rest of the disk back (/sys/fs/ext4/<disk>/reserved_clusters, which statfs leaves out
// of the free space): Android and its apps see the real free space, and a write past it fails with
// ENOSPC before any of it is lost. Android's own writes take as much from the free space here as on
// Windows, so the reserve stays right between two messages. A new mount starts with ext4's own
// reserve again. Nothing is answered; daemons before this ignore what comes after the answer.
constexpr uint32_t kRoomMagic = 0x4D4F4F52;  // 'R','O','O','M'
constexpr char kRoomOption[] = "--data-room=";

// The debug mode. The images are a user build, as Microsoft's were: ro.debuggable=0, no "adb root", and
// SELinux has no domain for root. "0", Magisk mode and KernelSU-Next mode need one, and so does work on
// Android itself; AOSP has it in debuggable builds. So the image carries the SELinux policy of both, and
// init takes the debuggable one and sets ro.debuggable=1 when /metadata/wsa/debug is there at Android's
// start (android/patches/system/core/0006). The host sends, on the identity connection after the
// answer, kDebugMagic and one byte, 1 while root for apps or the debug mode itself is on in WSA-Next and
// 0 otherwise, at once and at every change. The daemon stores or removes the file and answers with one
// byte: kDebugState, kDebugNow when this start of Android has the debug mode and kDebugNext when the
// next will. It takes effect at the next start only; when the two differ, WSA-Next restarts Android or
// says so. Images from before this are all debuggable and answer nothing. A host from before this has
// root for apps on while its bridge ("WSEV") is connected, which stores the file too.
constexpr uint32_t kDebugMagic = 0x47554244;  // 'D','B','U','G'
constexpr uint8_t kDebugState = 0x40;
constexpr uint8_t kDebugNow = 0x01;
constexpr uint8_t kDebugNext = 0x02;
constexpr uint8_t kDebugThenArm32 = 0x10;  // this Android takes kArm32Magic, too

// 32-bit ARM apps, on Windows on ARM. The ARM64 images carry Android's 32-bit part, but only some
// processors run it (a Snapdragon 8cx does, a Snapdragon X does not), so Android starts 64-bit only
// unless the user turned this on in WSA-Next and the kernel says that every core runs 32-bit programs
// (android/patches/system/core/0008). On the identity connection the host sends kArm32Magic and one
// byte, 1 or 0, at once and at every change, but only after an answer with kDebugThenArm32: a daemon
// from before this stops listening at a magic it does not know. The daemon stores or removes
// /metadata/wsa/arm32, which it never makes on a processor without 32-bit programs, and answers with
// one byte: kArm32State, kArm32Now when this start of Android runs 32-bit apps, kArm32Next when the next
// one will, kArm32Unsupported when the processor cannot, kArm32Failed when two starts in a row did not
// get to the end of the boot and init went back to 64-bit only. Off and on again gives it two more.
constexpr uint32_t kArm32Magic = 0x32334D52;  // 'R','M','3','2'
constexpr uint8_t kArm32State = 0x80;
constexpr uint8_t kArm32Now = 0x01;
constexpr uint8_t kArm32Next = 0x02;
constexpr uint8_t kArm32Unsupported = 0x04;
constexpr uint8_t kArm32Failed = 0x08;

// Memory back to Windows. WSA's VM hands Windows the memory Android leaves free (WSA turns on
// Hyper-V's cold discard hint; the kernel's balloon driver reports free pages), but only free
// blocks of page_reporting_order pages and more, and Android keeps what it read in its file cache:
// soon after a start almost nothing is free, and what the cache gives back on its own is scattered
// in single pages. WSA-Next's host keeps one connection to vsock port "WSMR" per start of WSA (the
// daemon takes the Windows host only, peer CID 2, and hands the connection to wsa-helper
// --memory as its descriptors 0 and 1). For each kMemoryReturn the host sends (when no Android
// window is left on the screen) the exec drops the clean file cache that no process maps (the code
// of running apps stays) and compacts memory, then answers as Answer does: kMemoryReturned, a
// uint16 length and "free_kb_before=<n>\nfree_kb_after=<n>\n", or kInstallFailed and a message.
// Requests that queued up meanwhile get one answer; requests before sys.boot_completed none (the
// boot reads the cache straight back). The connection stays open until the host or WSA ends it; a
// new one waits until the old one ended.
constexpr uint32_t kMemoryPort = 0x57534D52;  // "WSMR"
constexpr char kMemoryOption[] = "--memory";
constexpr uint8_t kMemoryReturn = 'R';
constexpr uint8_t kMemoryReturned = 'O';

}  // namespace wsa::elevate
