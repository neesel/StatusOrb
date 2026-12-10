"""Create a signed StatusOrb GitHub Release bundle. Run in the ESP-IDF environment."""

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding, rsa

ROOT = Path(__file__).resolve().parents[1]
PUBLIC = ROOT / "android/app/src/main/res/raw/firmware_release_public.der"
HARDWARE = "waveshare-esp32s3-touch-amoled-1.32"


def keygen(path):
    path = path.expanduser().resolve()
    if path.is_relative_to(ROOT):
        raise ValueError("The private key must be outside the repository")
    if path.exists() or PUBLIC.exists():
        raise ValueError("Refusing to overwrite an existing signing key or trust anchor")
    key = rsa.generate_private_key(public_exponent=65537, key_size=3072)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as output:
        os.chmod(path, 0o600)
        output.write(key.private_bytes(
            serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
            serialization.NoEncryption(),
        ))
    PUBLIC.parent.mkdir(parents=True, exist_ok=True)
    PUBLIC.write_bytes(key.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo,
    ))
    print("Signing key created outside the repository; public trust anchor created for Android.")


def bundle(path, output):
    key = serialization.load_pem_private_key(path.expanduser().read_bytes(), password=None)
    if not isinstance(key, rsa.RSAPrivateKey) or key.key_size != 3072:
        raise ValueError("Expected an RSA-3072 signing key")
    public = key.public_key().public_bytes(
        serialization.Encoding.DER, serialization.PublicFormat.SubjectPublicKeyInfo,
    )
    if public != PUBLIC.read_bytes():
        raise ValueError("Signing key does not match Android's pinned trust anchor")
    build = ROOT / "firmware/build"
    config = json.loads((build / "config/sdkconfig.json").read_text())
    if not all(config.get(option) for option in (
        "SECURE_SIGNED_APPS_NO_SECURE_BOOT", "SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT",
        "BOOTLOADER_APP_ROLLBACK_ENABLE",
    )) or config.get("SECURE_BOOT"):
        raise ValueError("Build must enable signed OTA and rollback, without hardware Secure Boot")
    image = (build / "statusorb.bin").read_bytes()
    version = (ROOT / "firmware/version.txt").read_text().strip()
    android = (ROOT / "android/app/build.gradle.kts").read_text()
    app_version = re.search(r'versionName\s*=\s*"([^"]+)"', android)
    if not app_version or app_version.group(1) != version:
        raise ValueError("Android versionName must match the firmware release")
    if image[48:80].split(b"\0")[0].decode() != version:
        raise ValueError("Rebuild firmware: embedded version does not match version.txt")
    if image[80:112].split(b"\0")[0] != b"statusorb":
        raise ValueError("Unexpected firmware project")
    output.mkdir(parents=True, exist_ok=True)
    name = f"statusorb-{version}.bin"
    subprocess.run([
        sys.executable, "-m", "espsecure", "sign_data", "--version", "2",
        "--keyfile", str(path.expanduser()), "--output", str(output / name),
        str(build / "statusorb.bin"),
    ], check=True)
    signed = (output / name).read_bytes()
    manifest = json.dumps({
        "schema": 1, "hardware": HARDWARE, "version": version, "app_version": version,
        "image_size": len(signed), "sha256": hashlib.sha256(signed).hexdigest(),
        "firmware_asset": name,
    }, separators=(",", ":"), sort_keys=True).encode()
    (output / "firmware.json").write_bytes(manifest)
    (output / "firmware.sig").write_bytes(key.sign(manifest, padding.PKCS1v15(), hashes.SHA256()))
    shutil.copyfile(build / "bootloader/bootloader.bin", output / "bootloader.bin")
    shutil.copyfile(build / "partition_table/partition-table.bin", output / "partition-table.bin")
    print(f"StatusOrb-mini release {version}: upload {name}, firmware.json and firmware.sig.")
    print("The bootloader and partition table are for the initial USB installation only.")

def verify(output):
    manifest = (output / "firmware.json").read_bytes()
    public = serialization.load_der_public_key(PUBLIC.read_bytes())
    public.verify((output / "firmware.sig").read_bytes(), manifest, padding.PKCS1v15(), hashes.SHA256())
    meta = json.loads(manifest)
    version = (ROOT / "firmware/version.txt").read_text().strip()
    if meta["schema"] != 1 or meta["hardware"] != HARDWARE or meta["version"] != version or meta["app_version"] != version:
        raise ValueError("Bundle version or hardware does not match this checkout")
    if meta["firmware_asset"] != f"statusorb-{version}.bin":
        raise ValueError("Unexpected firmware asset")
    image = output / meta["firmware_asset"]
    data = image.read_bytes()
    if len(data) != meta["image_size"] or hashlib.sha256(data).hexdigest() != meta["sha256"]:
        raise ValueError("Firmware bytes do not match signed manifest")
    if data[48:80].split(b"\0")[0].decode() != version or data[80:112].split(b"\0")[0] != b"statusorb":
        raise ValueError("Embedded firmware identity does not match signed manifest")
    for bundled, source in (
        ("bootloader.bin", ROOT / "firmware/build/bootloader/bootloader.bin"),
        ("partition-table.bin", ROOT / "firmware/build/partition_table/partition-table.bin"),
    ):
        if (output / bundled).read_bytes() != source.read_bytes():
            raise ValueError("USB bootloader/partition files must match the trusted local build")
    with tempfile.TemporaryDirectory(prefix="statusorb-public-") as directory:
        pem = Path(directory) / "public.pem"
        pem.write_bytes(public.public_bytes(serialization.Encoding.PEM, serialization.PublicFormat.SubjectPublicKeyInfo))
        subprocess.run([sys.executable, "-m", "espsecure", "verify_signature", "--version", "2",
                        "--keyfile", str(pem), str(image)], check=True)
    print("Signed bundle verified against the pinned public key.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    generate = sub.add_parser("keygen")
    generate.add_argument("--key", type=Path, required=True)
    release = sub.add_parser("bundle")
    release.add_argument("--key", type=Path, required=True)
    release.add_argument("--output", type=Path, required=True)
    check = sub.add_parser("verify")
    check.add_argument("--bundle", type=Path, required=True)
    args = parser.parse_args()
    if args.command == "keygen":
        keygen(args.key)
    elif args.command == "bundle":
        bundle(args.key, args.output)
    else:
        verify(args.bundle)


if __name__ == "__main__":
    main()
