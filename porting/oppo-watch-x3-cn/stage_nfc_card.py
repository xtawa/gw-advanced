"""Stage the ordinary NFC卡模拟 APK without modifying it or checking it into git."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from urllib.request import Request, urlopen

PACKAGE = "com.yuanwofei.cardemulator"
PAGE = "https://sj.qq.com/appdetail/" + PACKAGE


# Tencent NFC卡模拟 9.2.0 (versionCode 920). Pin the exact APK, including
# offline copies, before passing any of its contents to the Android tools.
URL = "https://imtt.dd.qq.com/16891/apk/13CCE36E3BC2ADD8B8EC42569A463743.apk"
SHA256 = "5d6c75d9c8b64b2ded49fbe8976276c6088c4eb8e7bda424e8a742a24afb748d"


def download(path):
    with urlopen(Request(URL, headers={"Referer": PAGE}), timeout=45) as response:
        data = response.read(2472419 + 1)
        if len(data) != 2472419:
            raise ValueError("Unexpected APK size")
        path.write_bytes(data)


def tool(name):
    if shutil.which(name):
        return shutil.which(name)
    roots = [os.environ.get(k) for k in ("ANDROID_SDK_ROOT", "ANDROID_HOME")] + ["/opt/android-sdk"]
    for root in filter(None, roots):
        for path in sorted(Path(root).glob("build-tools/*/" + name), reverse=True):
            if os.access(path, os.X_OK):
                return str(path)
    raise ValueError("Android SDK build-tools missing " + name)


def check_badging(info):
    if not re.search(r"^package: name='" + re.escape(PACKAGE) + "'", info, re.M):
        raise ValueError("Wrong NFC app package")
    sdk = re.search(r"^(?:sdkVersion|minSdkVersion):'([^']+)'", info, re.M)
    if not sdk or int(sdk[1]) > 30:
        raise ValueError("APK needs a different Android version")
    abi = re.search(r"^native-code:(.*)$", info, re.M)
    if abi and "'armeabi-v7a'" not in abi[1] and "'armeabi'" not in abi[1]:
        raise ValueError("APK lacks 32-bit ARM support")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("out", type=Path)
    parser.add_argument("--source")
    args = parser.parse_args()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.out.parent) as tmp:
        apk = Path(tmp) / "app.apk"
        if args.source:
            shutil.copyfile(args.source, apk)
        else:
            download(apk)
        digest = hashlib.sha256(apk.read_bytes()).hexdigest()
        if digest != SHA256:
            raise ValueError("NFC卡模拟 9.2.0 SHA-256 mismatch")
        subprocess.run([tool("apksigner"), "verify", "--min-sdk-version", "30",
                        "--max-sdk-version", "30", "--print-certs", str(apk)], check=True)
        check_badging(subprocess.check_output([tool("aapt2"), "dump", "badging", str(apk)], text=True))
        apk.replace(args.out)
        print(f"[PASS] {PACKAGE} sha256={digest}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError, subprocess.CalledProcessError) as exc:
        raise SystemExit(f"NFC staging failed ({exc}). Supply --nfc-card-apk with the pinned Tencent APK.")
