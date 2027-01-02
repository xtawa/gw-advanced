"""Guarded Lingxi CPC address read fallback for the DSU boot class path."""
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

TARGET = "android/os/CpcProperties.smali"
SIGNATURE = re.compile(
    r"(?m)^\.method (?P<flags>[^\n(]+) get\(Ljava/lang/String;(?P<extra>Ljava/lang/String;)?\)"
    r"Ljava/lang/String;\n    \.(?P<kind>registers|locals) (?P<n>\d+)$"
)
# Keep the original getter in place for all unrelated callers and properties.
# p0/p1 remain aliases to the original parameter registers.
GUARD = """
    const-string v0, "ro.factory.mac_bt"
    invoke-virtual {v0, p0}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v0
    if-eqz v0, :gw_stock_cpc
    invoke-static {}, Landroid/app/ActivityThread;->currentPackageName()Ljava/lang/String;
    move-result-object v0
    const-string v1, "com.xiaomi.miwear.setupwizard"
    invoke-virtual {v1, v0}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v1
    if-nez v1, :gw_read_mac
    const-string v1, "com.xiaomi.miwear.services"
    invoke-virtual {v1, v0}, Ljava/lang/String;->equals(Ljava/lang/Object;)Z
    move-result v1
    if-eqz v1, :gw_stock_cpc
    :gw_read_mac
    const-string v0, "mcu.ro.factory.mac_bt"
    invoke-static {v0}, Landroid/os/SystemProperties;->get(Ljava/lang/String;)Ljava/lang/String;
    move-result-object v0
    const-string v1, "(?i)([0-9a-f]{2}:){5}[0-9a-f]{2}"
    invoke-virtual {v0, v1}, Ljava/lang/String;->matches(Ljava/lang/String;)Z
    move-result v1
    if-eqz v1, :gw_stock_cpc
    const-string v1, "(?i)(02:00:00:00:00:00|00:00:00:00:00:00|ff:ff:ff:ff:ff:ff)"
    invoke-virtual {v0, v1}, Ljava/lang/String;->matches(Ljava/lang/String;)Z
    move-result v1
    if-nez v1, :gw_stock_cpc
    return-object v0
    :gw_stock_cpc
"""


def patch(text):
    if ":gw_stock_cpc" in text:
        return text
    for match in reversed(list(SIGNATURE.finditer(text))):
        flags = match["flags"].split()
        if "static" not in flags or "native" in flags or "abstract" in flags:
            continue
        params = 2 if match["extra"] else 1
        n = int(match["n"])
        count = n if match["kind"] == "locals" else n - params
        if count < 0 or count + params > 16:
            continue
        end = text.index("\n.end method", match.end())
        body = text[match.end():end]
        # Skip annotations and parameter metadata. Never inject inside a try or payload.
        first = re.search(r"(?m)^    (?:[a-z]|:)", body)
        if not first or not re.search(r"\bp0\b", body):
            continue
        if count < 2 and any(re.search(rf"\bv{i}\b", body) for i in range(count, count + params)):
            continue
        pos = match.end() + first.start()
        text = (text[:match.start("n")] + str(n + max(0, 2 - count))
                + text[match.end():pos] + GUARD + text[pos:])
    return text


def main(src, out, tools):
    # Only stage a replacement when the known class and getter are present.
    out.unlink(missing_ok=True)
    if not src.is_file():
        print("[WARN] No cpc-extension.jar, retaining stock CPC reads")
        return
    with tempfile.TemporaryDirectory() as work, zipfile.ZipFile(src) as jar:
        root = Path(work)
        if any(re.match(r"META-INF/.*\.(RSA|EC|DSA|SF)$", n, re.I) for n in jar.namelist()):
            print("[WARN] Signed CPC jar, retaining stock CPC reads")
            return
        for name in jar.namelist():
            if not re.fullmatch(r"classes\d*\.dex", name):
                continue
            dex = root / name
            data = jar.read(name)
            if b"Landroid/os/CpcProperties;" not in data:
                continue
            dex.write_bytes(data)
            dis = root / (name + ".dis")
            subprocess.run(["java", "-jar", tools / "baksmali.jar", "d", "-a", "34",
                            "-o", dis, dex], check=True)
            target = dis / TARGET
            if not target.is_file():
                continue
            original = target.read_text()
            changed = patch(original)
            if changed == original:
                continue
            target.write_text(changed)
            rebuilt = root / "new.dex"
            subprocess.run(["java", "-jar", tools / "smali.jar", "a", "-a", "34",
                            "-o", rebuilt, dis], check=True)
            subprocess.run(["/opt/android-sdk/build-tools/35.0.0/dexdump", "-f", rebuilt],
                           stdout=subprocess.DEVNULL, check=True)
            with zipfile.ZipFile(root / "new.jar", "w") as dst:
                for info in jar.infolist():
                    dst.writestr(info, rebuilt.read_bytes() if info.filename == name else jar.read(info))
            align = "/opt/android-sdk/build-tools/35.0.0/zipalign"
            subprocess.run([align, "-f", "4", root / "new.jar", out], check=True)
            subprocess.run([align, "-c", "4", out], check=True)
            print("[CPC] Patched MAC getter overloads:", changed.count("    :gw_stock_cpc"))
            return
    print("[WARN] CPC getter not matched, retaining stock CPC reads")


if __name__ == "__main__":
    main(*map(Path, sys.argv[1:]))
