"""Package the FSR 4.1 bridge with AMD's signed FSR SDK 2.4.0 Vulkan loader and upscaler.

Only the bridge, AMD's two DLLs (checked against the fetched SDK manifest: the pinned commit's
git blobs) and the SDK license are copied; package.json records each file's SHA-256. --check-only
verifies a packaged folder (the release scripts do).
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil

SDK_REPO = "GPUOpen-LibrariesAndSDKs/FidelityFX-SDK"
SDK_COMMIT = "7539ae8b6568ad29ed78a753404351daf3b5cca7"  # FSR SDK v2.4.0, 2026-10-28
AMD_DLLS = {  # packaged name: path in the SDK, SHA-256 of the v2.4.0 file
    "amd_fidelityfx_loader_vk.dll": (
        "Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll",
        "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9"),
    "amd_fidelityfx_upscaler_vk.dll": (
        "Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll",
        "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7"),
}
FILES = {"vr_fsr41_stereo.dll", "LICENSE-bridge.txt", "LICENSE-AMD-FSR-SDK.md", *AMD_DLLS}
ROOT = Path(__file__).resolve().parents[2]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(folder):
    if folder.is_symlink():
        raise ValueError("Redirected FSR 4.1 package")
    manifest = json.loads((folder / "package.json").read_text())
    if manifest.get("provider") != "FSR 4.1" or manifest.get("sdk_commit") != SDK_COMMIT:
        raise ValueError("Unexpected FSR 4.1 provenance")
    if set(manifest["files"]) != FILES:
        raise ValueError("Unexpected FSR 4.1 package file list")
    for name, expected in manifest["files"].items():
        path = folder / name
        if path.is_symlink() or not path.is_file() or digest(path) != expected:
            raise ValueError("Missing or changed FSR 4.1 package file: " + name)
    for name, (_, prefix) in AMD_DLLS.items():  # prefix: the full SHA-256
        if manifest["files"][name] != prefix:
            raise ValueError("Not AMD's FSR SDK 2.4.0 file: " + name)
    dll = (folder / "vr_fsr41_stereo.dll").read_bytes()
    exports = (b"VrFsr4GetStereoApi", b"VrFsr41GetStatus", b"VrFsr41PrepareViews")
    if not dll.startswith(b"MZ") or any(name not in dll for name in exports):
        raise ValueError("FSR 4.1 bridge exports missing")
    return manifest


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--bridge", type=Path)
    parser.add_argument("--destination", type=Path)
    parser.add_argument("--check-only", type=Path)
    args = parser.parse_args()
    if args.check_only:
        verify(args.check_only)
        print("FSR 4.1 package verified:", args.check_only)
        return
    if not args.sdk or not args.bridge or not args.destination:
        parser.error("--sdk, --bridge and --destination are required")
    sdk = args.sdk.resolve()
    fetched = json.loads((sdk / "manifest.json").read_text())
    if fetched.get("repository") != SDK_REPO or fetched.get("commit") != SDK_COMMIT:
        raise ValueError("Use the pinned FSR SDK 2.4.0 fetch")
    by_path = {f["path"]: f for f in fetched["files"]}
    dest = args.destination
    if dest.exists():
        raise ValueError("Use a fresh package destination")
    dest.mkdir(parents=True)
    for name, (path, prefix) in AMD_DLLS.items():
        source = sdk / path
        sha = digest(source)
        if by_path.get(path, {}).get("sha256") != sha or sha != prefix:
            raise ValueError("AMD file differs from the pinned SDK: " + path)
        shutil.copy2(source, dest / name)
    license_text = (sdk / "docs/license.md").read_text(encoding="utf-8")
    # The signed DLLs are in the license's permissive (MIT-style) section.
    for name in AMD_DLLS:
        if f"Kits\\FidelityFX\\signedbin\\{name}" not in license_text:
            raise ValueError("SDK license no longer lists " + name)
    shutil.copy2(sdk / "docs/license.md", dest / "LICENSE-AMD-FSR-SDK.md")
    shutil.copy2(args.bridge, dest / "vr_fsr41_stereo.dll")
    shutil.copy2(ROOT / "LICENSE", dest / "LICENSE-bridge.txt")
    manifest = {
        "schema": 1,
        "provider": "FSR 4.1",
        "upscaler": "AMD FSR Upscaling 4.1.2",
        "sdk_repository": SDK_REPO,
        "sdk_commit": SDK_COMMIT,
        "files": {p.name: digest(p) for p in sorted(dest.iterdir())},
    }
    (dest / "package.json").write_text(json.dumps(manifest, indent=2) + "\n")
    verify(dest)
    print("FSR 4.1 package:", dest)


if __name__ == "__main__":
    main()
