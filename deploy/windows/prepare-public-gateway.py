import argparse
import hashlib
import io
import os
from pathlib import Path
import re
import urllib.request
import zipfile


RELEASE_URL = (
    "https://github.com/amnezia-vpn/amnezia-client/releases/download/5.1.1.10/"
    "AmneziaVPN_5.1.1.10_android11%2B_arm64-v8a.apk"
)
ARCHIVE_SHA256 = "35a7f15db595db2c4a5adb67a5dfd9f0c5a3a84feb55c53df8feaf57139066a9"
FIELD_SHA256 = {
    "PROD_AGW_PUBLIC_KEY_B64": "18fb3b08bd9d1265914ddf08920c6730c160633554627c5be628478fe300d8a6",
    "SANDBOX_AGW_PUBLIC_KEY_B64": "27a3e044daca20d1c735cb70a7480fafe3eb75ea34dd9b7ce6780528658b0811",
    "PROD_S3_ENDPOINT": "c4d9ea102ddefc471c6bd4586426e270e0e95ad523de207e66d9c0bfda489103",
    "SANDBOX_S3_ENDPOINT": "176e763fbeea9938687cc304f60973709d8cccabbd872e7b639e742b242ca9e2",
    "FALLBACK_S3_ENDPOINT": "629430de5ad01e81a6f7d12623f41448e05668929b1e31884401bc0dfdfa81c5",
}


def public_settings(archive_data):
    if hashlib.sha256(archive_data).hexdigest() != ARCHIVE_SHA256:
        raise ValueError("Official package SHA-256 mismatch")
    with zipfile.ZipFile(io.BytesIO(archive_data)) as archive:
        library = archive.read("lib/arm64-v8a/libAmneziaVPN_arm64-v8a.so")
    candidates = {
        hashlib.sha256(value).hexdigest(): value.decode("ascii")
        for value in re.findall(rb"[\x20-\x7e\r\n]{12,}", library)
    }
    return {name: candidates[digest] for name, digest in FIELD_SHA256.items()}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", type=Path)
    parser.add_argument("--github-env", type=Path, default=os.environ.get("GITHUB_ENV"))
    args = parser.parse_args()
    if args.archive:
        data = args.archive.read_bytes()
    else:
        with urllib.request.urlopen(RELEASE_URL, timeout=120) as response:
            data = response.read()
    settings = public_settings(data)
    if args.github_env:
        with args.github_env.open("a", encoding="utf-8") as output:
            for name, value in settings.items():
                escaped = value.replace("\r", "").replace("\n", r"\n")
                output.write(f"{name}={escaped}\n")
    print("Verified official public gateway parameters:", ", ".join(settings))


if __name__ == "__main__":
    main()
