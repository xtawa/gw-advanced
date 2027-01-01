"""Stage an exact, unmodified Android 11-compatible AOSP ARM WebView."""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from urllib.request import urlopen

from stage_nfc_card import tool

URL = ("https://android.googlesource.com/platform/external/chromium-webview/"
       "+/refs/heads/main/128.0.6613.88/arm/webview.apk?format=TEXT")
SHA256 = "19a2cdf16d451ee1a3dea8e5d5b369dc85e7bbc616701d6a41a51e851cfd37c4"
SIZE = 86760206


def valid(path):
    if not path.is_file() or path.stat().st_size != SIZE:
        return False
    digest = hashlib.sha256()
    with path.open("rb") as src:
        for chunk in iter(lambda: src.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest() == SHA256


def stage(out, source):
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as tmp:
        apk = Path(tmp) / "webview.apk"
        if source or valid(out):
            shutil.copyfile(source or out, apk)
        else:
            with urlopen(URL, timeout=120) as src, apk.open("wb") as dest:
                encoded = ((SIZE + 2) // 3) * 4
                while encoded:
                    block = src.read(min(encoded, 1024 * 1024))
                    if not block:
                        raise ValueError("Truncated WebView download")
                    dest.write(base64.b64decode(block, validate=True))
                    encoded -= len(block)
        if not valid(apk):
            raise ValueError("AOSP ARM WebView SHA-256 mismatch")
        subprocess.run([tool("apksigner"), "verify", "--min-sdk-version", "30",
                        "--max-sdk-version", "30", str(apk)], check=True)
        subprocess.run([tool("zipalign"), "-c", "-p", "4", str(apk)], check=True)
        apk.replace(out)
        print(f"[PASS] com.android.webview 128.0.6613.88 sha256={SHA256}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    stage(parser.parse_args().out, os.environ.get("X3_WEBVIEW_APK"))
