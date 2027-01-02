"""Exercise the actual bridge against deterministic host doubles, never packaged into DEX."""
from pathlib import Path
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
BRIDGE = HERE.parent / "porting/xiaomi-watch-6-cn/cpc_bridge"
FIXTURES = HERE / "lingxi"


class RadioTest(unittest.TestCase):
    def test_lifecycle_and_wizard(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            files = (FIXTURES / "android-stubs.txt").read_text().split("@@ ")[1:]
            for entry in files:
                name, body = entry.split("\n", 1)
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                package = ".".join(Path(name).parent.parts)
                path.write_text(
                    f"package {package};\n"
                    "import android.bluetooth.*; import android.bluetooth.le.*;\n"
                    "import android.content.*; import android.os.*; import java.util.*;\n"
                    + body
                )
            sources = list(root.rglob("*.java")) + list((BRIDGE / "stubs").rglob("*.java"))
            sources += [p for p in (BRIDGE / "src").rglob("*.java")
                        if p.name != "WearNotificationHandler.java"]
            sources.append(FIXTURES / "RadioTest.java")
            subprocess.run([
                "java", "-m", "jdk.compiler/com.sun.tools.javac.Main",
                "-source", "11", "-target", "11", "-proc:none", "-d", tmp, *sources
            ], check=True, timeout=60)
            result = subprocess.run(["java", "-ea", "-cp", tmp, "RadioTest"],
                                    check=True, timeout=20, stdout=subprocess.PIPE, text=True)
            self.assertIn("RADIO PASS", result.stdout)
            self.assertIn("CPC upstream callback delivered", result.stdout)
            self.assertNotIn("AC1234567890", result.stdout)


if __name__ == "__main__":
    unittest.main()
