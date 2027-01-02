"""Host checks for the conditional Lingxi bootclasspath patch."""
from pathlib import Path
import runpy
import unittest

PATCH = runpy.run_path(str(Path(__file__).resolve().parents[1] /
                           "porting/xiaomi-watch-6-cn/framework/patch_cpc_mac.py"))["patch"]
SAMPLE = """.method public static get(Ljava/lang/String;)Ljava/lang/String;
    .registers 1

    invoke-static {p0}, Landroid/os/CpcProperties;->native_get(Ljava/lang/String;)Ljava/lang/String;
    move-result-object p0
    return-object p0
.end method
"""


class CpcMacTest(unittest.TestCase):
    def test_one_and_two_arguments(self):
        second = SAMPLE.replace("get(Ljava/lang/String;)", "get(Ljava/lang/String;Ljava/lang/String;)", 1)
        old = SAMPLE + second.replace(".registers 1", ".registers 2")
        new = PATCH(old)
        self.assertIn(".registers 3", new)
        self.assertIn(".registers 4", new)
        self.assertEqual(new.count("    :gw_stock_cpc"), 2)
        self.assertEqual(new.count("->native_get"), 2)
        self.assertEqual(new.count('"ro.factory.mac_bt"'), 2)
        self.assertIn("com.xiaomi.miwear.setupwizard", new)
        self.assertIn("com.xiaomi.miwear.services", new)
        self.assertEqual(PATCH(new), new)

    def test_no_unknown_signatures(self):
        for body in (SAMPLE.replace(" static ", " "), SAMPLE.replace(" get(", " getInt("),
                     SAMPLE.replace("p0", "v0"), SAMPLE.replace(".registers 1", ".registers 17")):
            self.assertEqual(PATCH(body), body)


if __name__ == "__main__":
    unittest.main()
