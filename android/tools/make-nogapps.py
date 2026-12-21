#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Derive the NoGApps system_ext and product VHDX images from the Google Play build's images.
# Removes Google's apps, overlays, permissions, sysconfig and the GSF/Feedback/registration packages
# (WsaTalkBack, the screen reader Microsoft ships in WSA, stays),
# installs AOSP's prebuilt WebView (com.android.webview, with 64-bit and 32-bit libs), and keeps
# product/etc/build.prop's ndk_translation settings on x64 so ARM64 apps still run.
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

SYSTEM_EXT_REMOVE = [
    "/priv-app/GoogleServicesFramework",
    "/priv-app/GoogleFeedback",
    "/app/WsaNextRegistration",
    "/etc/permissions/privapp-permissions-google-system-ext.xml",
    "/etc/default-permissions/default-permissions-wsa-next-registration.xml",
]

PRODUCT_REMOVE = [
    # Google apps (Play-updated x64 names and emulator ARM64 names)
    "/app/Chrome",
    "/app/ChromePlay",
    "/app/GoogleCalendarSyncAdapter",
    "/app/GoogleContactsSyncAdapter",
    "/app/PrebuiltExchange3Google",
    "/app/PrebuiltGmail",
    "/app/PrebuiltGmailPlay",
    "/app/TrichromeLibrary",
    "/app/Velvet",
    "/app/WebViewGoogle",
    "/app/WebViewGooglePlay",
    "/app/YouTube",
    "/app/YouTubePlay",
    # Google priv-apps
    "/priv-app/AndroidAutoStub",
    "/priv-app/FamilyLinkParentalControls",
    "/priv-app/GmsCore",
    "/priv-app/GmsCorePlay",
    "/priv-app/GooglePartnerSetup",
    "/priv-app/GooglePartnerSetupPlay",
    "/priv-app/Phonesky",
    "/priv-app/PhoneskyPlay",
    "/priv-app/Velvet",
    "/priv-app/VelvetPlay",
    # Google overlays (removing WsaGoogleWebViewOverlay restores AOSP com.android.webview)
    "/overlay/GmsOverlay.apk",
    "/overlay/GmsSettingsOverlay.apk",
    "/overlay/GmsSettingsProviderOverlay.apk",
    "/overlay/GmsSetupWizardOverlay.apk",
    "/overlay/WsaGoogleServicesOverlay.apk",
    "/overlay/WsaGoogleWebViewOverlay.apk",
    # Google native libs
    "/lib/libjni_latinimegoogle.so",
    "/lib64/libjni_latinimegoogle.so",
    # Google default permissions, privapp permissions, sysconfig
    "/etc/default-permissions/default-permissions-google.xml",
    "/etc/default-permissions/default-permissions-mtg.xml",
    "/etc/default-permissions/default-permissions-wsa-next-gms.xml",
    "/etc/permissions/com.google.android.dialer.support.xml",
    "/etc/permissions/privapp-permissions-google-apps.xml",
    "/etc/permissions/privapp-permissions-google-product.xml",
    "/etc/permissions/privapp-permissions-mtg.xml",
    "/etc/permissions/privapp-permissions-wsa-next-play-product.xml",
    "/etc/sysconfig/d2d_cable_migration_feature.xml",
    "/etc/sysconfig/google-hiddenapi-package-allowlist.xml",
    "/etc/sysconfig/google.xml",
    "/etc/sysconfig/google_build.xml",
    "/etc/sysconfig/sysconfig_contextual_search.xml",
]


def run(cmd: list[str], *, check: bool = True, input_text: str | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(cmd, input=input_text, text=True, capture_output=True, check=check)


def log(msg: str) -> None:
    print(f"[nogapps] {msg}", file=sys.stderr, flush=True)


def entry_kind(img: Path, path: str) -> str | None:
    """Return 'dir', 'file', 'link', or None if missing."""
    r = run(["debugfs", "-R", f"stat {path}", str(img)], check=False)
    if "Inode:" not in r.stdout:
        return None
    m = re.search(r"Type:\s*(\S+)", r.stdout)
    if not m:
        return None
    t = m.group(1)
    if t == "directory":
        return "dir"
    if t == "symlink":
        return "link"
    return "file"


def collect_rm_cmds(img: Path, path: str, out: list[str]) -> None:
    kind = entry_kind(img, path)
    if kind is None:
        return
    if kind != "dir":
        out.append(f"rm {path}")
        return
    r = run(["debugfs", "-R", f"ls -p {path}", str(img)], check=False)
    for line in r.stdout.splitlines():
        if not line.startswith("/"):
            continue
        parts = line.split("/")
        if len(parts) < 6:
            continue
        name = parts[5]
        if name in ("", ".", ".."):
            continue
        child = f"{path.rstrip('/')}/{name}"
        collect_rm_cmds(img, child, out)
    out.append(f"rmdir {path}")


def get_selinux_label(img: Path, path: str) -> bytes | None:
    with tempfile.NamedTemporaryFile(delete=False) as tf:
        tmp = tf.name
    try:
        r = run(["debugfs", "-R", f"ea_get -f {tmp} {path} security.selinux", str(img)], check=False)
        if r.returncode != 0 or not os.path.exists(tmp) or os.path.getsize(tmp) == 0:
            return None
        return Path(tmp).read_bytes()
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def grow_and_unshare(img: Path, extra_mb: int) -> int:
    """Grow raw ext4 image and unshare deduped blocks; return original block size."""
    r = run(["dumpe2fs", "-h", str(img)])
    m_bs = re.search(r"^Block size:\s*(\d+)", r.stdout, re.M)
    if not m_bs:
        raise RuntimeError(f"cannot read block size of {img}")
    bs = int(m_bs.group(1))
    if extra_mb > 0:
        with img.open("ab") as f:
            f.truncate(img.stat().st_size + extra_mb * 1024 * 1024)
        run(["resize2fs", str(img)])
    chk = run(["e2fsck", "-fy", "-E", "unshare_blocks", str(img)], check=False)
    if chk.returncode > 1:
        raise RuntimeError(f"e2fsck unshare_blocks failed ({chk.returncode}): {chk.stdout} {chk.stderr}")
    return bs


def shrink_image(img: Path, bs: int, headroom_mb: int = 8) -> None:
    chk = run(["e2fsck", "-fy", str(img)], check=False)
    if chk.returncode > 1:
        raise RuntimeError(f"e2fsck pre-shrink failed ({chk.returncode}): {chk.stdout} {chk.stderr}")
    # Query minimum block count from resize2fs -P
    p = run(["resize2fs", "-P", str(img)])
    m = re.search(r":\s*(\d+)", p.stdout)
    if not m:
        raise RuntimeError(f"cannot read minimum size from resize2fs -P: {p.stdout}")
    min_blocks = int(m.group(1))
    target_blocks = min_blocks + (headroom_mb * 1024 * 1024) // bs
    run(["resize2fs", str(img), str(target_blocks)])
    with img.open("r+b") as f:
        f.truncate(target_blocks * bs)
    # resize2fs -P leaves free blocks (on ARM64 product 287.7 MB of them) that still hold the
    # removed Google APKs. Discarding them punches holes into the raw file, which qemu-img then
    # leaves out of the dynamic VHDX and zstd packs to nothing.
    disc = run(["e2fsck", "-fy", "-E", "discard", str(img)], check=False)
    if disc.returncode > 1:
        raise RuntimeError(f"e2fsck discard failed ({disc.returncode}): {disc.stdout} {disc.stderr}")
    chk2 = run(["e2fsck", "-fn", str(img)], check=False)
    if chk2.returncode != 0:
        raise RuntimeError(f"e2fsck -fn failed after shrink: {chk2.stdout} {chk2.stderr}")


def convert_to_vhdx(raw: Path, vhdx: Path) -> None:
    tmp = vhdx.with_suffix(".vhdx.new")
    if tmp.exists():
        tmp.unlink()
    run(["qemu-img", "convert", "-f", "raw", "-O", "vhdx", "-o", "subformat=dynamic", str(raw), str(tmp)])
    tmp.replace(vhdx)


def build_system_ext(src_vhdx: Path, out_vhdx: Path, work: Path) -> None:
    img = work / "system_ext-nogapps.img"
    run(["qemu-img", "convert", "-f", "vhdx", "-O", "raw", str(src_vhdx), str(img)])
    bs = grow_and_unshare(img, extra_mb=16)

    cmds: list[str] = []
    removed = 0
    for path in SYSTEM_EXT_REMOVE:
        before = len(cmds)
        collect_rm_cmds(img, path, cmds)
        if len(cmds) > before:
            removed += 1
    if cmds:
        run(["debugfs", "-w", "-f", "-", str(img)], input_text="\n".join(cmds) + "\n")

    # Sanity check: none of the removed Google packages remain
    for path in SYSTEM_EXT_REMOVE:
        if entry_kind(img, path) is not None:
            raise RuntimeError(f"system_ext still contains {path}")

    shrink_image(img, bs, headroom_mb=4)
    convert_to_vhdx(img, out_vhdx)
    img.unlink()
    log(f"system_ext-nogapps.vhdx: removed {removed} entries -> {out_vhdx.stat().st_size // (1024 * 1024)}M")


def update_product_build_prop(img: Path, work: Path) -> None:
    r = run(["debugfs", "-R", "cat /etc/build.prop", str(img)])
    if not r.stdout.strip():
        raise RuntimeError("cannot read product /etc/build.prop")
    label = get_selinux_label(img, "/etc/build.prop")
    if not label:
        raise RuntimeError("cannot read SELinux label of product /etc/build.prop")
    label_path = work / "build_prop.label"
    label_path.write_bytes(label)

    stat_r = run(["debugfs", "-R", "stat /etc/build.prop", str(img)])
    m_mode = re.search(r"Mode:\s*0*([0-7]+)", stat_r.stdout)
    mode = m_mode.group(1) if m_mode else "600"

    lines = []
    for line in r.stdout.splitlines():
        if line.startswith("ro.product.product.model="):
            lines.append("ro.product.product.model=Android 15 for WSA")
        elif line.startswith("ro.product.product.name="):
            lines.append(line.replace("_gapps", "_nogapps"))
        elif line.startswith("ro.product.build.fingerprint="):
            lines.append(line.replace("_gapps", "_nogapps"))
        else:
            lines.append(line)
    prop_path = work / "product-build.prop"
    prop_path.write_text("\n".join(lines) + "\n", encoding="utf-8")

    cmds = [
        "rm /etc/build.prop",
        f"write {prop_path} /etc/build.prop",
        f"sif /etc/build.prop mode 0100{mode}",
        "sif /etc/build.prop uid 0",
        "sif /etc/build.prop gid 0",
        f"ea_set -f {label_path} /etc/build.prop security.selinux",
    ]
    run(["debugfs", "-w", "-f", "-", str(img)], input_text="\n".join(cmds) + "\n")


def install_aosp_webview(img: Path, webview_apk: Path, work: Path) -> None:
    if not webview_apk.is_file():
        raise RuntimeError(f"missing webview APK: {webview_apk}")
    # Grab SELinux label from an existing /app/<dir> and APK so it matches the image exactly.
    dir_label = get_selinux_label(img, "/app/Gallery2") or b"u:object_r:system_file:s0\x00"
    file_label = get_selinux_label(img, "/app/Gallery2/Gallery2.apk") or b"u:object_r:system_file:s0\x00"
    dlab = work / "wv_dir.label"
    flab = work / "wv_file.label"
    dlab.write_bytes(dir_label)
    flab.write_bytes(file_label)

    # Remove existing /app/webview if present, then write fresh dir + APK.
    rm_cmds: list[str] = []
    collect_rm_cmds(img, "/app/webview", rm_cmds)
    if rm_cmds:
        run(["debugfs", "-w", "-f", "-", str(img)], input_text="\n".join(rm_cmds) + "\n")

    cmds = [
        "mkdir /app/webview",
        "sif /app/webview mode 040755",
        "sif /app/webview uid 0",
        "sif /app/webview gid 0",
        f"ea_set -f {dlab} /app/webview security.selinux",
        f"write {webview_apk} /app/webview/webview.apk",
        "sif /app/webview/webview.apk mode 0100644",
        "sif /app/webview/webview.apk uid 0",
        "sif /app/webview/webview.apk gid 0",
        f"ea_set -f {flab} /app/webview/webview.apk security.selinux",
    ]
    run(["debugfs", "-w", "-f", "-", str(img)], input_text="\n".join(cmds) + "\n")

    if entry_kind(img, "/app/webview/webview.apk") != "file":
        raise RuntimeError("failed to write /app/webview/webview.apk")
    verify = run(["debugfs", "-R", "stat /app/webview/webview.apk", str(img)])
    m_size = re.search(r"Size:\s*(\d+)", verify.stdout)
    expected = webview_apk.stat().st_size
    if not m_size or int(m_size.group(1)) != expected:
        raise RuntimeError(f"webview.apk size mismatch in image: {m_size.group(1) if m_size else '?'} != {expected}")


def build_product(src_vhdx: Path, out_vhdx: Path, webview_apk: Path, work: Path) -> None:
    img = work / "product-nogapps.img"
    run(["qemu-img", "convert", "-f", "vhdx", "-O", "raw", str(src_vhdx), str(img)])
    # Extra room to write webview.apk (up to 250 MB) before removing Google apps / shrinking.
    bs = grow_and_unshare(img, extra_mb=320)

    cmds: list[str] = []
    removed = 0
    for path in PRODUCT_REMOVE:
        before = len(cmds)
        collect_rm_cmds(img, path, cmds)
        if len(cmds) > before:
            removed += 1
    if cmds:
        run(["debugfs", "-w", "-f", "-", str(img)], input_text="\n".join(cmds) + "\n")

    for path in PRODUCT_REMOVE:
        if entry_kind(img, path) is not None:
            raise RuntimeError(f"product still contains {path}")

    update_product_build_prop(img, work)
    install_aosp_webview(img, webview_apk, work)

    # Check no stray Google APK directories remain in /app or /priv-app
    for folder in ("/app", "/priv-app", "/overlay"):
        ls = run(["debugfs", "-R", f"ls -p {folder}", str(img)])
        for line in ls.stdout.splitlines():
            parts = line.split("/")
            if len(parts) >= 6:
                name = parts[5]
                if re.search(r"google|gms|gsf|phonesky|vending|velvet|chrome|youtube|gmail|familylink|androidauto|trichrome", name, re.I):
                    raise RuntimeError(f"unexpected Google entry left in product {folder}/{name}")

    shrink_image(img, bs, headroom_mb=8)
    convert_to_vhdx(img, out_vhdx)
    img.unlink()
    log(f"product-nogapps.vhdx: removed {removed} entries + added AOSP webview -> {out_vhdx.stat().st_size // (1024 * 1024)}M")


def main() -> int:
    ap = argparse.ArgumentParser(description="Build NoGApps system_ext and product VHDX images.")
    ap.add_argument("--system-ext", type=Path, required=True)
    ap.add_argument("--product", type=Path, required=True)
    ap.add_argument("--webview", type=Path, required=True)
    ap.add_argument("--out-dir", type=Path, required=True)
    args = ap.parse_args()

    for tool in ("qemu-img", "debugfs", "dumpe2fs", "resize2fs", "e2fsck"):
        if not shutil.which(tool):
            print(f"{tool} is required", file=sys.stderr)
            return 1

    args.out_dir.mkdir(parents=True, exist_ok=True)
    # The raw images (gigabytes) next to the output, on the build disk: not in WSL's own disk.
    with tempfile.TemporaryDirectory(prefix="wsa-nogapps-", dir=args.out_dir) as td:
        work = Path(td)
        build_system_ext(args.system_ext, args.out_dir / "system_ext-nogapps.vhdx", work)
        build_product(args.product, args.out_dir / "product-nogapps.vhdx", args.webview, work)
    return 0


if __name__ == "__main__":
    sys.exit(main())
