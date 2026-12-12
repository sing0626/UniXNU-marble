#!/usr/bin/env python3
"""Add a public-key-only root SSH service to an iOS 18 Apple USB boot candidate."""

import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import plistlib
import re
import shutil
import struct
import subprocess
import sys

from build_ios18_native_metal import pack_addon, sha, unpack_addon

DEVICE = Path(__file__).resolve().parents[1]
AUTHORIZED_KEYS_DIR = "/usr/libexec/marble-ssh-keys"
AUTHORIZED_KEYS_ENTRY = "bin/marble-ssh-keys/authorized_keys"
PAYLOADS = Path("stage/EFI/UniXNU/Payloads")


def run(*args):
    return subprocess.check_output(args, text=True, stderr=subprocess.STDOUT)


def sign_executable(path, identifier):
    run("codesign", "--force", "--sign", "-", "--pagesize", "4096",
        "--digest-algorithm", "sha256", "--identifier", identifier, path)
    run("codesign", "--verify", "--strict", path)
    metadata = run("codesign", "--display", "--verbose=4", path)
    return bytes.fromhex(re.search(r"^CDHash=([a-f0-9]{40})$", metadata, re.M)[1])


def extend_trust_cache(path, hashes):
    original = path.read_bytes()
    count, = struct.unpack_from("<I", original)
    offsets = struct.unpack_from(f"<{count}I", original, 4)
    modules = [original[start:end] for start, end in zip(offsets, (*offsets[1:], len(original)))]
    entries = sorted(set(hashes))
    identifier = hashlib.sha256(b"".join(entries)).digest()[:16]
    module = struct.pack("<I16sI", 2, identifier, len(entries))
    module += b"".join(entry + bytes((2, 0, 0, 0)) for entry in entries)
    if module not in modules:
        modules.append(module)
    cursor = 4 * (len(modules) + 1)
    table = [len(modules)]
    for entry in modules:
        table.append(cursor)
        cursor += len(entry)
    path.write_bytes(struct.pack(f"<{len(table)}I", *table) + b"".join(modules))


def prepare_runtime(args, entries, runtime):
    runtime.mkdir()
    for source, name in ((args.dropbear, "dropbear"), (args.shell, "sh")):
        build = run("xcrun", "vtool", "-show-build", source)
        arch = run("xcrun", "lipo", "-archs", source).strip()
        if arch != "arm64e" or not re.search(r"^\s*platform IOS\s*$", build, re.M):
            raise ValueError(f"Expected iOS arm64e executable: {source}")
        shutil.copyfile(source, runtime / name)
        (runtime / name).chmod(0o755)

    public_key = args.public_key.read_text().strip()
    if "\n" in public_key or not public_key.startswith("ssh-ed25519 "):
        raise ValueError("Provide one Ed25519 public key")
    run("ssh-keygen", "-lf", args.public_key)
    daemon_dir = runtime / "daemons"
    daemon_dir.mkdir()
    label = "org.unixnu.marble.usb-ssh"
    program = "/usr/libexec/marble-dropbear"
    job = {
        "Label": label,
        "ProgramArguments": [program, "-F", "-R", "-p", "127.0.0.1:2222", "-D", AUTHORIZED_KEYS_DIR],
        "UserName": "root",
        "GroupName": "wheel",
        "RunAtLoad": True,
        "KeepAlive": True,
        "ThrottleInterval": 10,
        "ProcessType": "Background",
    }
    (daemon_dir / f"{label}.plist").write_bytes(plistlib.dumps(job))

    component = DEVICE / "ios18/source/scripts/build-boot-runtime.py"
    sys.path.insert(0, str(component.parent))
    spec = importlib.util.spec_from_file_location("marble_boot_runtime", component)
    utility = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(utility)
    base_cache = runtime / "base-launchd.plist"
    base_cache.write_bytes(entries["xpc/launchd.plist"][1])
    cache = runtime / "launchd.plist"
    utility.merge_launchd_cache(base_cache, daemon_dir, cache)
    cache_hash = utility.sign_launchd_cache(cache)["cdhash"]
    hashes = [bytes.fromhex(cache_hash)]
    for name in ("dropbear", "sh"):
        hashes.append(sign_executable(runtime / name, f"org.unixnu.marble.ssh.{name}"))
    additions = {
        "bin/marble-dropbear": (0o755, (runtime / "dropbear").read_bytes()),
        "bin/marble-ssh-shell": (0o755, (runtime / "sh").read_bytes()),
        AUTHORIZED_KEYS_ENTRY: (0o600, f"{public_key}\n".encode()),
        "xpc/launchd.plist": (0o644, cache.read_bytes()),
        "xpc/launchd.plist.sig": (0o644, cache.with_suffix(".plist.sig").read_bytes()),
    }
    return additions, hashes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--dropbear", required=True, type=Path, help="Marble root-only iOS Dropbear executable")
    parser.add_argument("--shell", required=True, type=Path)
    parser.add_argument("--public-key", required=True, type=Path)
    args = parser.parse_args()

    base = args.baseline.resolve()
    out = args.output.resolve()
    manifest = json.loads((base / "temporary-boot.json").read_text())
    if manifest["usb_owner"] != "kernel" or "marble-wifi-service=1" not in manifest["boot_args"].split():
        parser.error("Baseline must use Apple USB and the owner launchd cache")
    payload = base / PAYLOADS / "kernel.macho.gpuaddon"
    if sha(payload) != manifest["gpu_addon_sha256"]:
        parser.error("Baseline addon SHA-256 differs from the boot manifest")
    entries = {name: (mode, data) for name, mode, data in unpack_addon(payload)}
    if any(name in entries for name in (AUTHORIZED_KEYS_ENTRY, "bin/marble-dropbear", "bin/marble-ssh-shell")):
        parser.error("Baseline already contains an SSH runtime")

    out.mkdir(parents=True)
    staging = out / "pack-input"
    (staging / PAYLOADS).mkdir(parents=True)
    for name in ("kernel.macho.adt", "kernel.macho.trustcache"):
        shutil.copyfile(base / PAYLOADS / name, staging / PAYLOADS / name)
    shutil.copyfile(base / PAYLOADS.parent / "unixnu.toml", staging / PAYLOADS.parent / "unixnu.toml")
    (staging / "kernel.macho").symlink_to(base / "kernel.macho")
    additions, hashes = prepare_runtime(args, entries, out / "runtime")
    entries.update(additions)
    addon = staging / PAYLOADS / payload.name
    pack_addon([(name, mode, data) for name, (mode, data) in entries.items()], addon)
    if addon.stat().st_size > 64 * 1024 * 1024:
        raise ValueError("Addon exceeds the 64 MiB firmware limit")
    extend_trust_cache(staging / PAYLOADS / "kernel.macho.trustcache", hashes)
    manifest["gpu_addon_sha256"] = sha(addon)
    (staging / "temporary-boot.json").write_text(json.dumps(manifest, indent=2) + "\n")
    subprocess.run([
        sys.executable, DEVICE / "scripts/pack_ios18_ufs.py",
        "--root", base, "--assets", out, "--images", base / "storage_images.json",
        "--temporary", "--usb-owner", "kernel", "--baseline", staging,
        "--firmware-binaries", base / "firmware-binaries",
    ], check=True)
    (out / "ssh-runtime.json").write_text(json.dumps({
        "baseline": str(base),
        "device_port": 2222,
        "listen": "127.0.0.1",
        "user": "root",
        "public_key": run("ssh-keygen", "-lf", args.public_key).strip(),
        "trust_hashes": [value.hex() for value in hashes],
        "image_sha256": sha(out / "marble_temporary_boot.img"),
    }, indent=2) + "\n")


if __name__ == "__main__":
    main()
