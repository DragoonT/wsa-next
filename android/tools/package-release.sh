#!/usr/bin/env bash
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Package a WSA-Next release: every component as one zstd stream plus manifest.json, the file the
# installer (WSA-Next.exe) reads. See src/core/Manifest.h for the format.
#
# Usage: package-release.sh --images <dir> --wsa <dir> --initrd <file> --out <dir> --version <v>
#                           [--kernel <file>] [--android <text>] [--variant <text>] [--base-url <url>] [--wsapatch <file>]
#                           [--overlay <dir>] [--signed <dir>] [--arch x64|arm64] [--vendor-audio <file>]
#                           [--kernelsu "<tag> <version>"] [--nogapps-webview <apk>]
#   --images    tools/build.sh output with system.vhdx, system_ext.vhdx, product.vhdx and
#               vendor/lib64/libsoft_attestation_cert.so
#   --wsa       unpacked WSA 2407 package (AppxManifest.xml, WsaClient\, vendor.vhdx, Tools\kernel ...)
#   --initrd    the initrd to boot with (tools/make_stock_initrd.sh)
#   --kernel    kernel from the same build as system_ext (defaults to <wsa>/Tools/kernel)
#   --out       output folder (manifest.json and the .zst files)
#   --base-url  prefix for the component URLs in the manifest (default: relative to the manifest)
#   --overlay   folder of files that replace files of the same name in the Windows package, such as
#               the host graphics libraries built from source (ANGLE, Vulkan loader); each must
#               replace an existing file, and its SHA256SUMS.txt must match
#   --signed    folder with the publisher's signed copies of the four Windows files patched below
#               (WsaClient.exe, WSACodecs.dll, gfxstream_backend.dll, wsldevicehost.dll); each must be
#               the file patched here plus a signature (tools/use-signed.py). Without it a signature
#               the patches have broken is taken off
#   --arch      processor family of the images (default x64); written to the manifest as "arch" for
#               arm64, so that WSA-Next for one family refuses a release built for the other
#   --vendor-audio  arm64: AOSP's android.hardware.audio.service built 64-bit, put into Microsoft's
#               vendor image in place of its 32-bit one (see the vendor section below)
#   --kernelsu  the KernelSU-Next release of kernelsu.ko in the images (kernel/build-kernel.sh writes
#               it to kernelsu.txt, e.g. "v3.4.2 33355"); written to the manifest as "kernelsu", so
#               that WSA-Next offers KernelSU-Next mode and fetches that release's manager. Without
#               it the mode is not offered for the release.
#   --nogapps-webview  AOSP's prebuilt webview.apk (external/chromium-webview/<ver>/<arch>/webview.apk).
#               When given, also builds system_ext-nogapps.vhdx.zst and product-nogapps.vhdx.zst
#               and lists them under the optional top-level "noGapps" object in manifest.json.
#               Older WSA-Next releases read past it unchanged.
#
# The code patched into Microsoft's files is assembled from tools/asm with clang: $CLANG, else the
# one in the AOSP tree $AOSP, else an Android NDK's or the one in the PATH (tools/asmpatch.py).
#
# Unchanged components keep their file: a .zst already in <out> that unpacks to exactly the source
# (same SHA-256) is not compressed again. The check reads the .zst itself, so a file swapped in by
# hand never goes out with another file's digests (0.5.4: a kept ARM64 kernel.zst against the
# digest of the newer kernel input).
set -euo pipefail

IMAGES= WSA= INITRD= KERNEL= OUT= VERSION= ANDROID="Android 15" VARIANT="Google Play" BASE_URL= WSAPATCH= OVERLAY= ARCH=x64 VENDOR_AUDIO= KERNELSU= NOGAPPS_WEBVIEW= SIGNED=
while [[ $# -gt 0 ]]; do
    case $1 in
        --images) IMAGES=$2; shift 2 ;;
        --wsa) WSA=$2; shift 2 ;;
        --initrd) INITRD=$2; shift 2 ;;
        --kernel) KERNEL=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --version) VERSION=$2; shift 2 ;;
        --android) ANDROID=$2; shift 2 ;;
        --variant) VARIANT=$2; shift 2 ;;
        --base-url) BASE_URL=$2; shift 2 ;;
        --wsapatch) WSAPATCH=$2; shift 2 ;;
        --overlay) OVERLAY=$2; shift 2 ;;
        --signed) SIGNED=$2; shift 2 ;;
        --arch) ARCH=$2; shift 2 ;;
        --vendor-audio) VENDOR_AUDIO=$2; shift 2 ;;
        --kernelsu) KERNELSU=$2; shift 2 ;;
        --nogapps-webview) NOGAPPS_WEBVIEW=$2; shift 2 ;;
        *) echo "unknown argument $1" >&2; exit 2 ;;
    esac
done
if [[ -n $KERNELSU && ! $KERNELSU =~ ^v[0-9][0-9.]*\ [0-9]+$ ]]; then
    echo "--kernelsu must be \"<tag> <version>\", e.g. \"v3.4.2 33355\"" >&2; exit 2
fi
for v in IMAGES WSA INITRD OUT VERSION; do
    [[ -n ${!v} ]] || { echo "--${v,,} is required" >&2; exit 2; }
done
[[ $ARCH == x64 || $ARCH == arm64 ]] || { echo "--arch must be x64 or arm64" >&2; exit 2; }
# A new USB-capable kernel must not silently fall back to an unrelated system_ext.
if [[ -n $KERNEL && ! -f $IMAGES/system_ext.vhdx.pair ]] &&
   grep -Fq '  vhci-hcd.ko' "$(dirname "$KERNEL")/SHA256SUMS" 2>/dev/null; then
    echo "missing system_ext.vhdx.pair for USB kernel" >&2; exit 2
fi
for tool in zstd tar sha256sum; do
    command -v $tool >/dev/null || { echo "$tool is required" >&2; exit 1; }
done
log() { printf '[package] %s\n' "$*" >&2; }

mkdir -p "$OUT"
rm -f "$OUT/.sources"  # the stamps of older versions of this script
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
COMPONENTS=()

# pack <id> <source file> <its SHA-256> <.zst>: compresses the source unless the .zst there unpacks to it.
pack() {
    local id=$1 src=$2 sum=$3 zst=$4
    # A failed or partial unpack gives another digest, so the file is compressed again.
    if [[ -f $zst && $(zstd -dcq --long=31 "$zst" 2>/dev/null | sha256sum | cut -d' ' -f1) == "$sum" ]]; then
        log "$id: unchanged"
        return
    fi
    log "$id: compressing $(numfmt --to=iec "$(stat -c %s "$src")")"
    # A 128 MB window: unpacking needs no more memory than that, where the 2 GB window of the releases
    # up to 0.6.2 left PCs short on memory swapping, and all cores can work at packing. Measured on
    # product.vhdx (2 GB): 10% larger, packed in 4.5 minutes instead of 12. A lower level saves
    # little time and costs much more (level 17: 17% larger, 12: 23%).
    zstd -q -19 --long=27 -T0 -f "$src" -o "$zst.new"
    mv -f "$zst.new" "$zst"
}

# component <id> <kind> <target> <source file> [optional]
component() {
    local id=$1 kind=$2 target=$3 src=$4 optional=${5:-false}
    local zst="${target##*/}.zst"  # system.vhdx.zst, kernel.zst, initrd.img.zst
    [[ $kind == archive ]] && zst="$id.tar.zst"
    local size sum
    size=$(stat -c %s "$src")
    sum=$(sha256sum "$src" | cut -d' ' -f1)
    if [[ -f $IMAGES/system_ext.vhdx.pair && ( $id == kernel || $id == system_ext ) ]]; then
        grep -Fxq "$sum  ${target##*/}" "$IMAGES/system_ext.vhdx.pair" ||
            { echo "$target does not match the system_ext kernel pair" >&2; exit 1; }
    fi
    pack "$id" "$src" "$sum" "$OUT/$zst"
    local packed packedSum
    packed=$(stat -c %s "$OUT/$zst")
    packedSum=$(sha256sum "$OUT/$zst" | cut -d' ' -f1)
    log "$id: $(numfmt --to=iec "$size") -> $(numfmt --to=iec "$packed")"
    # "sha256": the unpacked file as installed (disks and files). The manifest is signed, so the
    # installed Android images can be checked against the official release.
    COMPONENTS+=("$(printf '    {\n      "id": "%s",\n      "kind": "%s",\n      "target": "%s",\n      "url": "%s",\n      "packedSize": %s,\n      "packedSha256": "%s",\n      "size": %s,%s\n      "version": "%s"%s\n    }' \
        "$id" "$kind" "$target" "$BASE_URL$zst" "$packed" "$packedSum" "$size" \
        "$([[ $kind != archive ]] && printf '\n      "sha256": "%s",' "$sum")" "$VERSION" \
        "$([[ $optional == true ]] && printf ',\n      "optional": true')")")
}

# The Windows part: the package without the Android disks, the boot files (own components) and
# the scripts of the tools it was unpacked with. The tar is reproducible (sorted, fixed owner).
STAGE=$WORK/windows
mkdir -p "$STAGE"
(cd "$WSA" && find . -type f \
    ! -name '*.vhdx' ! -path './Tools/*' ! -name 'Install.ps1' ! -name 'Run.bat' ! -name 'MakePri.ps1' \
    ! -name 'makepri.exe' ! -name 'filelist.txt' ! -name 'upgrade-magisk.md' ! -name 'WSAPatch.exe' \
    ! -path './pri/*' ! -path './xml/*' -print0) |
    (cd "$WSA" && xargs -0 cp --parents -t "$STAGE")
[[ -f $STAGE/AppxManifest.xml ]] || { echo "no AppxManifest.xml in $WSA" >&2; exit 1; }
if [[ -n $OVERLAY ]]; then
    # Files built from source replace Microsoft's: checked against the overlay's own SHA256SUMS.txt,
    # and only files the package already has (a typo must not add a stray DLL next to WsaClient).
    [[ -f $OVERLAY/SHA256SUMS.txt ]] || { echo "no SHA256SUMS.txt in $OVERLAY" >&2; exit 1; }
    (cd "$OVERLAY" && sha256sum --check --quiet SHA256SUMS.txt) || { echo "overlay checksums do not match" >&2; exit 1; }
    while read -r _ name; do
        name=${name%$'\r'}  # a SHA256SUMS.txt written on Windows
        [[ -f $STAGE/$name ]] || { echo "overlay $name replaces nothing in the Windows package" >&2; exit 1; }
        cp "$OVERLAY/$name" "$STAGE/$name"
        log "windows: $name from $(basename "$OVERLAY")"
    done < "$OVERLAY/SHA256SUMS.txt"
fi
# WSA's device host ends itself on a virtiofs request it cannot read, and takes Android's network
# with it: the corruption callback returns instead (see the script).
command -v python3 >/dev/null || { echo "python3 is required" >&2; exit 1; }
# Each patch is assigned first: set -e stops on a failed assignment, not on a failure inside an argument.
patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/patch-wsldevicehost.py" "$STAGE/wsldevicehost.dll")
log "windows: $patched"
# Hardware video drawn into Android's buffers kept the aperture of the size the app first configured,
# so a stream that changes size mid-way was squeezed into part of the frame and the rest stayed green
# (#186, #189): the video processor gets the decoder's own display area instead (see the script).
patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/patch-wsacodecs.py" "$STAGE/WSACodecs.dll")
log "windows: $patched"
# gfxstream: a closed hardware video decoder kept its Media Foundation pipeline in WsaClient (about
# 135 MB each, #205, x64); the ETC2 RGBA8 decoder filled one block in 64 (invisible sprites); the
# async frame handoff let SurfaceFlinger show old frames; ASTC decoded on the GPU stalled Vulkan
# games for seconds per texture, so it is decoded on the CPU (x64); WsaClient crashed when a program
# shared by two OpenGL ES contexts was deleted while one still used it (discussion #24). See the script.
patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/patch-gfxstream.py" "$STAGE/gfxstream_backend.dll")
log "windows: $patched"
# WsaClient ended a second after its start when Windows refused a setting for WSA's crash report
# helper, which Android does not need (#46). See the script.
patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/patch-wsaclient.py" "$STAGE/WsaClient/WsaClient.exe")
log "windows: $patched"
# The patches changed these four files after whoever signed them. With --signed the publisher's signed
# copies take their place, and only when they are the very files patched here. Without it a signature
# that no longer matches goes. No file with a broken signature may be packed (#307).
for name in WsaClient/WsaClient.exe WSACodecs.dll gfxstream_backend.dll wsldevicehost.dll; do
    if [[ -n $SIGNED ]]; then
        patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/use-signed.py" "$STAGE/$name" "$SIGNED/$(basename "$name")")
    else
        patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/use-signed.py" --strip "$STAGE/$name")
    fi
    [[ -z $patched ]] || log "windows: $patched"
done
patched=$(python3 "$(dirname "${BASH_SOURCE[0]}")/use-signed.py" --check "$STAGE")
log "windows: $patched"
tar --format=pax --sort=name --owner=0 --group=0 --numeric-owner --mtime='2024-07-01 00:00Z' \
    --pax-option=exthdr.name=%d/PaxHeaders/%f,delete=atime,delete=ctime -C "$STAGE" -cf "$WORK/windows.tar" .
# Metadata and the empty user data disk are part of Microsoft's package.
for disk in metadata userdata; do
    [[ -f $WSA/$disk.vhdx ]] && cp "$WSA/$disk.vhdx" "$WORK/$disk.vhdx"
done

# The vendor image as the WSA tools unpack it carries init.windows_x86_64.rc.backup (the original
# beside the patched init.windows_x86_64.rc, which also belongs to the radio user). init parses every
# file in /vendor/etc/init, so the backup ran Microsoft's early-init and fs actions a second time:
# mount_all twice (the second pass fails over the virtiofs shares), a second binfmt_misc mount, and
# duplicate service definitions. The cleaned image is kept in <out>/.vendor keyed by the input's
# SHA-256: VHDX files carry random GUIDs, and rebuilding it every run would change the vendor disk of
# every release and make every user download it again.
#
# ARM64 (Snapdragon X, whose Oryon cores run no 32-bit code, #24): Microsoft's vendor image has
# 32-bit-only services. The audio HAL service is replaced by AOSP's built 64-bit (--vendor-audio,
# device/wsa/wsa_arm64/wsa_arm64.mk), keeping its SELinux label, mode and owner; omx and cas have
# no 64-bit build here and are taken out (their init scripts and VINTF entries). Enable Codec2
# as the software codec path. Microsoft's build.prop otherwise hides every Codec2 component
# from MediaCodecList. The image is AOSP ext4 with shared blocks and almost no free space:
# it is grown, its blocks unshared, edited and shrunk again.
# The x64 OMX patch uses two methods of the 32-bit libui. Check both possible
# implementations in the images being packaged, also on cache hits.
check_omx_libui() {
    local part=$1 path=$2 expected=$3 digest
    qemu-img convert -f vhdx -O raw "$IMAGES/$part.vhdx" "$WORK/omx-libui.img"
    digest=$(debugfs -R "cat $path" "$WORK/omx-libui.img" 2>/dev/null | sha256sum | cut -d' ' -f1)
    rm -f "$WORK/omx-libui.img"
    [[ $digest == "$expected" ]] || {
        echo "vendor: OMX patch does not know $part:$path ($digest)" >&2; exit 1;
    }
}

VENDOR=$WSA/vendor.vhdx
VENDOR_RC=/etc/init/init.windows_$([[ $ARCH == arm64 ]] && echo arm64 || echo x86_64).rc
vendor_in=$(sha256sum "$VENDOR" | cut -d' ' -f1)
vendor_key=$vendor_in
# Keymaster runs from Microsoft's vendor disk. Rebuilding system.img alone leaves the
# expired EC intermediate in place. Take the vendor variant from the same AOSP build.
attest_path=/lib64/libsoft_attestation_cert.so
[[ -s $IMAGES/vendor$attest_path ]] ||
    { echo "vendor: build libsoft_attestation_cert.vendor first" >&2; exit 1; }
cp "$IMAGES/vendor$attest_path" "$WORK/attest.so"
python3 -I "$(dirname "${BASH_SOURCE[0]}")/check-soft-attestation.py" "$ARCH" "$WORK/attest.so"
attest_result=$(sha256sum "$WORK/attest.so" | cut -d' ' -f1)
# Microsoft's library in the 2407 vendor disk.
case $ARCH in
    x64) attest_known=c58e24bc67dd52550e43bacb0bd0944f42cda85a2edfd46030056f0bd0cdf116 ;;
    arm64) attest_known=247ef7e6e2211f5d14c5220bff3dc9a4a26e941cb6c4130f7d8cf7bb9bd25a26 ;;
esac
if [[ $ARCH == arm64 ]]; then
    [[ -f $VENDOR_AUDIO ]] || { echo "--vendor-audio (64-bit android.hardware.audio.service) is required for arm64" >&2; exit 2; }
    vendor_key="$vendor_in $(sha256sum "$VENDOR_AUDIO" | cut -d' ' -f1) $attest_result arm64-vendor-2"
else
    for tool in qemu-img debugfs; do
        command -v "$tool" >/dev/null || { echo "vendor: $tool is required for the x64 OMX patch" >&2; exit 1; }
    done
    check_omx_libui system /system/lib/libui.so 09e09ff9dbad02767ba8d3716e5aad666fb6e63f5ee174ae625d1681b8010c85
    check_omx_libui system_ext /apex/com.android.vndk.v33.apex 0468c51f4b79779a0706fefda8c38e6e27e2b8ddad184c25e4f59b5a39610a9f
    log "vendor: verified both 32-bit OMX graphics ABIs"
    OMX_PATCH=$(dirname "${BASH_SOURCE[0]}")/patch-libstagefrighthw.py
    # The key names the patched decoder, not the script: a change that gives the same decoder must
    # not give every user another vendor disk to download.
    omx_result=$(sed -n 's/^PATCHED = "\([0-9a-f]\{64\}\)"$/\1/p' "$OMX_PATCH")
    vendor_key="$vendor_in ${omx_result:?no PATCHED digest in $OMX_PATCH} $attest_result x64-omx-2"
fi
# Replaces a file and keeps the original's mode, owner and SELinux label.
vendor_replace() {
    local img=$1 path=$2 src=$3 mode uid gid
    read -r mode uid gid < <(debugfs -R "stat $path" "$img" 2>/dev/null |
        awk '{ for (i = 1; i < NF; i++) { if ($i == "Mode:") m = $(i + 1); if ($i == "User:") u = $(i + 1); if ($i == "Group:") g = $(i + 1) } }
             END { sub(/^0+/, "", m); print m, u, g }')
    debugfs -R "ea_get -f $WORK/label.bin $path security.selinux" "$img" >/dev/null 2>&1
    [[ -s $WORK/label.bin && -n $mode ]] || { echo "vendor: no label or mode for $path" >&2; exit 1; }
    debugfs -w -f - "$img" >/dev/null 2>&1 <<EOF
rm $path
write $src $path
sif $path mode 0100$mode
sif $path uid $uid
sif $path gid $gid
ea_set -f $WORK/label.bin $path security.selinux
EOF
    rm -f "$WORK/label.bin"
}
# The digest of the attestation library in the image: Microsoft's, or the one built here.
vendor_attestation_digest() {
    local digest
    digest=$(debugfs -R "cat $attest_path" "$1" 2>/dev/null | sha256sum | cut -d' ' -f1)
    [[ $digest == "$attest_known" || $digest == "$attest_result" ]] ||
        { echo "vendor: unexpected $attest_path ($digest)" >&2; exit 1; }
    echo "$digest"
}
# The image must be writable already (blocks unshared, room for a larger file).
vendor_refresh_attestation() {
    local img=$1
    debugfs -R "ea_get -f $WORK/attest-label $attest_path security.selinux" "$img" >/dev/null 2>&1
    [[ $(tr -d '\000' < "$WORK/attest-label") == u:object_r:vendor_file:s0 ]] ||
        { echo "vendor: unexpected label on $attest_path" >&2; exit 1; }
    vendor_replace "$img" "$attest_path" "$WORK/attest.so"
    debugfs -R "dump $attest_path $WORK/attest-verify.so" "$img" >/dev/null 2>&1
    debugfs -R "ea_get -f $WORK/attest-label-after $attest_path security.selinux" "$img" >/dev/null 2>&1
    cmp -s "$WORK/attest.so" "$WORK/attest-verify.so" &&
        cmp -s "$WORK/attest-label" "$WORK/attest-label-after" ||
        { echo "vendor: verification failed for $attest_path" >&2; exit 1; }
    log "vendor: refreshed $ARCH EC software attestation chain"
}
vendor_enable_arm64_codec2() {
    local img=$1 written
    debugfs -R 'cat /build.prop' "$img" 2>/dev/null > "$WORK/vendor-build.prop"
    [[ -s $WORK/vendor-build.prop ]] || { echo "vendor: cannot read build.prop" >&2; exit 1; }
    awk '
        /^[[:space:]]*debug\.stagefright\.ccodec[[:space:]]*=/ { ++settings; next }
        { print }
        END {
            if (settings > 1) {
                print "vendor: duplicate debug.stagefright.ccodec setting" > "/dev/stderr"
                exit 1
            }
            print "debug.stagefright.ccodec=4"
        }
    ' "$WORK/vendor-build.prop" > "$WORK/vendor-codec2.prop"
    vendor_replace "$img" /build.prop "$WORK/vendor-codec2.prop"
    written=$(debugfs -R 'cat /build.prop' "$img" 2>/dev/null)
    [[ $written == "$(cat "$WORK/vendor-codec2.prop")" ]] || { echo "vendor: build.prop verification failed" >&2; exit 1; }
}
if [[ -f $OUT/.vendor/vendor.vhdx && $(cat "$OUT/.vendor/source" 2>/dev/null) == "$vendor_key" ]]; then
    VENDOR=$OUT/.vendor/vendor.vhdx
    log "vendor: cleaned image from $OUT/.vendor"
elif command -v qemu-img >/dev/null && command -v debugfs >/dev/null; then
    qemu-img convert -f vhdx -O raw "$VENDOR" "$WORK/vendor.img"
    changed=
    if debugfs -R "stat $VENDOR_RC.backup" "$WORK/vendor.img" 2>/dev/null | grep -q '^Inode:'; then
        debugfs -w -R "rm $VENDOR_RC.backup" "$WORK/vendor.img" >/dev/null 2>&1
        debugfs -w -f - "$WORK/vendor.img" >/dev/null 2>&1 <<EOF
sif $VENDOR_RC uid 0
sif $VENDOR_RC gid 0
EOF
        changed=1
        log "vendor: removed $VENDOR_RC.backup"
    fi
    if [[ $ARCH == x64 ]]; then
        omx_path=/lib/libstagefrighthw.so
        debugfs -R "dump $omx_path $WORK/omx.so" "$WORK/vendor.img" >/dev/null 2>&1
        [[ -s $WORK/omx.so ]] || { echo "vendor: cannot extract $omx_path" >&2; exit 1; }
        sha_before=$(sha256sum "$WORK/omx.so" | cut -d' ' -f1)
        python3 -I "$OMX_PATCH" "$WORK/omx.so"
        sha_after=$(sha256sum "$WORK/omx.so" | cut -d' ' -f1)
        attest_before=$(vendor_attestation_digest "$WORK/vendor.img")
        if [[ $sha_before != "$sha_after" || $attest_before != "$attest_result" ]]; then
            blocks=$(dumpe2fs -h "$WORK/vendor.img" 2>/dev/null | awk -F: '/^Block count/ {gsub(/ /, "", $2); print $2}')
            [[ $blocks =~ ^[0-9]+$ ]] || { echo "vendor: could not read block count" >&2; exit 1; }
            debugfs -R "ea_get -f $WORK/omx-label $omx_path security.selinux" "$WORK/vendor.img" >/dev/null 2>&1
            [[ -s $WORK/omx-label && $(tr -d '\000' < "$WORK/omx-label") == u:object_r:vendor_file:s0 ]] ||
                { echo "vendor: unexpected label on $omx_path" >&2; exit 1; }
            truncate -s +64M "$WORK/vendor.img"
            resize2fs "$WORK/vendor.img" >/dev/null 2>&1
            e2fsck -fy -E unshare_blocks "$WORK/vendor.img" >/dev/null 2>&1 || [[ $? -le 1 ]] || { echo "vendor: unsharing blocks failed" >&2; exit 1; }
            [[ $attest_before == "$attest_result" ]] || vendor_refresh_attestation "$WORK/vendor.img"
            if [[ $sha_before != "$sha_after" ]]; then
                vendor_replace "$WORK/vendor.img" "$omx_path" "$WORK/omx.so"
            fi
            debugfs -R "dump $omx_path $WORK/omx-verify.so" "$WORK/vendor.img" >/dev/null 2>&1
            debugfs -R "ea_get -f $WORK/omx-label-after $omx_path security.selinux" "$WORK/vendor.img" >/dev/null 2>&1
            cmp -s "$WORK/omx.so" "$WORK/omx-verify.so" &&
                cmp -s "$WORK/omx-label" "$WORK/omx-label-after" ||
                { echo "vendor: verification failed for $omx_path" >&2; exit 1; }
            resize2fs "$WORK/vendor.img" $((blocks + 512)) >/dev/null 2>&1 || { echo "vendor: shrinking failed" >&2; exit 1; }
            truncate -s $(((blocks + 512) * 4096)) "$WORK/vendor.img"
            changed=1
            log "vendor: verified x64 OMX patch and vendor_file label"
        fi
    else
        blocks=$(dumpe2fs -h "$WORK/vendor.img" 2>/dev/null | awk -F: '/^Block count/ {gsub(/ /, "", $2); print $2}')
        truncate -s +64M "$WORK/vendor.img"
        resize2fs "$WORK/vendor.img" >/dev/null 2>&1
        e2fsck -fy -E unshare_blocks "$WORK/vendor.img" >/dev/null 2>&1 || [[ $? -le 1 ]] || { echo "vendor: unsharing blocks failed" >&2; exit 1; }
        vendor_replace "$WORK/vendor.img" /bin/hw/android.hardware.audio.service "$VENDOR_AUDIO"
        debugfs -R "cat /etc/vintf/manifest.xml" "$WORK/vendor.img" 2>/dev/null |
            awk '/<hal / {held = $0; inhal = 1; next}
                 inhal { held = held "\n" $0; if (/<\/hal>/) { inhal = 0; if (held !~ /<name>android\.hardware\.media\.omx<\/name>/) print held }; next }
                 { print }' > "$WORK/manifest.xml"
        grep -q 'android.hardware.media.omx' "$WORK/manifest.xml" && { echo "vendor: omx still in manifest.xml" >&2; exit 1; }
        vendor_replace "$WORK/vendor.img" /etc/vintf/manifest.xml "$WORK/manifest.xml"
        for f in /etc/init/android.hardware.media.omx@1.0-service.rc /etc/init/android.hardware.cas@1.2-service.rc \
                 /etc/vintf/manifest/android.hardware.cas@1.2-service.xml; do
            debugfs -w -R "rm $f" "$WORK/vendor.img" >/dev/null 2>&1
        done
        vendor_enable_arm64_codec2 "$WORK/vendor.img"
        attest_before=$(vendor_attestation_digest "$WORK/vendor.img")
        [[ $attest_before == "$attest_result" ]] || vendor_refresh_attestation "$WORK/vendor.img"
        # Back to the original size plus 2 MB, so that the disk stays as small as Microsoft's.
        resize2fs "$WORK/vendor.img" $((blocks + 512)) >/dev/null 2>&1 || { echo "vendor: shrinking failed" >&2; exit 1; }
        truncate -s $(((blocks + 512) * 4096)) "$WORK/vendor.img"
        changed=1
        log "vendor: 64-bit audio HAL service, no 32-bit omx and cas (arm64)"
    fi
    if [[ -n $changed ]]; then
        e2fsck -fn "$WORK/vendor.img" >/dev/null || { echo "vendor image check failed after cleaning" >&2; exit 1; }
        mkdir -p "$OUT/.vendor"
        qemu-img convert -f raw -O vhdx -o subformat=dynamic "$WORK/vendor.img" "$OUT/.vendor/vendor.vhdx"
        echo "$vendor_key" > "$OUT/.vendor/source"
        VENDOR=$OUT/.vendor/vendor.vhdx
    fi
    rm -f "$WORK/vendor.img"
else
    [[ $ARCH == arm64 ]] && { echo "vendor: qemu-img and debugfs are required for arm64" >&2; exit 1; }
    log "vendor: qemu-img/debugfs missing, vendor image used as unpacked"
fi

# ARM64: 32-bit ARM code is for apps only and off by default; not one service may be 32-bit (#24).
if [[ $ARCH == arm64 ]]; then
    arm32=$(python3 -I "$(dirname "${BASH_SOURCE[0]}")/check-arm32.py" --system "$IMAGES/system.vhdx" \
        --system-ext "$IMAGES/system_ext.vhdx" --product "$IMAGES/product.vhdx" --vendor "$VENDOR")  # set -e stops here
    log "$arm32"
fi

component system disk system.vhdx "$IMAGES/system.vhdx"
component system_ext disk system_ext.vhdx "$IMAGES/system_ext.vhdx"
component product disk product.vhdx "$IMAGES/product.vhdx"
component vendor disk vendor.vhdx "$VENDOR"
component kernel file Tools/kernel "${KERNEL:-$WSA/Tools/kernel}"
component initrd file Tools/initrd.img "$INITRD"
component windows archive . "$WORK/windows.tar"
[[ -f $WORK/metadata.vhdx ]] && component metadata disk metadata.vhdx "$WORK/metadata.vhdx"
[[ -f $WORK/userdata.vhdx ]] && component userdata disk userdata.vhdx "$WORK/userdata.vhdx"
[[ -n $WSAPATCH ]] && component wsapatch file WSAPatch.exe "$WSAPATCH" true

# Optional NoGApps variant: the same release with Google-free system_ext and product disks
# (android/tools/make-nogapps.py: no Google apps, AOSP WebView), listed under "noGapps". The disks
# are made again only when this build's system_ext or product, the WebView or the script changed;
# <out>/.nogapps keeps that key and the disks' digests. They are made on this disk (F:), not in
# WSL's own.
NOGAPPS_JSON=
if [[ -n $NOGAPPS_WEBVIEW ]]; then
    [[ -f $NOGAPPS_WEBVIEW ]] || { echo "missing --nogapps-webview $NOGAPPS_WEBVIEW" >&2; exit 2; }
    tool=$(dirname "${BASH_SOURCE[0]}")/make-nogapps.py
    state=$OUT/.nogapps
    mkdir -p "$state"
    key=$(sha256sum "$IMAGES/system_ext.vhdx" "$IMAGES/product.vhdx" "$NOGAPPS_WEBVIEW" "$tool" | cut -d' ' -f1 | tr '\n' ' ')
    current=
    if [[ $(cat "$state/key" 2>/dev/null) == "$key" && $(wc -l < "$state/digests" 2>/dev/null) == 2 ]]; then
        current=1
        while read -r id size sum packed packedSum; do
            [[ -f $OUT/$id-nogapps.vhdx.zst && $(sha256sum "$OUT/$id-nogapps.vhdx.zst" | cut -d' ' -f1) == "$packedSum" ]] || current=
        done < "$state/digests"
    fi
    if [[ -n $current ]]; then
        log "nogapps: system_ext and product unchanged"
    else
        rm -f "$state/key"
        rm -rf "$state/work"
        python3 -I "$tool" --system-ext "$IMAGES/system_ext.vhdx" --product "$IMAGES/product.vhdx" \
            --webview "$NOGAPPS_WEBVIEW" --out-dir "$state/work"
        : > "$state/digests.new"
        for id in system_ext product; do
            src=$state/work/$id-nogapps.vhdx
            sum=$(sha256sum "$src" | cut -d' ' -f1)
            pack "nogapps $id" "$src" "$sum" "$OUT/$id-nogapps.vhdx.zst"
            echo "$id $(stat -c %s "$src") $sum $(stat -c %s "$OUT/$id-nogapps.vhdx.zst") $(sha256sum "$OUT/$id-nogapps.vhdx.zst" | cut -d' ' -f1)" >> "$state/digests.new"
        done
        rm -rf "$state/work"
        mv -f "$state/digests.new" "$state/digests"
        echo "$key" > "$state/key"
    fi
    # Written anew every time: the release's version and address are this run's.
    entries=()
    while read -r id size sum packed packedSum; do
        log "nogapps $id: $(numfmt --to=iec "$size") -> $(numfmt --to=iec "$packed")"
        entries+=("$(printf '      {\n        "id": "%s",\n        "kind": "disk",\n        "target": "%s.vhdx",\n        "url": "%s",\n        "packedSize": %s,\n        "packedSha256": "%s",\n        "size": %s,\n        "sha256": "%s",\n        "version": "%s"\n      }' \
            "$id" "$id" "$BASE_URL$id-nogapps.vhdx.zst" "$packed" "$packedSum" "$size" "$sum" "$VERSION")")
    done < "$state/digests"
    NOGAPPS_JSON=$(printf '{\n    "components": [\n%s,\n%s\n    ]\n  }' "${entries[0]}" "${entries[1]}")
fi

{
    # "arch" only for arm64: x64 manifests stay as they were (absent means x64).
    # "growsData": fs_mgr grows /data to a bigger disk (android/patches/system/core 0004).
    printf '{\n  "format": 1,\n  "name": "WSA-Next",\n  "version": "%s",\n  "android": "%s",\n  "variant": "%s",%s%s%s\n  "growsData": true,\n  "minWindowsBuild": 22000,\n  "components": [\n' \
        "$VERSION" "$ANDROID" "$VARIANT" "$([[ $ARCH != x64 ]] && printf '\n  "arch": "%s",' "$ARCH")" \
        "$([[ -n $KERNELSU ]] && printf '\n  "kernelsu": { "tag": "%s", "version": %s },' "${KERNELSU% *}" "${KERNELSU#* }")" \
        "$([[ -n ${NOGAPPS_JSON:-} ]] && printf '\n  "noGapps": %s,' "$NOGAPPS_JSON")"
    for i in "${!COMPONENTS[@]}"; do
        printf '%s' "${COMPONENTS[$i]}"
        [[ $i -lt $((${#COMPONENTS[@]} - 1)) ]] && printf ','
        printf '\n'
    done
    printf '  ]\n}\n'
} > "$OUT/manifest.json.new"
mv -f "$OUT/manifest.json.new" "$OUT/manifest.json"
log "manifest.json: release $VERSION, ${#COMPONENTS[@]} components, $(du -ch "$OUT"/*.zst | tail -1 | cut -f1) to download"
