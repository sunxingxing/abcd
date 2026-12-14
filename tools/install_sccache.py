# Copyright 2026 sunxingxing
# SPDX-License-Identifier: Apache-2.0

"""Install only the digest-pinned compiler launcher on the GitHub runner."""
import hashlib
import io
import platform
from pathlib import Path
import subprocess
import tarfile
import zipfile

VERSION = "v0.21.0"
# SHA-256 from https://github.com/mozilla/sccache/releases/tag/v0.21.0
ASSETS = {
    ("Linux", "x86_64"): ("x86_64-unknown-linux-musl", "178e37c0b0d48f8f95f72b6ea9e1f2c1327be93822dc98de36d25c851dc65c80"),
    ("Linux", "aarch64"): ("aarch64-unknown-linux-musl", "3665b29aa28a6bf40eb13cbc559a0597822d3cf6c868015de1dacd8372266918"),
    ("Windows", "amd64"): ("x86_64-pc-windows-msvc", "1a2b19e68170ce500784a9d252c2a63eeca37fe5649bccb6a6bc681072241a34"),
}
ASSETS[("Darwin", "arm64")] = (
    "aarch64-apple-darwin", "64d017986906adbec6cadbae46d3c43ede9ce9a330c5a79fc4f00aaa80abecb1"
)


def main():
    system = platform.system()
    host, digest = ASSETS[system, platform.machine().lower()]
    stem = f"sccache-{VERSION}-{host}"
    windows = system == "Windows"
    archive = stem + (".zip" if windows else ".tar.gz")
    url = f"https://github.com/mozilla/sccache/releases/download/{VERSION}/{archive}"
    data = subprocess.check_output(["curl", "-fsSL", "--retry", "3", url])
    if hashlib.sha256(data).hexdigest() != digest:
        raise SystemExit(f"Unexpected SHA-256 for {archive}")
    target = Path(".ci-tools") / ("sccache.exe" if windows else "sccache")
    target.parent.mkdir(exist_ok=True)
    member = f"{stem}/{target.name}"
    if windows:
        with zipfile.ZipFile(io.BytesIO(data)) as release:
            target.write_bytes(release.read(member))
    else:
        with tarfile.open(fileobj=io.BytesIO(data)) as release:
            target.write_bytes(release.extractfile(member).read())
        target.chmod(0o755)
    subprocess.run([target.resolve(), "--version"], check=True)


if __name__ == "__main__":
    main()
