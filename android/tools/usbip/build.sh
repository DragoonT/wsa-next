#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
set -euo pipefail
cd "$(dirname "$0")"
: "${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to the Linux Android NDK}"
cc=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/linux-x86_64/bin/x86_64-linux-android35-clang
"$cc" -Wall -Wextra -Werror -O2 -pie -fPIE -Wl,-z,relro,-z,now -s attach.c -o attach
