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

// wsa-elevate-exec: started by wsa-elevated only, after Windows Hello said yes. Its executable's
// label makes the exec enter the elevated domain (sepolicy wsa_elevate.te), which exists in the debug
// mode only.
//
//   wsa-elevate-exec <pidfd> <fd0> <fd1> <fd2> <terminal 0|1> <cwd> <program> [arguments...]
//
// <pidfd> (inherited) refers to the client process; its descriptors <fd0..2> become 0, 1 and 2.

#include <errno.h>
#include <grp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <termios.h>
#include <unistd.h>

namespace {

int ParseInt(const char* text) {
  char* end = nullptr;
  errno = 0;
  const long value = strtol(text, &end, 10);
  if (errno != 0 || end == text || *end != '\0' || value < -1 || value > 1 << 20) return -2;
  return static_cast<int>(value);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 8 || getuid() != 0) return 126;
  const int pidfd = ParseInt(argv[1]);
  const int fds[3] = {ParseInt(argv[2]), ParseInt(argv[3]), ParseInt(argv[4])};
  const bool terminal = strcmp(argv[5], "1") == 0;
  if (pidfd < 0 || fds[0] < 0 || fds[1] < 0 || fds[2] < 0) return 126;

  int taken[3];
  for (int i = 0; i < 3; ++i) {
    taken[i] = static_cast<int>(syscall(__NR_pidfd_getfd, pidfd, fds[i], 0));
    if (taken[i] < 0) return 125;  // the client went away
  }
  for (int i = 0; i < 3; ++i) {
    if (dup2(taken[i], i) < 0) return 125;
  }
  for (int i = 0; i < 3; ++i) {
    if (taken[i] > 2) close(taken[i]);
  }
  close(pidfd);

  // Root as root logs in: none of the daemon's supplementary groups.
  const gid_t rootGroup = 0;
  setgroups(1, &rootGroup);
  setsid();
  if (terminal) ioctl(0, TIOCSCTTY, 0);
  if (chdir(argv[6]) != 0 && chdir("/") != 0) return 126;
  execv(argv[7], argv + 7);
  fprintf(stderr, "0: %s: %s\n", argv[7], strerror(errno));
  return 127;
}
