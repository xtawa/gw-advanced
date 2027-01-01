"""Check the isolated Android 11 lab fstab without touching block devices."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEVICE = ROOT / "twrp/device/samsung/projectx2ul"
TOOL = ROOT / "twrp/tools/configure_dsu_fbe.py"


class DsuFbeTest(unittest.TestCase):
    def test_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp) / "recovery.fstab"
            original = (DEVICE / base.name).read_bytes()
            base.write_bytes(original)
            for fs in ("ext4", "f2fs"):
                subprocess.run([sys.executable, TOOL, tmp, fs], check=True)
                table = (Path(tmp) / "dsu-fbe.fstab").read_text()
                self.assertNotIn("/by-name/userdata", table)
                self.assertNotIn("keydirectory=", table)
                targets = [s.split() for s in table.splitlines() if s.split()[1:2] == ["/data"]]
                self.assertEqual(len(targets), 1)
                row = targets[0]
                self.assertEqual(row[:3], ["/dev/block/mapper/userdata_gsi", "/data", fs])
                self.assertIn("ro", row[3].split(","))
                self.assertNotIn("formattable", row[4])
                self.assertIn("fileencryption=", row[4])
                self.assertEqual(base.read_bytes(), original)

    def test_ambiguous_data(self):
        with tempfile.TemporaryDirectory() as tmp:
            (Path(tmp) / "recovery.fstab").write_text("/dev/a /data ext4\n" * 2)
            r = subprocess.run([sys.executable, TOOL, tmp, "ext4"], capture_output=True)
            self.assertNotEqual(r.returncode, 0)
            self.assertFalse((Path(tmp) / "dsu-fbe.fstab").exists())
