#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
"""Checks the 32-bit part of an ARM64 release before it is packaged (package-release.sh).

The ARM64 images carry 32-bit ARM code for apps, which stays unused unless the user turns it on and the
processor runs it (patches/system/core/0008). A Snapdragon X does not, so nothing there may depend on it:
a service built 32-bit by accident would never start (#24). This looks at the disks as they go out, the
APEX packages in them included, and stops the release when

  - a 32-bit program is in them that is not on the list below, or an init file starts one;
  - they have a 32-bit part, but not everything that keeps it off by default.

Usage: check-arm32.py --system <vhdx> --system-ext <vhdx> --product <vhdx> --vendor <vhdx>
Needs qemu-img and debugfs."""
import argparse, io, os, re, subprocess, sys, tempfile, zipfile

# Started for 32-bit apps, or by the services named below, and by nothing else.
PROGRAMS = {
    "/system/bin/app_process32", "/system/bin/boringssl_self_test32",
    "/system/bin/bootstrap/linker", "/system/bin/bootstrap/linker_asan",
    "/vendor/bin/boringssl_self_test32",
    "/apex/com.android.art/bin/dalvikvm32", "/apex/com.android.art/bin/dex2oat32",
    "/apex/com.android.conscrypt/bin/boringssl_self_test32",
    "/apex/com.android.runtime/bin/crash_dump32", "/apex/com.android.runtime/bin/linker",
}
# Microsoft's, still on the vendor disk without the init files that started them (package-release.sh).
UNUSED = {"/vendor/bin/hw/android.hardware.media.omx@1.0-service", "/vendor/bin/hw/android.hardware.cas@1.2-service"}
# init starts these only with ro.zygote=zygote64_32 or a ro.product.cpu.abilist32 that is not empty.
SERVICES = {"zygote_secondary", "boringssl_self_test32", "boringssl_self_test32_vendor", "boringssl_self_test_apex32"}
# In the product partition's build.prop, for an init without the patch.
PROPERTIES = {"ro.zygote": "zygote64", "ro.product.cpu.abilist": "arm64-v8a", "ro.product.cpu.abilist64": "arm64-v8a",
              "dalvik.vm.dex2oat64.enabled": "true"}


def run(*command):
    return subprocess.run(command, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)


class Images:
    def __init__(self, work):
        self.work, self.trees = work, {}  # "/system" -> folder with that partition's bin, etc, apex

    def dump(self, image, source, target):
        os.makedirs(target, exist_ok=True)
        run("debugfs", "-R", f"rdump {source} {target}", image)  # without root it cannot set owners, and says so

    def partition(self, mount, vhdx, root=""):
        raw = os.path.join(self.work, "raw.img")
        done = run("qemu-img", "convert", "-f", "vhdx", "-O", "raw", vhdx, raw)
        if done.returncode:
            sys.exit(f"check-arm32: {vhdx}: {done.stderr.strip()}")
        tree = self.trees[mount] = os.path.join(self.work, mount.strip("/"))
        for part in ("bin", "xbin", "etc", "apex", "build.prop"):
            self.dump(raw, f"{root}/{part}", tree)
        os.remove(raw)
        if not os.path.isdir(os.path.join(tree, "etc")):
            sys.exit(f"check-arm32: {vhdx} cannot be read")
        packages = os.path.join(tree, "apex")
        for name in sorted(os.listdir(packages)) if os.path.isdir(packages) else ():
            if name.endswith((".apex", ".capex")):
                self.apex(os.path.join(packages, name))

    def apex(self, path):
        package = zipfile.ZipFile(path)
        if "original_apex" in package.namelist():
            package = zipfile.ZipFile(io.BytesIO(package.read("original_apex")))
        name = os.path.basename(path).rsplit(".", 1)[0]
        payload = os.path.join(self.work, "payload.img")
        with open(payload, "wb") as f:
            f.write(package.read("apex_payload.img"))
        tree = self.trees["/apex/" + name] = os.path.join(self.work, "apex", name)
        for part in ("bin", "etc"):
            self.dump(payload, "/" + part, tree)
        os.remove(payload)

    def files(self):
        for mount, tree in self.trees.items():
            for folder, _, names in os.walk(tree):
                for name in names:
                    path = os.path.join(folder, name)
                    if not os.path.islink(path) and not path.endswith((".apex", ".capex")):
                        yield mount + path[len(tree):], path

    def find(self, path, depth=0):
        """The file behind a path as Android sees it, through its links; None when it is not there."""
        for mount in sorted(self.trees, key=len, reverse=True):
            if path.startswith(mount + "/"):
                local = self.trees[mount] + path[len(mount):]
                if os.path.islink(local) and depth < 8:
                    return self.find(os.path.normpath(os.path.join(os.path.dirname(path), os.readlink(local))), depth + 1)
                return local if os.path.isfile(local) else None
        return None


def is32(path):
    with open(path, "rb") as f:
        return f.read(5) == b"\x7fELF\x01"


def properties(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return dict(line.strip().split("=", 1) for line in f if "=" in line and not line.startswith("#"))


def main():
    parser = argparse.ArgumentParser()
    for name in ("system", "system-ext", "product", "vendor"):
        parser.add_argument("--" + name, required=True)
    args = parser.parse_args()
    wrong = []
    with tempfile.TemporaryDirectory() as work:
        images = Images(work)
        images.partition("/system", args.system, "/system")
        images.partition("/system_ext", args.system_ext)
        images.partition("/product", args.product)
        images.partition("/vendor", args.vendor)
        found, services = set(), 0
        for path, local in images.files():
            if is32(local):
                found.add(path)
                if path not in PROGRAMS | UNUSED:
                    wrong.append(f"{path} is 32-bit")
            if not path.endswith("rc") or "/etc/" not in path:
                continue
            with open(local, encoding="utf-8", errors="replace") as f:
                text = f.read().replace("\\\n", " ")
            started = [(m[1], m[2]) for m in re.finditer(r"^\s*service\s+(\S+)\s+(\S+)", text, re.M)]
            services += len(started)
            started += [("exec", m[1]) for m in re.finditer(r"^\s*exec(?:_background)?\s.*?\s--\s+(\S+)", text, re.M)]
            for name, program in started:
                file = images.find(program)
                if file and is32(file) and name not in SERVICES:
                    wrong.append(f"{path}: {name} starts the 32-bit {program}")
        if services < 100:  # an Android has more: the disks were not read
            wrong.append(f"only {services} init services found")
        if images.find("/system/bin/app_process32"):
            init = images.find("/system/bin/init")
            with open(init, "rb") as f:
                code = f.read()
            for text in (b"ro.wsa.arm32", b"/metadata/wsa/arm32.starts"):
                if text not in code:
                    wrong.append(f"/system/bin/init does not have {text.decode()}: patches/system/core/0008 is missing")
            for path in ("/system_ext/etc/init/init.wsa-arm32.rc", "/system/etc/init/hw/init.zygote64.rc",
                         "/system/etc/init/hw/init.zygote64_32.rc", "/vendor/bin/boringssl_self_test32"):
                if not images.find(path):
                    wrong.append(f"{path} is missing")
            product = properties(images.find("/product/etc/build.prop") or images.find("/product/build.prop"))
            for name, value in PROPERTIES.items():
                if product.get(name) != value:
                    wrong.append(f"the product partition has {name}={product.get(name)}, not {value}")
        elif found - UNUSED - {"/vendor/bin/boringssl_self_test32"}:
            wrong.append("32-bit programs, but no 32-bit zygote")
    if wrong:
        sys.exit("check-arm32: not fit for a processor without 32-bit ARM code:\n  " + "\n  ".join(wrong))
    print(f"32-bit ARM: {len(found)} programs, all for apps only; {services} init services, none of them 32-bit by itself")


main()
