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

// wsa-helper: what WSA-Next on Windows asks Android for, each job in a process of its own, started by
// wsa-elevated with descriptor 0 (and 1) as the connection of the Windows host or 1 as a pipe to the
// daemon. Root, in an enforced SELinux domain of its own (sepolicy wsa_helper.te) that has what these
// jobs need and nothing else: none of it is root for apps. That is wsa-elevate-exec, in the debug mode
// only.
//
//   wsa-helper --gsf-id
//
// prints the Google Services Framework ID from Play services' Checkin.xml and nothing else
// (for WSA-Next's registration app, protocol.h); exits 1 while there is none.
//
//   wsa-helper --refresh-google-play
//
// what "Refresh Google Play" on Windows does, once after an update of the image (protocol.h).
//
//   wsa-helper --install
//
// installs the apps WSA-Next on Windows sends on descriptor 0, a vsock connection of port "WSAP"
// (protocol.h), and answers on it.
//
//   wsa-helper --lock
//
// tells WSA-Next on Windows, on descriptor 0 (vsock port "WSLK"), whether Android started locked,
// and checks the PIN, password or pattern the user types there (protocol.h, kLockPort).
//
//   wsa-helper --memory
//
// hands free memory back to Windows when the host asks, on descriptor 0 (protocol.h, kMemoryPort).
//
//   wsa-helper --data-room=<bytes>
//
// lets /data take that many bytes more on Windows and no more (protocol.h, kRoomMagic).

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <private/android_filesystem_config.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/fsuid.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <android-base/file.h>
#include <android-base/properties.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <sqlite3.h>
#include <utils/String16.h>

#include "protocol.h"

namespace {

// Files as another user while this lives. The domain has no capability to go past file permissions
// (dac_override), so what belongs to an app or to the system is opened as its owner. Only the ID the
// kernel checks files with changes: the programs this starts are root as before.
class FilesAs {
 public:
  explicit FilesAs(uid_t uid) {
    setfsuid(uid);
    mOk = static_cast<uid_t>(setfsuid(uid)) == uid;  // it returns the ID before the call, and no error
  }
  ~FilesAs() { setfsuid(0); }
  FilesAs(const FilesAs&) = delete;
  FilesAs& operator=(const FilesAs&) = delete;
  explicit operator bool() const { return mOk; }

 private:
  bool mOk = false;
};

// The owner of a folder; root, who may do nothing there, when there is no such folder.
uid_t OwnerOf(const std::string& path) {
  struct stat folder {};
  return stat(path.c_str(), &folder) == 0 ? folder.st_uid : 0;
}

constexpr char kDataRoot[] = "/data/data";
constexpr char kGms[] = "/data/data/com.google.android.gms";
constexpr char kGmsPrefs[] = "/data/data/com.google.android.gms/shared_prefs";
constexpr char kCheckin[] = "/data/data/com.google.android.gms/shared_prefs/Checkin.xml";
constexpr char kGservices[] = "/data/data/com.google.android.gms/databases/gservices.db";
constexpr std::string_view kSucceeded = "CheckinService_lastCheckinSuccessTime";  // milliseconds since 1970

// The digits of one entry in Play services' check-in preferences, either form:
// <string name="android_id">1234567890123456789</string> or <long name="..." value="123" />.
// Empty without the file or the entry.
std::string ReadCheckinNumber(std::string_view name) {
  const FilesAs gms(OwnerOf(kGms));
  const int fd = open(kCheckin, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return {};
  std::string text;
  char buffer[4096];
  ssize_t n = 0;
  while (text.size() < 256 * 1024 && (n = TEMP_FAILURE_RETRY(read(fd, buffer, sizeof buffer))) > 0) text.append(buffer, static_cast<size_t>(n));
  close(fd);
  const std::string key = "name=\"" + std::string(name) + "\"";
  size_t p = text.find(key);
  if (p == std::string::npos) return {};
  p = text.find_first_of("0123456789<", p + key.size());  // past '>' or value="
  if (p == std::string::npos || text[p] == '<') return {};
  const size_t end = text.find_first_not_of("0123456789", p);
  return text.substr(p, end == std::string::npos ? std::string::npos : end - p);
}

// The Google Services Framework ID; empty while Play services have not checked in (0 included).
std::string ReadGsfId() {
  std::string id = ReadCheckinNumber("android_id");
  if (id.empty() || id.size() > 20 || id == "0") return {};
  return id;
}

// Watches Play services' preferences for changes; whether it could (errno).
bool WatchPrefs(int watch) {
  const FilesAs gms(OwnerOf(kGms));
  return watch >= 0 && inotify_add_watch(watch, kGmsPrefs, IN_CLOSE_WRITE | IN_MOVED_TO) >= 0;
}

// Play services announce CHECKIN_COMPLETE before their preferences reach the disk
// (SharedPreferences.apply), so the registration app may ask first: then this waits for
// Checkin.xml to be written (inotify), at most kWaitMs - the time a broadcast receiver has.
int PrintGsfId() {
  constexpr int kWaitMs = 20000;
  const int watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
  (void)WatchPrefs(watch);  // before the first read
  timespec start{};
  clock_gettime(CLOCK_MONOTONIC, &start);
  for (;;) {
    const std::string id = ReadGsfId();
    if (!id.empty()) {
      if (watch >= 0) close(watch);
      return fwrite(id.data(), 1, id.size(), stdout) == id.size() && fflush(stdout) == 0 ? 0 : 1;
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long elapsed = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
    pollfd changed{watch, POLLIN, 0};
    if (watch < 0 || elapsed >= kWaitMs || TEMP_FAILURE_RETRY(poll(&changed, 1, static_cast<int>(kWaitMs - elapsed))) <= 0) {
      if (watch >= 0) close(watch);
      return 1;
    }
    char events[4096];
    while (read(watch, events, sizeof events) > 0) {
    }  // any change in the folder: read the file again
  }
}

// --- --install --------------------------------------------------------------------------------

using namespace wsa::elevate;

constexpr char kStagingRoot[] = "/data/misc/wsa-next";  // wsa-elevated.rc
constexpr char kObbRoot[] = "/data/media/0/Android/obb";
constexpr gid_t kExtObbGroup = AID_EXT_OBB_RW;  // the group of Android/obb/<package>

bool ReadAll(int fd, void* data, size_t size) {
  auto* p = static_cast<uint8_t*>(data);
  while (size) {
    const ssize_t n = TEMP_FAILURE_RETRY(read(fd, p, size));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

bool WriteAll(int fd, const void* data, size_t size) {
  const auto* p = static_cast<const uint8_t*>(data);
  while (size) {
    const ssize_t n = TEMP_FAILURE_RETRY(write(fd, p, size));
    if (n <= 0) return false;
    p += n;
    size -= static_cast<size_t>(n);
  }
  return true;
}

void Answer(uint8_t status, std::string message) {
  if (message.size() > 0xFFFF) message.resize(0xFFFF);  // the length is a uint16
  std::string out(1, static_cast<char>(status));
  out += static_cast<char>(message.size() & 0xFF);
  out += static_cast<char>(message.size() >> 8);
  out += message;
  (void)WriteAll(1, out.data(), out.size());
}

bool ValidName(const std::string& name) {
  if (name.empty() || name.size() > kInstallMaxName || name[0] == '.') return false;
  for (const char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-')) return false;
  return true;
}

bool ValidPackage(const std::string& name) {
  if (name.empty() || name.size() > kInstallMaxName || name.find('.') == std::string::npos) return false;
  for (const char c : name)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_')) return false;
  return true;
}

void RemoveTree(const std::string& dir) {
  if (DIR* d = opendir(dir.c_str())) {
    while (const dirent* e = readdir(d)) {
      const std::string name = e->d_name;
      if (name != "." && name != "..") unlink((dir + "/" + name).c_str());
    }
    closedir(d);
  }
  rmdir(dir.c_str());
}

// What installations that were cut off (Android stopped, the host gone) have left: only one runs at a time.
void ClearStaging() {
  std::vector<std::string> left;
  if (DIR* d = opendir(kStagingRoot)) {
    while (const dirent* e = readdir(d))
      if (e->d_name[0] != '.') left.push_back(std::string(kStagingRoot) + "/" + e->d_name);
    closedir(d);
  }
  for (const std::string& dir : left) RemoveTree(dir);
}

// Runs a program, its output (stdout and stderr) collected up to `limit` bytes (the rest is read
// and dropped); the exit status, -1 when it did not run.
int Run(const std::vector<std::string>& args, std::string& output, size_t limit = 64 * 1024) {
  int out[2];
  if (pipe2(out, O_CLOEXEC) != 0) return -1;
  const pid_t child = fork();
  if (child == 0) {
    const int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
    if (null < 0 || dup2(null, 0) < 0 || dup2(out[1], 1) < 0 || dup2(out[1], 2) < 0) _exit(126);
    std::vector<char*> argv;
    for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    char path[] = "PATH=/system/bin:/system/xbin";
    char* envp[] = {path, nullptr};
    execve(argv[0], argv.data(), envp);
    _exit(127);
  }
  close(out[1]);
  if (child < 0) {
    close(out[0]);
    return -1;
  }
  char buffer[1024];
  ssize_t n = 0;
  while ((n = TEMP_FAILURE_RETRY(read(out[0], buffer, sizeof buffer))) > 0)
    if (output.size() < limit) output.append(buffer, static_cast<size_t>(n));
  close(out[0]);
  int status = 0;
  if (TEMP_FAILURE_RETRY(waitpid(child, &status, 0)) != child) return -1;
  return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

std::string Trimmed(std::string text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
  return text;
}

// A copy of `from` at `to`, on the disk before it returns (errno set when it fails).
bool CopyFile(const std::string& from, const std::string& to) {
  const int in = open(from.c_str(), O_RDONLY | O_CLOEXEC);
  if (in < 0) return false;
  const int out = open(to.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (out < 0) {
    const int saved = errno;
    close(in);
    errno = saved;
    return false;
  }
  std::vector<uint8_t> buffer(1 << 20);
  ssize_t n = 0;
  bool ok = true;
  while (ok && (n = TEMP_FAILURE_RETRY(read(in, buffer.data(), buffer.size()))) > 0) ok = WriteAll(out, buffer.data(), static_cast<size_t>(n));
  ok = ok && n == 0 && fsync(out) == 0;
  const int saved = errno;
  close(in);
  if (close(out) != 0) ok = false;
  errno = ok ? 0 : saved;
  return ok;
}

// An expansion file goes where the app looks for it: Android/obb/<package>, owned by the app and
// the ext_obb group as Android's own storage gives it to an app. A copy, not the file moved: it gets
// the shared storage's label from its folder, and WSA mounts that storage on its own (EXDEV) anyway.
bool PlaceObb(const std::string& package, const std::string& from, const std::string& name, std::string& error) {
  struct stat app {};
  if (stat(("/data/data/" + package).c_str(), &app) != 0) {
    error = "The app's data folder is missing after its installation";
    return false;
  }
  const std::string dir = std::string(kObbRoot) + "/" + package;
  if ((mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) || chmod(dir.c_str(), 02770) != 0) {
    error = std::string("Cannot create ") + dir + ": " + strerror(errno);
    return false;
  }
  const std::string to = dir + "/" + name;
  if (!CopyFile(from, to)) {
    error = std::string("Cannot place the expansion file ") + name + ": " + strerror(errno);
    unlink(to.c_str());
    return false;
  }
  unlink(from.c_str());
  if (chown(dir.c_str(), app.st_uid, kExtObbGroup) != 0 || chown(to.c_str(), app.st_uid, kExtObbGroup) != 0 || chmod(to.c_str(), 0660) != 0) {
    error = std::string("Cannot give the expansion file to the app: ") + strerror(errno);
    return false;
  }
  return true;
}

// The installed version of `package` from the package manager's dump: in the block
// "Package [<package>]", "versionCode=<n> minSdk=..." and "versionName=<text>".
int AnswerQuery(const std::string& package) {
  if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::seconds(2))) {
    Answer(kNotReady, "");
    return 0;
  }
  std::string output;
  const int code = Run({"/system/bin/dumpsys", "package", package}, output, 8 << 20);
  const size_t block = output.find("Package [" + package + "]");
  if (code != 0 || block == std::string::npos) {
    Answer(kNotInstalled, "");
    return 0;
  }
  auto field = [&](const std::string& key) -> std::string {
    size_t at = output.find(key, block);
    if (at == std::string::npos) return {};
    at += key.size();
    return output.substr(at, output.find_first_of(" \r\n", at) - at);
  };
  const std::string versionCode = field("versionCode="), versionName = field("versionName=");
  if (versionCode.empty() || versionCode.find_first_not_of("0123456789") != std::string::npos) {
    Answer(kNotInstalled, "");
    return 0;
  }
  Answer(kInstallDone, versionCode + "\n" + versionName);
  return 0;
}

// The user's apps (installed by them, not with the image) with their version codes and names.
int AnswerList() {
  std::string output;
  const int code = Run({"/system/bin/cmd", "package", "list", "packages", "-3", "--show-versioncode", "--show-label"},
                       output, 1 << 20);
  if (code != 0) {
    Answer(kInstallFailed, Trimmed(output));
    return 1;
  }
  // "package:<name> versionCode:<n> label:<label>" lines (--show-label: patch frameworks/base
  // 0009) -> "<name> <n> <label>". Without the names when they would not fit in one answer.
  std::string list, bare;
  size_t at = 0;
  while (at < output.size()) {
    const size_t end = output.find('\n', at);
    std::string line = output.substr(at, end == std::string::npos ? std::string::npos : end - at);
    at = end == std::string::npos ? output.size() : end + 1;
    if (line.rfind("package:", 0) != 0) continue;
    std::string label;
    if (const size_t named = line.find(" label:"); named != std::string::npos) {
      label = Trimmed(line.substr(named + 7));
      line.erase(named);
    }
    line.erase(0, 8);
    const size_t version = line.find(" versionCode:");
    if (version != std::string::npos) line.replace(version, 13, " ");
    line = Trimmed(line);
    bare += line + "\n";
    list += label.empty() ? line + "\n" : line + " " + label + "\n";
  }
  Answer(kInstallDone, list.size() <= 0xFFFF ? list : bare);
  return 0;
}

// The text lines of `output`, without their line ends.
template <typename Function>
void ForEachLine(const std::string& output, Function&& function) {
  for (size_t at = 0; at < output.size();) {
    const size_t end = std::min(output.find('\n', at), output.size());
    function(output.substr(at, end - at));
    at = end + 1;
  }
}

// The apps with a launcher activity and their names.
int AnswerLaunchable() {
  std::string activities, names;
  const int code = Run({"/system/bin/cmd", "package", "query-activities", "--brief", "--components", "--user", "0", "-a",
                        "android.intent.action.MAIN", "-c", "android.intent.category.LAUNCHER"},
                       activities, 1 << 20);
  std::set<std::string> open;
  ForEachLine(activities, [&](const std::string& line) {  // "<package>/<activity>"
    const std::string package = Trimmed(line.substr(0, line.find('/')));
    if (line.find('/') != std::string::npos && ValidPackage(package)) open.insert(package);
  });
  // Android's Settings can always be opened: without it the answer is not the whole one.
  if (code != 0 || open.count("com.android.settings") == 0) {
    Answer(kInstallFailed, "Could not read which Android apps can be opened");
    return 1;
  }
  std::string list, bare;
  for (const std::string& package : open) bare += package + "\n";
  // "package:<name> label:<label>" (--show-label: patch frameworks/base 0009).
  (void)Run({"/system/bin/cmd", "package", "list", "packages", "--show-label", "--user", "0"}, names, 1 << 20);
  ForEachLine(names, [&](const std::string& line) {
    const size_t named = line.find(" label:");
    if (line.rfind("package:", 0) != 0 || named == std::string::npos) return;
    const std::string package = line.substr(8, named - 8);
    if (open.erase(package)) list += package + " " + Trimmed(line.substr(named + 7)) + "\n";
  });
  for (const std::string& package : open) list += package + "\n";  // no name for it
  Answer(kInstallDone, list.size() <= 0xFFFF ? list : bare);
  return 0;
}

// An app removed, or its data cleared, by the package manager.
int AnswerManage(const char* what, const std::string& package) {
  std::string output;
  const int code = Run({"/system/bin/cmd", "package", what, package}, output);
  output = Trimmed(output);
  const bool ok = code == 0 && output.find("Success") != std::string::npos;
  Answer(ok ? kInstallDone : kInstallFailed, output.empty() ? "The package manager did not run" : output);
  return ok ? 0 : 1;
}

// Walk only fixed directories, as the app they belong to. A link in app-owned storage must not redirect
// the unlink.
int RemoveVerdictCache(const std::string& app, std::initializer_list<const char*> directories, const char* filename) {
  constexpr int flags = O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
  const FilesAs owner(OwnerOf(app));
  int directory = open(app.c_str(), O_PATH | flags);
  if (directory < 0) return errno == ENOENT ? 0 : errno;
  for (const char* name : directories) {
    const int next = openat(directory, name, O_PATH | flags);
    const int error = errno;
    close(directory);
    if (next < 0) return error == ENOENT ? 0 : error;
    directory = next;
  }
  const int error = unlinkat(directory, filename, 0) == 0 ? 0 : errno;
  close(directory);
  return error == ENOENT ? 0 : error;
}

// Play services learn whether Google accepts this device's ID only when they check in, on their
// own every 6.5 days (gservices "checkin_interval"), and keep the answer until the next one
// (gservices "uncertified_status"). A registration made in between does not reach the device
// before that (#136). This starts a check-in at once (Play services' receiver takes the request
// from root, it ignores an ordinary adb shell; --include-stopped-packages in case the user
// stopped them) and waits (inotify) until Checkin.xml records a newer successful check-in and,
// after it, a newer CHECKIN_COMPLETE broadcast, at most kWaitMs. They announce the check-in once
// they have taken in Google's answer, so ReadGoogleAnswer reads the new one after this.
// Empty on success, else what went wrong.
std::string CheckInWithGoogle() {
  constexpr int kWaitMs = 60000;
  constexpr std::string_view kAnnounced = "CheckinService_checkinCompleteBroadcastTime";
  const int watch = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
  if (!WatchPrefs(watch)) {  // before the first read
    const int error = errno;
    if (watch >= 0) close(watch);
    return std::string("Could not watch Google Play services' check-in: ") + strerror(error);
  }
  const std::string before = ReadCheckinNumber(kSucceeded), announcedBefore = ReadCheckinNumber(kAnnounced);
  std::string output;
  if (Run({"/system/bin/cmd", "activity", "broadcast", "--user", "0", "--include-stopped-packages", "-a",
           "android.server.checkin.CHECKIN_NOW", "-n", "com.google.android.gms/.checkin.CheckinServiceImposeReceiver"},
          output) != 0) {
    close(watch);
    return "Could not ask Google Play services to check in: " + Trimmed(output);
  }
  // Milliseconds since 1970 in decimal: a longer number, or a larger one of the same length, is later.
  auto later = [](const std::string& a, const std::string& b) { return a.size() != b.size() ? a.size() > b.size() : a > b; };
  auto newer = [&](std::string_view name, const std::string& old) {
    const std::string now = ReadCheckinNumber(name);
    return !now.empty() && (old.empty() || later(now, old));
  };
  timespec start{};
  clock_gettime(CLOCK_MONOTONIC, &start);
  for (;;) {
    if (newer(kSucceeded, before) && newer(kAnnounced, announcedBefore)) {
      close(watch);
      return {};
    }
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    const long elapsed = (now.tv_sec - start.tv_sec) * 1000 + (now.tv_nsec - start.tv_nsec) / 1000000;
    pollfd changed{watch, POLLIN, 0};
    if (elapsed >= kWaitMs || TEMP_FAILURE_RETRY(poll(&changed, 1, static_cast<int>(kWaitMs - elapsed))) <= 0) {
      close(watch);
      return "Google Play services did not finish their check-in with Google. Is Android online?";
    }
    char events[4096];
    while (read(watch, events, sizeof events) > 0) {
    }  // any change in the folder: read the file again
  }
}

// Google's answer for this device's ID as the last check-in left it in Play services' settings
// (gservices): "uncertified_status" ("1" while Google lets the ID in) and
// "uncertified_status_expiration_time_ms" (until when, ms since 1970) - about a day for a new ID
// nobody registered, about 75 days after a registration (measured 2026-12-09). Both from one
// read of the database, read only, after Play services were stopped; an entry it lacks is empty.
// Nothing when the database could not be read.
struct GoogleAnswer {
  std::string status, until;
};

std::optional<GoogleAnswer> ReadGoogleAnswer() {
  const FilesAs gms(OwnerOf(kGms));
  sqlite3* db = nullptr;
  std::optional<GoogleAnswer> answer;
  if (sqlite3_open_v2(kGservices, &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
    sqlite3_stmt* row = nullptr;
    if (sqlite3_prepare_v2(db,
                           "SELECT name, value FROM main WHERE name IN "
                           "('uncertified_status', 'uncertified_status_expiration_time_ms')",
                           -1, &row, nullptr) == SQLITE_OK) {
      GoogleAnswer read;
      int step = SQLITE_ROW;
      while ((step = sqlite3_step(row)) == SQLITE_ROW) {
        const unsigned char* name = sqlite3_column_text(row, 0);
        const unsigned char* value = sqlite3_column_text(row, 1);
        if (!name || !value) continue;
        const std::string_view key(reinterpret_cast<const char*>(name));
        std::string text(reinterpret_cast<const char*>(value));
        if (text.size() > 20) text.clear();  // not one of Google's numbers
        (key == "uncertified_status" ? read.status : read.until) = std::move(text);
      }
      if (step == SQLITE_DONE) answer = std::move(read);
    }
    sqlite3_finalize(row);  // no-op on nullptr
  }
  sqlite3_close(db);  // after a failed open too; no-op on nullptr
  return answer;
}

// Every Google app with the compliance library keeps the same answer in a file of its own and goes on
// refusing with it after Play Store and Play services have the new one: the Google app, Gmail (#278).
// Their processes are only killed, not force-stopped: a stopped app gets no notifications until its
// user opens it. Play Store works without this, so nothing here fails the refresh.
void ForgetVerdictInGoogleApps(const std::string& root) {
  std::vector<std::string> packages;
  {
    const FilesAs system(AID_SYSTEM);  // the owner of the folder: nobody else may list it
    DIR* apps = opendir(root.c_str());
    if (!apps) return;
    while (const dirent* entry = readdir(apps)) {
      const std::string name = entry->d_name;
      if (name.starts_with("com.google.android.") && name != "com.google.android.gms") packages.push_back(name);
    }
    closedir(apps);
  }
  for (const std::string& package : packages) {
    const std::string app = root + "/" + package;
    {
      const FilesAs owner(OwnerOf(app));
      struct stat file {};
      if (lstat((app + "/cache/gmscompliance.pb").c_str(), &file) != 0) continue;
    }
    std::string output;
    (void)Run({"/system/bin/cmd", "activity", "kill", "--user", "0", package}, output);
    (void)RemoveVerdictCache(app, {"cache"}, "gmscompliance.pb");
  }
}

// Whether Play services' last check-in with Google came after this start of Android.
bool CheckedInSinceStart() {
  timespec now{}, running{};
  clock_gettime(CLOCK_REALTIME, &now);
  clock_gettime(CLOCK_BOOTTIME, &running);
  return strtoll(ReadCheckinNumber(kSucceeded).c_str(), nullptr, 10) / 1000 > now.tv_sec - running.tv_sec;
}

// A check-in with Google (checkIn), then its verdict fetched anew. Empty on success, else what went
// wrong.
std::string RefreshGooglePlay(const std::string& root, bool checkIn) {
  if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::minutes(5))) return "Android did not finish starting";
  std::string output;
  if (Run({"/system/bin/cmd", "package", "path", "--user", "0", "com.android.vending"}, output) != 0 ||
      output.find("package:") == std::string::npos) {
    return "Google Play Store is not installed for the primary Android user";
  }
  if (ReadGsfId().empty()) return "Google Play services have not checked in yet";
  // The check-in first: the verdict is Google's signed answer, fetched again once its cache is
  // gone. Removed before the check-in, Play services starting up could fetch it from a server
  // that has not seen the check-in yet, and keep the old answer for days.
  if (checkIn) {
    if (std::string error = CheckInWithGoogle(); !error.empty()) return error;
  }
  // Either running package can put the old verdict back. Stop both before changing either file.
  for (const char* package : {"com.android.vending", "com.google.android.gms"}) {
    output.clear();
    if (Run({"/system/bin/cmd", "activity", "force-stop", "--user", "0", package}, output) != 0) {
      return std::string("Could not stop ") + package + ": " + Trimmed(output);
    }
  }
  const int store = RemoveVerdictCache(root + "/com.android.vending", {"cache"}, "gmscompliance.pb");
  const int services = RemoveVerdictCache(root + "/com.google.android.gms", {"files", "gmscompliance", "shared"}, "cache.pb");
  if (store || services) {
    return std::string("Could not clear the verdict cache in ") + (store ? "Google Play Store: " : "Google Play services: ") +
           strerror(store ? store : services);
  }
  ForgetVerdictInGoogleApps(root);
  return {};
}

int AnswerRefreshGooglePlay(const char* root) {
  if (const std::string error = RefreshGooglePlay(root, true); !error.empty()) {
    Answer(kInstallFailed, error);
    return 1;
  }
  // Google's answer, or none at all when it could not be read.
  const std::optional<GoogleAnswer> google = ReadGoogleAnswer();
  Answer(kInstallDone, google ? "android_id=" + ReadGsfId() + "\nuncertified_status=" + google->status +
                                    "\nuncertified_status_expiration_time_ms=" + google->until + "\n"
                              : std::string());
  return 0;
}

// WSA's developer mode as its own switch applies it (protocol.h, kDeveloperMagic).
int AnswerDeveloper(bool enabled) {
  if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::seconds(2))) {
    Answer(kNotReady, "");
    return 0;
  }
  const std::string value = enabled ? "1" : "0";
  std::string output;
  for (const char* setting : {"development_settings_enabled", "adb_enabled"}) {
    if (Run({"/system/bin/cmd", "settings", "put", "global", setting, value}, output) != 0) {
      Answer(kInstallFailed, Trimmed(output).empty() ? std::string("Cannot set ") + setting : Trimmed(output));
      return 1;
    }
  }
  (void)Run({"/system/bin/cmd", "settings", "put", "global", "adb_wifi_enabled", "0"}, output);
  (void)Run({"/system/bin/cmd", "package", enabled ? "enable" : "disable",
             "com.android.settings/com.android.settings.Settings$DevelopmentSettingsActivity"},
            output);
  Answer(kInstallDone, "");
  return 0;
}

// --- Android's start with a screen lock (protocol.h, kLockPort) -----------------------------------

constexpr char kCeAvailable[] = "sys.user.0.ce_available";  // vold: user 0 is unlocked
std::mutex g_lockWrite;  // the watcher's states and the answers share the connection

void SendLock(const uint8_t* bytes, size_t size) {
  std::lock_guard guard(g_lockWrite);
  (void)WriteAll(1, bytes, size);
}

bool UserUnlocked() { return android::base::GetProperty(kCeAvailable, "") == "true"; }

// The kind of user 0's credential from LockSettingsService's dump ("CredentialType: PIN"), read
// without checking any credential, so it spends no attempt; 0 without one.
uint8_t CredentialKind() {
  std::string output;
  (void)Run({"/system/bin/dumpsys", "lock_settings"}, output, 1 << 20);
  const size_t user = output.find("User 0");
  const size_t at = output.find("CredentialType:", user == std::string::npos ? 0 : user);
  if (at == std::string::npos) return kLockPassword;  // locked all the same: ask for any text
  std::string kind = output.substr(at + 15, output.find_first_of("\r\n", at) - at - 15);
  kind.erase(0, kind.find_first_not_of(' '));
  std::transform(kind.begin(), kind.end(), kind.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
  if (kind.rfind("none", 0) == 0) return 0;
  if (kind.rfind("pin", 0) == 0) return kLockPin;
  if (kind.rfind("pattern", 0) == 0) return kLockPattern;
  return kLockPassword;
}

// Microsoft's SystemApp: IWsaSystemApp's second transaction, waitForInitialized, returns once the
// app is initialized, which is when it starts sending WsaClient its heartbeat.
constexpr char kSystemApp[] = "com.microsoft.windows.systemapp.IWsaSystemApp";
constexpr uint32_t kWaitForInitialized = 2;

void WaitForSystemApp() {
  // waitForService hears of the service through a callback, so it needs binder threads.
  android::ProcessState::self()->startThreadPool();
  const android::String16 name(kSystemApp);
  const android::sp<android::IBinder> service = android::defaultServiceManager()->waitForService(name);
  if (service == nullptr) return;
  android::Parcel data, reply;
  data.writeInterfaceToken(name);
  (void)service->transact(kWaitForInitialized, data, &reply);
}

// At the end of the boot: locked (and how) or not; later the unlock, however it came.
void WatchLock() {
  (void)android::base::WaitForProperty("sys.boot_completed", "1");
  bool locked = false;
  if (!UserUnlocked()) {
    // A user without a credential is unlocked by Android itself, just now or in a moment.
    if (const uint8_t kind = CredentialKind(); kind != 0 && !UserUnlocked()) {
      const uint8_t state[2] = {kLockLocked, kind};
      SendLock(state, sizeof state);
      locked = true;
    }
    (void)android::base::WaitForProperty(kCeAvailable, "true");
  }
  // The host keeps WsaClient from ending the session for its missing heartbeat until this answer
  // (#225): on a slow PC SystemApp is ready long after the boot is said to be complete.
  if (!locked) {
    const uint8_t complete = kLockBootComplete;
    SendLock(&complete, 1);
    WaitForSystemApp();
  }
  const uint8_t state = kLockUnlocked;
  SendLock(&state, 1);
  if (!locked) return;
  // SystemApp is not direct-boot aware: it starts only now, and WsaClient, which ends a session
  // without its heartbeat, is told when the heartbeat comes again.
  WaitForSystemApp();
  const uint8_t booted = kLockBooted;
  SendLock(&booted, 1);
}

// --- Text and links from Windows (protocol.h, kShareTextMagic) --------------------------------------

// Starts an activity of the app; the activity manager's error, empty when it started.
std::string StartActivity(const std::vector<std::string>& intent, const std::string& package) {
  std::vector<std::string> args = {"/system/bin/cmd", "activity", "start", "--user", "0"};
  args.insert(args.end(), intent.begin(), intent.end());
  args.insert(args.end(), {"-p", package});
  std::string output;
  const int code = Run(args, output);
  const size_t error = ("\n" + output).find("\nError");  // a line of its own: the intent's line may hold the word
  if (code == 0 && error == std::string::npos) return {};
  if (output.find("unable to resolve Intent") != std::string::npos) return kShareNoActivity;
  return error == std::string::npos ? "The activity manager did not start the app" : Trimmed(output.substr(error));
}

bool WebLink(const std::string& text) {
  const bool web = text.compare(0, 8, "https://") == 0 || text.compare(0, 7, "http://") == 0;
  return web && std::none_of(text.begin(), text.end(), [](unsigned char c) { return c <= ' '; });
}

int AnswerShareText(const std::string& package, const std::string& text) {
  // The boot counts as completed a moment before the user is unlocked, and until then Android finds
  // no activity of nearly any app. SystemApp starts with the unlocked user, as the other apps do.
  if (!android::base::WaitForProperty(kCeAvailable, "true", std::chrono::minutes(5))) {
    Answer(kInstallFailed, "Android is still locked");
    return 1;
  }
  WaitForSystemApp();
  std::string error = StartActivity(
      {"-a", "android.intent.action.SEND", "-t", "text/plain", "--es", "android.intent.extra.TEXT", text}, package);
  if (error == kShareNoActivity && WebLink(text))
    error = StartActivity({"-a", "android.intent.action.VIEW", "-c", "android.intent.category.BROWSABLE", "-d", text}, package);
  Answer(error.empty() ? kInstallDone : kInstallFailed, error);
  return error.empty() ? 0 : 1;
}

// Clears a secret where the compiler cannot drop the stores (bionic has no explicit_bzero).
void Wipe(std::string& text) {
  volatile char* p = text.data();
  for (size_t i = 0; i < text.size(); ++i) p[i] = 0;
}

// Checks the credential as Android's lock screen does; a right one unlocks the user (WatchLock
// then reports it). The command's message repeats a wrong credential: it never leaves here.
uint8_t VerifyCredential(std::string& credential) {
  if (UserUnlocked()) return kLockVerified;
  std::vector<std::string> args = {"/system/bin/cmd", "lock_settings", "verify", "--old", credential, "--user", "0"};
  std::string output;
  const int code = Run(args, output);
  uint8_t answer = kLockError;
  if (code == 0 && output.find("verified successfully") != std::string::npos) answer = kLockVerified;
  else if (output.find("hrottled") != std::string::npos) answer = kLockThrottled;
  else if (output.find("didn't match") != std::string::npos) answer = kLockWrong;
  Wipe(args[4]);
  Wipe(output);
  Wipe(credential);
  return answer;
}

// --- Memory back to Windows (protocol.h, kMemoryPort) ------------------------------------------

// MemFree from /proc/meminfo in kB; -1 when it cannot be read.
long long FreeKb() {
  std::string meminfo;
  if (!android::base::ReadFileToString("/proc/meminfo", &meminfo)) return -1;
  const size_t at = meminfo.find("MemFree:");
  return at == std::string::npos ? -1 : strtoll(meminfo.c_str() + at + 8, nullptr, 10);
}

// The clean file cache that no process maps is dropped (mapped pages - the code of running apps -
// stay), then memory is compacted: free memory comes together in the blocks the balloon driver
// reports to Hyper-V, which hands them back to Windows.
void ReturnMemory() {
  const long long before = FreeKb();
  const bool dropped = android::base::WriteStringToFile("1", "/proc/sys/vm/drop_caches");
  const int dropError = errno;
  const bool compacted = android::base::WriteStringToFile("1", "/proc/sys/vm/compact_memory");
  if (!dropped || !compacted) {
    Answer(kInstallFailed, std::string("Cannot write ") + (dropped ? "compact_memory" : "drop_caches") + ": " +
                               strerror(dropped ? errno : dropError));
    return;
  }
  Answer(kMemoryReturned, "free_kb_before=" + std::to_string(before) + "\nfree_kb_after=" + std::to_string(FreeKb()) + "\n");
}

// Requests already waiting in the socket: one free-up answers all of them.
void DropQueuedRequests() {
  uint8_t queued[64];
  while (recv(0, queued, sizeof queued, MSG_DONTWAIT) > 0) {
  }
}

int MemoryFromHost() {
  // Nothing until the boot has ended (a property wait), and nothing for requests from the boot:
  // Android loads its apps right after sys.boot_completed and would only read a dropped cache back
  // before Hyper-V took the pages (measured: 4 GB freed, vmmemWSA did not move).
  android::base::WaitForProperty("sys.boot_completed", "1");
  DropQueuedRequests();
  for (;;) {
    uint8_t request = 0;
    if (!ReadAll(0, &request, 1)) return 0;  // the host or WSA ended the connection
    if (request != kMemoryReturn) return 1;
    DropQueuedRequests();  // a burst of minimize and restore frees once
    ReturnMemory();
  }
}

// --- Room for Android's data on Windows (protocol.h, kRoomMagic) --------------------------------

// What ext4 keeps back by itself (ext4_set_resv_clusters: 2 % of the disk, 4096 clusters at
// most), never less than that. WSA's /data has clusters of one block.
constexpr uint64_t kOwnReserve = 4096;

// Written by Android and not yet on its disk, so Windows still counts it as free: bytes.
uint64_t NotYetWritten() {
  std::string meminfo;
  if (!android::base::ReadFileToString("/proc/meminfo", &meminfo)) return 0;
  uint64_t kilobytes = 0;
  for (const std::string_view name : {"\nDirty:", "\nWriteback:"}) {
    const size_t at = meminfo.find(name);
    if (at != std::string::npos) kilobytes += strtoull(meminfo.c_str() + at + name.size(), nullptr, 10);
  }
  return kilobytes * 1024;
}

int LimitData(const char* text) {
  char* end = nullptr;
  errno = 0;
  const uint64_t room = strtoull(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0') return 126;
  struct stat data;
  struct statvfs space;
  if (stat("/data", &data) != 0 || statvfs("/data", &space) != 0 || space.f_frsize == 0) {
    printf("/data: %s", strerror(errno));
    return 1;
  }
  const std::string link = "/sys/dev/block/" + std::to_string(major(data.st_dev)) + ":" + std::to_string(minor(data.st_dev));
  std::string device;
  if (!android::base::Readlink(link, &device)) {
    printf("%s: %s", link.c_str(), strerror(errno));
    return 1;
  }
  // f_bfree is what is free on the disk, the reserve included: each message sets it anew.
  const uint64_t pending = NotYetWritten();
  const uint64_t usable = (room > pending ? room - pending : 0) / space.f_frsize;
  const uint64_t reserve = std::max<uint64_t>(space.f_bfree > usable ? space.f_bfree - usable : 0, kOwnReserve);
  const std::string file = "/sys/fs/ext4/" + android::base::Basename(device) + "/reserved_clusters";
  if (!android::base::WriteStringToFile(std::to_string(reserve), file)) {
    printf("%s: %s", file.c_str(), strerror(errno));
    return 1;
  }
  constexpr uint64_t kMiB = 1024 * 1024;
  printf("%llu MB, %llu MB of the disk kept back", static_cast<unsigned long long>(room / kMiB),
         static_cast<unsigned long long>(reserve * space.f_frsize / kMiB));
  return 0;
}

int LockFromHost() {
  std::thread(WatchLock).detach();
  for (;;) {
    uint8_t request = 0;
    uint8_t length[2] = {};
    if (!ReadAll(0, &request, 1)) _exit(0);  // the host or WSA ended the connection
    if (request != kLockVerify || !ReadAll(0, length, 2)) _exit(1);
    const size_t size = length[0] | length[1] << 8;
    if (size == 0 || size > kLockMaxCredential) _exit(1);
    std::string credential(size, '\0');
    if (!ReadAll(0, credential.data(), size)) _exit(0);
    const uint8_t answer = VerifyCredential(credential);
    SendLock(&answer, 1);
  }
}

int InstallFromHost() {
  InstallHeader header;
  if (!ReadAll(0, &header, sizeof header)) return 1;  // the host went away
  const bool query = header.magic == kQueryMagic, list = header.magic == kListMagic;
  const bool manage = header.magic == kUninstallMagic || header.magic == kClearMagic;
  const bool developer = header.magic == kDeveloperMagic;
  const bool shareText = header.magic == kShareTextMagic && header.count > 0 && header.count <= kShareMaxText;
  if (header.magic == kRefreshGooglePlayMagic) {
    if (header.version != kInstallVersion || header.packageLength != 0 || header.count != 0) {
      Answer(kInstallInvalid, "Unsupported request");
      return 1;
    }
    return AnswerRefreshGooglePlay(kDataRoot);
  }
  if (header.magic == kInstalledPackagesMagic) {
    if (header.version != kInstallVersion || header.packageLength != 0 || header.count != 0) {
      Answer(kInstallInvalid, "Unsupported request");
      return 1;
    }
    if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::seconds(2))) {
      Answer(kNotReady, "");
      return 0;
    }
    std::string packages;
    const int code = Run({"/system/bin/cmd", "package", "list", "packages", "--user", "0"}, packages, 1 << 20);
    if (code != 0 || packages.empty() || packages.size() > UINT16_MAX) {
      Answer(kInstallFailed, "Could not read the complete Android package list");
      return 1;
    }
    Answer(kInstallDone, packages);
    return 0;
  }
  if (header.magic == kLaunchableMagic) {
    if (header.version != kInstallVersion || header.packageLength != 0 || header.count != 0) {
      Answer(kInstallInvalid, "Unsupported request");
      return 1;
    }
    if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::seconds(2)) || !UserUnlocked()) {
      Answer(kNotReady, "");
      return 0;
    }
    return AnswerLaunchable();
  }
  if (developer) {
    if (header.version != kInstallVersion || header.packageLength != 0 || header.count > 1) {
      Answer(kInstallInvalid, "Unsupported request");
      return 1;
    }
    return AnswerDeveloper(header.count == 1);
  }
  if (!query && !list && !manage && !shareText && (header.magic != kInstallMagic || header.count == 0 || header.count > kInstallMaxFiles)) {
    Answer(kInstallInvalid, "Unsupported request");
    return 1;
  }
  if (header.version != kInstallVersion || (!list && header.packageLength == 0) || header.packageLength > kInstallMaxName) {
    Answer(kInstallInvalid, "Unsupported request");
    return 1;
  }
  std::string package(header.packageLength, '\0');
  if (!package.empty() && (!ReadAll(0, package.data(), package.size()) || !ValidPackage(package))) {
    Answer(kInstallInvalid, "Invalid package name");
    return 1;
  }
  if (query) return AnswerQuery(package);
  std::string text(shareText ? header.count : 0, '\0');
  if (shareText && (!ReadAll(0, text.data(), text.size()) || text.find('\0') != std::string::npos)) {
    Answer(kInstallInvalid, "Invalid text");
    return 1;
  }
  if (list || manage || shareText) {
    if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::minutes(5))) {
      Answer(kInstallFailed, "Android did not finish starting");
      return 1;
    }
    if (list) return AnswerList();
    if (shareText) return AnswerShareText(package, text);
    return AnswerManage(header.magic == kUninstallMagic ? "uninstall" : "clear", package);
  }

  // A folder of its own, only for root, removed whatever happens.
  ClearStaging();
  const std::string staging = std::string(kStagingRoot) + "/install-" + std::to_string(getpid());
  if (mkdir(staging.c_str(), 0700) != 0) {
    Answer(kInstallFailed, std::string("Cannot create ") + staging + ": " + strerror(errno));
    return 1;
  }
  struct Staged {
    InstallKind kind;
    std::string name, path;
  };
  std::vector<Staged> files;
  uint64_t total = 0;
  std::vector<uint8_t> buffer(1 << 20);
  for (uint32_t i = 0; i < header.count; ++i) {
    InstallFile file;
    if (!ReadAll(0, &file, sizeof file) || (file.kind != kInstallApk && file.kind != kInstallObb) || file.nameLength == 0 ||
        file.nameLength > kInstallMaxName || file.size > kInstallMaxBytes - total) {
      RemoveTree(staging);
      Answer(kInstallInvalid, "Invalid file entry");
      return 1;
    }
    std::string name(file.nameLength, '\0');
    if (!ReadAll(0, name.data(), name.size()) || !ValidName(name)) {
      RemoveTree(staging);
      Answer(kInstallInvalid, "Invalid file name");
      return 1;
    }
    for (const Staged& s : files)
      if (s.name == name) {
        RemoveTree(staging);
        Answer(kInstallInvalid, "A file name repeats: " + name);
        return 1;
      }
    const std::string path = staging + "/" + name;
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    bool ok = fd >= 0;
    for (uint64_t left = file.size; ok && left;) {
      const size_t chunk = static_cast<size_t>(std::min<uint64_t>(left, buffer.size()));
      ok = ReadAll(0, buffer.data(), chunk) && WriteAll(fd, buffer.data(), chunk);
      left -= chunk;
    }
    if (fd >= 0 && close(fd) != 0) ok = false;
    if (!ok) {
      RemoveTree(staging);
      Answer(kInstallFailed, std::string("Receiving ") + name + " failed: " + strerror(errno));
      return 1;
    }
    total += file.size;
    files.push_back({static_cast<InstallKind>(file.kind), name, path});
  }
  const uint8_t received = kInstallReceived;
  (void)WriteAll(1, &received, 1);

  // wsa-elevated listens from early in the boot, the package manager comes with system_server:
  // WSA-Next may have started Android for this very installation. A property wait, no polling.
  if (!android::base::WaitForProperty("sys.boot_completed", "1", std::chrono::minutes(5))) {
    RemoveTree(staging);
    Answer(kInstallFailed, "Android did not finish starting");
    return 1;
  }

  // cmd opens the files and hands them to the package manager (as for `adb install-multiple`).
  std::vector<std::string> args = {"/system/bin/cmd", "package", "install", "-r"};
  for (const Staged& s : files)
    if (s.kind == kInstallApk) args.push_back(s.path);
  if (args.size() == 4) {
    RemoveTree(staging);
    Answer(kInstallInvalid, "No APK to install");
    return 1;
  }
  std::string output;
  const int code = Run(args, output);
  output = Trimmed(output);
  if (code != 0 || output.find("Success") == std::string::npos) {
    RemoveTree(staging);
    Answer(kInstallFailed, output.empty() ? "The package manager did not run" : output);
    return 1;
  }
  for (const Staged& s : files) {
    if (s.kind != kInstallObb) continue;
    std::string error;
    if (!PlaceObb(package, s.path, s.name, error)) {
      RemoveTree(staging);
      Answer(kInstallFailed, error);
      return 1;
    }
  }
  RemoveTree(staging);
  Answer(kInstallDone, output);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc != 2 || getuid() != 0) return 126;
  const std::string_view job = argv[1];
  signal(SIGPIPE, SIG_IGN);
  // None of the daemon's supplementary groups. An installation writes expansion files to the shared
  // storage, whose folders let these two in.
  const gid_t groups[] = {AID_ROOT, AID_MEDIA_RW, AID_EXT_OBB_RW};
  if (setgroups(job == kInstallOption ? 3 : 1, groups) != 0 || chdir("/") != 0) return 126;
  umask(077);

  if (job == kGsfIdOption) return PrintGsfId();
  if (job == kRefreshGooglePlayOption) {
    // Play services check in after many starts, not after every one: a check-in of our own only
    // when there was none since this one.
    const std::string error = RefreshGooglePlay(kDataRoot, !CheckedInSinceStart());
    (void)fputs(error.c_str(), stdout);
    return error.empty() ? 0 : 1;
  }
  if (job.starts_with(kRoomOption)) return LimitData(argv[1] + sizeof kRoomOption - 1);
  if (job == kInstallOption) return InstallFromHost();
  if (job == kLockOption) return LockFromHost();
  if (job == kMemoryOption) return MemoryFromHost();
  return 126;
}
