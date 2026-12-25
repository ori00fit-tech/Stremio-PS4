#!/usr/bin/env python3
"""Extract PkgTool.Core from the official OpenOrbis Docker image (no Docker needed).

PkgTool.Core is a .NET Core 3 program that only works with OpenSSL 1.1, which
current distributions no longer ship, so the image's copy is extracted as well.

Usage: fetch-pkgtool.py <output-dir>
"""
import hashlib
import io
import json
import os
import sys
import tarfile
import urllib.request

REPO = "openorbisofficial/toolchain"
# Layers of v0.5.1 and the files we take from each. The digests pin the content.
LAYERS = {
    "sha256:56bc59a87724e2d0fa174ebbefed38d62ba576ce59c76db7fdf4cfdf05ed59b5":
        ["PkgTool.Core"],
    "sha256:c736d675317cee1a31ee832142fd5adbe8a4f93341f31b703e1cb07346f5fa79":
        ["libssl.so.1.1", "libcrypto.so.1.1"],
}


class DropAuthOnRedirect(urllib.request.HTTPRedirectHandler):
    """The registry redirects blobs to a CDN that must not receive our token."""

    def redirect_request(self, *args):
        request = super().redirect_request(*args)
        if request is not None:
            request.headers.pop("Authorization", None)
        return request


def fetch_layer(opener, token, digest, wanted, out_dir):
    request = urllib.request.Request(
        f"https://registry-1.docker.io/v2/{REPO}/blobs/{digest}",
        headers={"Authorization": f"Bearer {token}"})
    data = opener.open(request).read()
    if "sha256:" + hashlib.sha256(data).hexdigest() != digest:
        sys.exit("layer checksum mismatch")
    missing = set(wanted)
    with tarfile.open(fileobj=io.BytesIO(data)) as tar:
        for member in tar:
            name = os.path.basename(member.name)
            if name in missing and member.isfile():
                path = os.path.join(out_dir, name)
                with open(path, "wb") as f:
                    f.write(tar.extractfile(member).read())
                os.chmod(path, 0o755)
                missing.remove(name)
                if not missing:
                    return
    sys.exit(f"not found in the layer: {sorted(missing)}")


def main():
    out_dir = sys.argv[1]
    auth = ("https://auth.docker.io/token?service=registry.docker.io"
            f"&scope=repository:{REPO}:pull")
    token = json.load(urllib.request.urlopen(auth))["token"]
    opener = urllib.request.build_opener(DropAuthOnRedirect)
    for digest, wanted in LAYERS.items():
        fetch_layer(opener, token, digest, wanted, out_dir)


if __name__ == "__main__":
    main()
