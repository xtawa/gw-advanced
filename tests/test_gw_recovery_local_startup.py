#!/usr/bin/env python3
"""Run a real local powerd under a small Android-init lifecycle model.

This is not Android init itself. For this specific rc subset the model follows
the Android 16 Service::Start/Reap flags. It never executes the Wi-Fi helper
or the recovery UI and uses only temporary mock sysfs and output paths.
"""
import os
from pathlib import Path
import re
import shlex
import signal
import subprocess
import tempfile
import time
import unittest


REPO = Path(__file__).resolve().parents[1]
RC = REPO / "recovery/rootdir/gw_recovery.rc"
LEGACY_LAUNCHER = REPO / "recovery/wifi/gw_wifiadb.sh"
POWERD = REPO / "recovery/power/gw_powerd.sh"


def parse_fragment():
    """Read only the on-boot, service and flag lines in this project fragment."""
    services = {}
    actions = {}
    section = None
    for raw in RC.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        tokens = shlex.split(line)
        if tokens[0] == "on":
            section = ("action", " ".join(tokens[1:]))
            actions.setdefault(section[1], [])
        elif tokens[0] == "service":
            name = tokens[1]
            if name in services:
                raise AssertionError("duplicate service " + name)
            section = ("service", name)
            services[name] = (tokens[2:], set())
        elif section and section[0] == "action":
            actions[section[1]].append(tokens)
        elif section and section[0] == "service":
            services[section[1]][1].add(tokens[0])
    return services, actions


class FixtureInit:
    def __init__(self, directory):
        self.services, self.actions = parse_fragment()
        self.dir = directory
        self.fs = directory / "sys" / "battery"
        self.fs.mkdir(parents=True)
        self.set_capacity(64)
        (self.fs / "temp").write_text("340\n", encoding="ascii")
        self.output = directory / "power.state"
        self.log = directory / "powerd.log"
        self.proc = None
        self.power_spawns = 0
        self.network_spawns = 0
        self.ui_spawns = 0
        self.started = False
        self.needs_restart = False
        self.events = []

    def set_capacity(self, amount):
        (self.fs / "capacity").write_text(f"{amount}\n", encoding="ascii")

    def start(self, name):
        if name == "gw_wifiadb":
            if not self.network_spawns:
                self.network_spawns += 1
                self.events.append(name)
            return
        if name == "gw_ui":
            if not self.ui_spawns:
                self.ui_spawns += 1
                self.events.append(name)
            return
        if name != "gw_powerd":
            raise AssertionError(f"unexpected {name}")
        if self.proc is not None and self.proc.poll() is None:
            return self.proc.pid
        env = {k: v for k, v in os.environ.items() if not k.startswith("GW_")}
        env.update(GW_PSY_ROOT=str(self.fs.parent), GW_POWER_STATE=str(self.output),
                   GW_POWER_LOG=str(self.log), GW_POWER_INTERVAL="1",
                   GW_MODULE_NOTES_ROOT=str(self.dir / "no-device-notes"))
        self.proc = subprocess.Popen(
            [os.environ.get("LOCAL_INIT_TEST_SHELL", "sh"), str(POWERD)],
            env=env, cwd=self.dir, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        self.events.append(name)
        self.started = True
        self.power_spawns += 1
        self.needs_restart = False
        return self.proc.pid

    def default_class_start(self):
        for name, (_, options) in self.services.items():
            if "disabled" not in options:
                self.start(name)

    def boot(self, *, simulate_network_start=True):
        for tokens in self.actions.get("boot", []):
            if tokens[0] != "start":
                continue
            if tokens[1] == "gw_wifiadb" and not simulate_network_start:
                continue
            self.start(tokens[1])

    def wait_state(self, capacity):
        until = time.monotonic() + 6
        while time.monotonic() < until:
            if self.output.exists():
                s = dict(line.split("=", 1) for line in self.output.read_text().splitlines())
                if s.get("CAPACITY") == str(capacity):
                    return s
            if self.proc and self.proc.poll() not in (None, 0):
                raise AssertionError(f"isolated powerd exited: {self.proc.returncode}")
            time.sleep(0.01)
        raise AssertionError("isolated powerd did not publish the expected state")

    def finish_process(self, *, failure):
        # The test-created group never includes a host or target service.
        if self.proc and self.proc.poll() is None:
            os.killpg(self.proc.pid, signal.SIGKILL if failure else signal.SIGTERM)
            self.proc.wait(timeout=3)
        restartable = "oneshot" not in self.services["gw_powerd"][1]
        self.needs_restart = bool(failure and self.started and restartable)

    def restart_action(self):
        """Deliver a restart event; do not simulate the platform retry clock."""
        if self.needs_restart:
            return self.start("gw_powerd")
        return None


class LocalPowerInit(unittest.TestCase):
    def setUp(self):
        td = tempfile.TemporaryDirectory()
        self.addCleanup(td.cleanup)
        self.init = FixtureInit(Path(td.name))
        self.addCleanup(self.init.finish_process, failure=False)

    def test_exact_init_ownership_and_existing_ui(self):
        c = self.init
        power, pflags = c.services["gw_powerd"]
        self.assertEqual(power, ["/system/bin/sh", "/system/bin/gw_powerd.sh"])
        self.assertIn("disabled", pflags)
        self.assertTrue({"oneshot", "critical", "reboot_on_failure"}.isdisjoint(pflags))
        launches = [(event, cmd[1:]) for event, commands in c.actions.items()
                    for cmd in commands if cmd[:2] == ["start", "gw_powerd"]]
        self.assertEqual(launches, [("boot", ["gw_powerd"])])
        commands = [cmd[1] for cmd in c.actions["boot"] if cmd[0] == "start"]
        self.assertEqual(commands, ["gw_powerd", "gw_wifiadb"])
        self.assertTrue({"disabled", "oneshot"} <= c.services["gw_ui"][1])
        content = LEGACY_LAUNCHER.read_text(encoding="utf-8")
        self.assertNotRegex(content, r"(?m)^[^\n#]*ctl\.start\s+gw_powerd\b")
        self.assertEqual(len(re.findall(r"(?m)^[ \t]*setprop ctl\.start gw_ui\b", content)), 1)
        self.assertEqual(len(re.findall(r"(?m)^[ \t]*if ! setprop ctl\.stop recovery;", content)), 1)
        self.assertFalse(any(cmd[:2] in (["start", "gw_ui"], ["stop", "recovery"])
                             for group in c.actions.values() for cmd in group))

    def test_powerd_publishes_without_network_or_display(self):
        self.init.default_class_start()
        self.assertIsNone(self.init.proc)
        self.init.boot(simulate_network_start=False)
        data = self.init.wait_state(64)
        self.assertEqual((data["CAPACITY"], data["TEMP_C"]), ("64", "34.0"))
        self.assertEqual((self.init.power_spawns, self.init.network_spawns, self.init.ui_spawns),
                         (1, 0, 0))

    def test_repeat_requests_do_not_spawn_a_second_producer(self):
        self.init.boot()
        expected = self.init.proc.pid
        self.init.wait_state(64)
        self.init.boot()
        self.assertEqual(self.init.start("gw_powerd"), expected)
        self.assertEqual(self.init.start("gw_powerd"), expected)
        self.assertEqual(self.init.events, ["gw_powerd", "gw_wifiadb"])
        self.assertEqual((self.init.power_spawns, self.init.ui_spawns), (1, 0))

    def test_unexpected_exit_then_one_replacement(self):
        self.init.boot(simulate_network_start=False)
        self.init.wait_state(64)
        first = self.init.proc.pid
        self.init.finish_process(failure=True)
        self.assertIsNotNone(self.init.proc.poll())
        self.assertTrue(self.init.needs_restart)
        self.init.output.unlink()
        self.init.set_capacity(58)
        replacement = self.init.restart_action()
        self.assertNotEqual(replacement, first)
        self.init.wait_state(58)
        self.assertIsNone(self.init.restart_action())
        self.assertEqual(self.init.start("gw_powerd"), replacement)
        self.assertEqual(self.init.power_spawns, 2)

    def test_explicit_stop_does_not_request_restart_and_ui_not_started(self):
        self.init.boot()
        self.init.wait_state(64)
        self.init.finish_process(failure=False)
        self.assertIsNone(self.init.restart_action())
        self.assertIsNotNone(self.init.proc.poll())
        self.assertEqual((self.init.power_spawns, self.init.ui_spawns), (1, 0))


if __name__ == "__main__":
    unittest.main(verbosity=2)
