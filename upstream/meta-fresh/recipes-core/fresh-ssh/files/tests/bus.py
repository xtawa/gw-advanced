# SPDX-License-Identifier: GPL-2.0-or-later
# Run by system.sh in its container
import os, pathlib, pwd, shutil, subprocess, sys, time
import dbus

NAME, PATH = "org.asteroidos.Ssh1", "/org/asteroidos/Ssh"
KEYS = pathlib.Path("/tmp/keys")
SERVICE = pathlib.Path("/cache/wifi-adb/authorized_keys")
PASSWORD = "Correct-horse:9 $x"
passed = 0


def ok(condition, what):
    global passed
    assert condition, what
    passed += 1


def sh(*command, input=None, user=None, check=False):
    if user:
        command = ("setpriv", f"--reuid={user}", f"--regid={user}", "--init-groups", *command)
    return subprocess.run(command, input=input, capture_output=True, text=True, check=check)


def iface():
    return dbus.Interface(dbus.SystemBus().get_object(NAME, PATH), NAME)


def get(prop):
    return dbus.SystemBus().get_object(NAME, PATH).Get(NAME, prop, dbus_interface="org.freedesktop.DBus.Properties")


def error(call, *args):
    try:
        call(*args)
    except dbus.DBusException as e:
        return e.get_dbus_name().rsplit(".", 1)[1]
    return None


def call(user, method, *args):
    signature = {"SetEnabled": "b", "SetPasswordLogin": "b", "SetPassword": "s", "RemovePassword": "", "AddKey": "sss", "RemoveKey": "ss"}[method]
    return sh("busctl", "--system", "call", NAME, PATH, NAME, method, *([signature] if signature else []), *args, user=user)


OPTIONS = ["-n", "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null", "-o", "LogLevel=ERROR", "-o", "ConnectTimeout=5"]


def ssh(user, key=None, password=None):
    if password is not None:
        r = sh("sshpass", "-p", password, "ssh", *OPTIONS, "-o", "PubkeyAuthentication=no", "-o", "NumberOfPasswordPrompts=1", f"{user}@127.0.0.1", "id -un")
    elif key:
        r = sh("ssh", *OPTIONS, "-o", "BatchMode=yes", "-o", "IdentitiesOnly=yes", "-i", str(KEYS / key), f"{user}@127.0.0.1", "id -un")
    else:
        r = sh("ssh", *OPTIONS, "-o", "BatchMode=yes", "-o", "PreferredAuthentications=none", f"{user}@127.0.0.1", "id -un")
    return r.stdout.strip() == user


def pub(name):
    return (KEYS / f"{name}.pub").read_text()


def shadow():
    return next(l for l in pathlib.Path("/etc/shadow").read_text().splitlines() if l.startswith("ceres:")).split(":")


def apply():
    return sh("/usr/libexec/fresh-ssh", "apply")


sh("sh", "tests/make-keys.sh", str(KEYS), check=True)
SERVICE.write_text("# mine\n" + 'command="id -un" ' + pub("rsa3072") + pub("ca"))
ok(apply().returncode == 0, "apply")
ssh_keys = iface()

# What sshd has read, for both users
config = sh("sshd", "-T", "-C", "user=root,host=h,addr=10.1.2.3,laddr=10.1.2.4,lport=22,rdomain=").stdout
for line in ("usepam yes", "passwordauthentication no", "permitemptypasswords no", "kbdinteractiveauthentication no",
             "permitrootlogin prohibit-password", "authorizedkeyscommand /bin/true", "authorizedkeysfile /run/fresh/ssh/%u"):
    ok(line in config.replace("without-password", "prohibit-password"), line)

# The start
ok(get("Enabled") and not get("PasswordLogin") and not get("PasswordSet") and get("Sessions") == 0, "the start")
ok(str(get("HostKey")) == sh("ssh-keygen", "-l", "-f", "/etc/ssh/ssh_host_ed25519_key.pub").stdout.split()[1], "host key")
keys = get("Keys")
ok(len(keys) == 2 and all(k[0] == "root" and k[4] for k in keys) and str(keys[0][2]) == "ssh-rsa 3072", "keys of the service")
ok(ssh("root", "ca") and not ssh("root", "ed25519") and not ssh("ceres", "ca") and not ssh("ceres"), "logins at the start")

# Who may
ok(call("other", "SetEnabled", "false").returncode != 0 and get("Enabled"), "another user")
ok(sh("busctl", "--system", "get-property", NAME, PATH, NAME, "Keys", user="other").returncode != 0, "another user reads")
ok(call("ceres", "SetPasswordLogin", "false").returncode == 0, "ceres")
ok(call(None, "SetPasswordLogin", "false").returncode == 0, "root")
# Also without the file of the bus
conf = pathlib.Path("/usr/share/dbus-1/system.d/org.asteroidos.Ssh1.conf")
text = conf.read_text()
conf.write_text(text.replace('<policy user="ceres">', '<policy context="default"><allow send_destination="org.asteroidos.Ssh1"/></policy><policy user="ceres">'))
sh("systemctl", "reload", "dbus", check=True)
time.sleep(1)
for method, *args in (("SetEnabled", "false"), ("SetPasswordLogin", "true"), ("SetPassword", PASSWORD), ("RemovePassword",),
                      ("AddKey", "root", pub("ed25519"), "x"), ("AddKey", "root", "junk", "x")):
    r = call("other", method, *args)
    ok(r.returncode != 0 and "ccess denied" in r.stderr, f"{method}: {r.stderr}")
conf.write_text(text)
sh("systemctl", "reload", "dbus", check=True)
ok(sh("journalctl", "-b", "-u", "fresh-ssh", "--no-pager").stdout.count("refused: ") == 6, "by the service")
ok(get("Enabled") and not get("PasswordLogin") and shadow()[1] == "" and len(get("Keys")) == 2, "nothing of it was done")

# Keys
for account in ("root", "ceres"):
    ok(str(ssh_keys.AddKey(account, pub("ed25519"), "")) == (KEYS / "ed25519.fp").read_text().strip(), "add")
    ok(ssh(account, "ed25519"), f"{account} with the key")
    ok(error(ssh_keys.AddKey, account, pub("ed25519"), "again") == "Exists", "again")
ok(error(ssh_keys.AddKey, "root", pub("ca"), "") == "Exists", "a key of the service")
ok([str(k[3]) for k in get("Keys")] == ["me@here", "me@here", "me@here", "me@here"], "names")
ed = pub("ed25519").strip()
for what, line, want in (("options", 'command="id" ' + pub("ecdsa256"), "BadKey"), ("two lines", pub("ecdsa256") + pub("ecdsa384"), "BadKey"),
                         ("rsa 2048", pub("rsa2048"), "WeakKey"), ("certificate", pub("cert-cert"), "WeakKey"),
                         ("private", (KEYS / "ed25519").read_text(), "PrivateKey"), ("nothing", "", "BadKey"),
                         ("1025 bytes", pub("ecdsa256").strip() + "x" * 1025, "BadKey"), ("no key", "ssh-ed25519 AAAA", "BadKey")):
    ok(error(ssh_keys.AddKey, "root", line, "") == want, what)
for account in ("daemon", "", "../root", "root/../x", "other"):
    ok(error(ssh_keys.AddKey, account, pub("ecdsa256"), "") == "NotFound", account)
    ok(error(ssh_keys.RemoveKey, account, "SHA256:x") == "NotFound", account)
ssh_keys.AddKey("root", pub("ecdsa256"), "zażółć\n\x1b[1m ssh-rsa AAAA")
ok(str(get("Keys")[3][3]) == "zażółć[1m ssh-rsa AAAA", "name")
ok(pathlib.Path("/run/fresh/ssh/root").read_text().count("ecdsa-sha2-nistp256") == 1 and ssh("root", "ecdsa256"), "one line")
fp = lambda n: (KEYS / f"{n}.fp").read_text().strip()
ok(error(ssh_keys.RemoveKey, "root", fp("ca")) == "Fixed" and error(ssh_keys.RemoveKey, "root", "SHA256:none") == "NotFound", "remove")
ssh_keys.RemoveKey("root", fp("ecdsa256"))
ok(not ssh("root", "ecdsa256") and ssh("root", "ed25519") and ssh("root", "ca"), "removed")
ssh_keys.RemoveKey("root", fp("ed25519"))
ok(not ssh("root", "ed25519") and ssh("ceres", "ed25519"), "only there")
# The account of a computer, when there is one. Its keys are as good as those of root, and nobody's else.
published = pathlib.Path("/run/fresh/ssh/watchman")
ok(list(get("Accounts")) == ["root", "ceres"], "accounts")
ok(error(ssh_keys.AddKey, "watchman", pub("ecdsa256"), "") == "NotFound" and error(ssh_keys.RemoveKey, "watchman", "SHA256:x") == "NotFound", "no such user")
ok(apply().returncode == 0 and not published.exists(), "nothing for it")
shell = pathlib.Path("/usr/libexec/watch-bridge")
sh("useradd", "-r", "-M", "-d", "/var/lib/watchman", "-p", "*", "-s", str(shell), "watchman", check=True)
ok(list(get("Accounts")) == ["root", "ceres"] and error(ssh_keys.AddKey, "watchman", pub("ecdsa256"), "") == "NotFound", "without the bridge")
shell.symlink_to("/bin/sh")
pathlib.Path("/var/lib/watchman").mkdir()
ok(list(get("Accounts")) == ["root", "ceres", "watchman"], "accounts")
ok(apply().returncode == 0 and published.read_text() == "", "no keys")
before = {a: pathlib.Path("/run/fresh/ssh", a).read_text() for a in ("root", "ceres")}
ok(error(ssh_keys.AddKey, "watchman", 'command="id" ' + pub("ecdsa256"), "") == "BadKey", "options")
ssh_keys.AddKey("watchman", pub("ecdsa256"), "bluefin")
ok(published.read_text().split()[:1] == ["ecdsa-sha2-nistp256"] and os.stat(published).st_mode & 0o777 == 0o644 and os.stat(published).st_uid == 0, "its key")
ok({a: pathlib.Path("/run/fresh/ssh", a).read_text() for a in before} == before, "of nobody else")
ok([tuple(map(str, k[:2])) for k in get("Keys") if k[0] == "watchman"] == [("watchman", fp("ecdsa256"))], "listed")
ok(not ssh("root", "ecdsa256") and not ssh("ceres", "ecdsa256") and not ssh("watchman", "ecdsa256"), "not in AllowUsers")
extra = pathlib.Path("/etc/ssh/sshd_config.d/50-x.conf")
extra.write_text("Match User watchman\n    AllowUsers watchman\n    ForceCommand id -un\nMatch all\n")
ok(ssh("watchman", "ecdsa256") and not ssh("watchman", "ca") and not ssh("watchman", "ed25519"), "with that of watch-bridge")
extra.unlink()
published.unlink()
ok(apply().returncode == 0 and "ecdsa" in published.read_text(), "after a restart")
ssh_keys.RemoveKey("watchman", fp("ecdsa256"))
ok(published.read_text() == "", "removed")
ssh_keys.AddKey("watchman", pub("ecdsa256"), "")
shell.unlink()
ok(list(get("Accounts")) == ["root", "ceres"] and not [k for k in get("Keys") if k[0] == "watchman"], "the bridge is gone")
ok(apply().returncode == 0 and not published.exists(), "and what was published")
shell.symlink_to("/bin/sh")
ok(apply().returncode == 0 and "ecdsa" in published.read_text(), "it is there again")
sh("userdel", "watchman", check=True)
shell.unlink()
ok(list(get("Accounts")) == ["root", "ceres"] and not [k for k in get("Keys") if k[0] == "watchman"], "the user is gone")
ok(apply().returncode == 0 and not published.exists(), "and what was published")
pathlib.Path("/cache/asteroid/ssh/keys.watchman").unlink()
# Keys a program puts somewhere else do nothing
for home, user in (("/root", "root"), ("/home/ceres", "ceres")):
    d = pathlib.Path(home, ".ssh")
    d.mkdir(mode=0o700, exist_ok=True)
    (d / "authorized_keys").write_text(pub("ecdsa521"))
    os.chown(d, pwd.getpwnam(user).pw_uid, -1)
    ok(not ssh(user, "ecdsa521"), "authorized_keys of " + user)
# A list that cannot be read is not written over
keep = pathlib.Path("/cache/asteroid/ssh/keys.ceres")
before = keep.read_text()
keep.rename("/cache/asteroid/ssh/x")
keep.symlink_to("x")
ok(error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), "") == "Failed" and keep.is_symlink(), "a link in the way")
keep.unlink()
pathlib.Path("/cache/asteroid/ssh/x").rename(keep)
ok(keep.read_text() == before and keep.stat().st_mode & 0o777 == 0o600, "as before")
# Keys of the service that cannot be read do not take those that are published
good = pathlib.Path("/run/fresh/ssh/root").read_text()
text = SERVICE.read_text()
SERVICE.rename("/cache/wifi-adb/x")
SERVICE.symlink_to("x")
ok(error(ssh_keys.AddKey, "root", pub("ecdsa384"), "") == "Failed" and apply().returncode == 1, "a link")
ok(pathlib.Path("/run/fresh/ssh/root").read_text() == good and ssh("root", "ca"), "the published ones stay")
SERVICE.unlink()
SERVICE.write_text("x" * 300000)
ok(apply().returncode == 1 and pathlib.Path("/run/fresh/ssh/root").read_text() == good, "too long")
SERVICE.write_bytes(b"a\0b\n" + text.encode())
ok(apply().returncode == 0 and ssh("root", "ca"), "a NUL in it")
SERVICE.write_text(text)
pathlib.Path("/cache/wifi-adb/x").unlink()
ok(apply().returncode == 0 and pathlib.Path("/run/fresh/ssh/root").read_text() == good, "as it was")
# /cache can be somebody else's: nothing outside is touched through it
shutil.move("/cache/asteroid", "/cache/real")
for target in ("/etc", "/home/ceres"):
    modes = os.stat(target).st_mode
    os.symlink(target, "/cache/asteroid")
    ok(error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), "") == "Failed" and not pathlib.Path(target, "ssh/keys.ceres").exists()
       and os.stat(target).st_mode == modes, target)
    os.unlink("/cache/asteroid")
error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), "")
ok(pathlib.Path("/cache/asteroid/ssh/keys.ceres").exists(), "made when it is missing")
shutil.rmtree("/cache/asteroid")
os.mkdir("/cache/asteroid")
os.chown("/cache/asteroid", pwd.getpwnam("ceres").pw_uid, -1)
ok(error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), "") == "Failed" and not os.listdir("/cache/asteroid"), "a directory of the user")
os.rmdir("/cache/asteroid")
shutil.move("/cache/real", "/cache/asteroid")
os.chown("/cache", pwd.getpwnam("ceres").pw_uid, -1)
race = subprocess.Popen([sys.executable, "-c", """if 1:
    import ctypes, os
    libc = ctypes.CDLL(None)
    os.symlink("/etc", "/cache/link")
    while True:
        libc.renameat2(-100, b"/cache/link", -100, b"/cache/asteroid", 2)
    """], user="ceres")
time.sleep(0.3)
results = set()
for i in range(60):
    results.add(error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), ""))
    error(ssh_keys.RemoveKey, "ceres", (KEYS / "ecdsa384.fp").read_text().strip())
race.kill()
race.wait()
ok({None, "Failed"} <= results, f"it was in the way and not: {results}")
ok(os.stat("/etc").st_mode & 0o7777 == 0o755 and not pathlib.Path("/etc/ssh/keys.ceres").exists() and not pathlib.Path("/etc/ssh/keys.ceres.new").exists(), "a race for it")
if os.path.islink("/cache/asteroid"):
    os.unlink("/cache/asteroid")
    os.rename("/cache/link", "/cache/asteroid")
else:
    os.unlink("/cache/link")
os.chown("/cache", 0, -1)
error(ssh_keys.RemoveKey, "ceres", (KEYS / "ecdsa384.fp").read_text().strip())
# At most 32
for i in range(40):
    sh("ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", f"/tmp/n{i}")
results = [error(ssh_keys.AddKey, "ceres", pathlib.Path(f"/tmp/n{i}.pub").read_text(), "n" * 200) for i in range(40)]
ok(results == [None] * 31 + ["Full"] * 9, f"32 keys: {results}")
ok(apply().returncode == 0 and ssh("ceres", "ed25519") and sh("ssh", *OPTIONS, "-o", "BatchMode=yes", "-i", "/tmp/n30", "ceres@127.0.0.1", "true").returncode == 0, "all of them")
for i in range(31):
    ssh_keys.RemoveKey("ceres", sh("ssh-keygen", "-l", "-f", f"/tmp/n{i}.pub").stdout.split()[1])

# Passwords
ok(not ssh("ceres", password="") and not ssh("ceres", password="x"), "off and empty")
ssh_keys.SetPasswordLogin(True)
ok(get("PasswordLogin") and ssh("ceres") and ssh("ceres", password="whatever"), "on and empty: as upstream")
ok(not ssh("root") and not ssh("root", password="") and ssh("root", "ca") and ssh("ceres", "ed25519"), "root by keys only")
for bad in ("", "short", "x" * 65, "with\nline", " leading-blank", "trailing-blank ", "zażółć gęślą", "tab\tinside", "a:b\x7fccccc"):
    ok(error(ssh_keys.SetPassword, bad) == "BadPassword" and shadow()[1] == "", repr(bad))
sh("sh", "-c", "date -s 1970-01-02", check=False)
ssh_keys.SetPassword(PASSWORD)
ok(shadow()[1].startswith("$6$") and shadow()[2] == "" and get("PasswordSet") and get("PasswordLogin"), f"set: {shadow()[2:]}")
st = os.stat("/etc/shadow")
ok(st.st_uid == 0 and not st.st_mode & 0o037, "mode of the shadow file")
ok("PermitEmptyPasswords" not in pathlib.Path("/run/fresh/sshd/password.conf").read_text(), "no empty ones")
ok(ssh("ceres", password=PASSWORD) and not ssh("ceres", password="wrong") and not ssh("ceres", password="") and not ssh("ceres"), "with the password")
ok(not ssh("root", password=PASSWORD) and ssh("root", "ca") and ssh("ceres", "ed25519"), "keys go on")
ok(sh("sudo", "-k", "id", "-u", user="ceres", input="").stdout.strip() != "0", "sudo asks")
ok(sh("sudo", "-S", "-k", "id", "-u", user="ceres", input=PASSWORD + "\n").stdout.strip() == "0", "sudo with it")
ok(sh("su", "ceres", "-c", "id -un").stdout.strip() == "ceres", "su of root")
ssh_keys.SetPasswordLogin(False)
ok(not ssh("ceres", password=PASSWORD) and ssh("ceres", "ed25519"), "off")
ssh_keys.SetPasswordLogin(True)
ssh_keys.SetPassword("Another-one9")
ok(ssh("ceres", password="Another-one9") and not ssh("ceres", password=PASSWORD), "changed")
# A password that goes another way closes the door, with no call in between
sh("usermod", "-p", "", "ceres", check=True)
ok(not ssh("ceres") and not ssh("ceres", password="x"), "emptied by somebody else")
ok(apply().returncode == 0 and not pathlib.Path("/var/lib/fresh-ssh/password").exists(), "and after a restart it is off")
ssh_keys.SetPassword(PASSWORD)
ssh_keys.SetPasswordLogin(True)
ssh_keys.RemovePassword()
ok(shadow()[1] == "" and not get("PasswordLogin") and not get("PasswordSet") and not ssh("ceres"), "removed: login goes off")
ssh_keys.RemovePassword()
# Nothing of it is written anywhere
for p in (PASSWORD, "Another-one9"):
    ok(p not in sh("journalctl", "-b", "--no-pager", "-o", "export").stdout, "journal")
    ok(sh("grep", "-rlaF", p, "/var/lib", "/run/fresh", "/cache", "/etc").stdout == "", "files")

# The switch
session = subprocess.Popen(["ssh", *OPTIONS[1:], "-o", "BatchMode=yes", "-i", str(KEYS / "ed25519"), "ceres@127.0.0.1", "echo up; sleep 300"], stdout=subprocess.PIPE, stdin=subprocess.DEVNULL)
ok(session.stdout.readline() == b"up\n" and get("Sessions") == 1, "a session")
ssh_keys.SetEnabled(False)
ok(session.wait(10) != 0, "ends")
time.sleep(1)
ok(not get("Enabled") and get("Sessions") == 0, "off")
r = sh("ssh", *OPTIONS, "-o", "BatchMode=yes", "root@127.0.0.1")
ok("refused" in r.stderr, r.stderr)
sh("systemctl", "start", "sshd.socket")
sh("systemctl", "enable", "-q", "sshd.socket")
sh("systemctl", "restart", "sshd.socket")
ok(sh("systemctl", "is-active", "sshd.socket").stdout.strip() == "inactive", "an update does not open it")
ok(apply().returncode == 0 and not get("Enabled"), "stays")
ssh_keys.SetEnabled(False)
pathlib.Path("/cache/wifi-adb/ssh-on").touch()
ok(apply().returncode == 0 and get("Enabled") and not pathlib.Path("/cache/wifi-adb/ssh-on").exists(), "the way back")
ssh_keys.SetEnabled(True)
ok(ssh("root", "ca"), "on")
ssh_keys.SetEnabled(True)
ok(sh("systemctl", "is-active", "sshd.socket").stdout.strip() == "active", "still")
# A state that cannot be written: the keys are there all the same, and the way back works
ssh_keys.SetEnabled(False)
sh("systemctl", "stop", "fresh-ssh")
sh("mount", "--bind", "/var/lib/fresh-ssh", "/var/lib/fresh-ssh", check=True)
sh("mount", "-o", "remount,bind,ro", "/var/lib/fresh-ssh", check=True)
shutil.rmtree("/run/fresh/ssh")
pathlib.Path("/cache/wifi-adb/ssh-on").touch()
apply()
ok(pathlib.Path("/run/fresh/ssh/root").exists() and pathlib.Path("/run/fresh/ssh/ceres").exists() and pathlib.Path("/run/fresh/ssh-rescue").exists(), "read-only")
sh("systemctl", "start", "sshd.socket")
ok(ssh("root", "ca"), "in by the rescue")
# Off says that it will not last, and is off
ssh_keys = iface()
ok(error(ssh_keys.SetEnabled, False) == "Failed" and sh("systemctl", "is-active", "sshd.socket").stdout.strip() == "inactive", "off, not kept")
ssh_keys.SetEnabled(True)
sh("systemctl", "stop", "fresh-ssh")
sh("umount", "/var/lib/fresh-ssh", check=True)
ssh_keys = iface()
ok(get("Enabled"), "on")
ssh_keys.SetEnabled(False)
ok(not pathlib.Path("/run/fresh/ssh-rescue").exists() and sh("systemctl", "is-active", "sshd.socket").stdout.strip() == "inactive", "off again")
ssh_keys.SetEnabled(True)
# What everybody hears has no values
listener = subprocess.Popen([sys.executable, "-c", """if 1:
    import dbus, dbus.mainloop.glib
    from gi.repository import GLib
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    dbus.SystemBus().add_signal_receiver(lambda *a: print(a, flush=True), "PropertiesChanged", path="/org/asteroidos/Ssh")
    print("ready", flush=True)
    GLib.timeout_add(3000, GLib.MainLoop().quit)
    loop = GLib.MainLoop()
    GLib.timeout_add(3000, loop.quit)
    loop.run()
    """], user="other", stdout=subprocess.PIPE, text=True)
ok(listener.stdout.readline() == "ready\n", "listener")
ssh_keys.AddKey("ceres", pub("ecdsa384"), "a-name-of-mine")
ssh_keys.RemoveKey("ceres", fp("ecdsa384"))
heard = listener.communicate()[0]
ok("Keys" in heard and "a-name-of-mine" not in heard and "SHA256" not in heard, heard)
sh("systemctl", "daemon-reload")
ok(not pathlib.Path("/run/systemd/generator/sshd-unix-local.socket").exists(), "no socket of systemd")

# A disk that is full: nothing is lost
sh("mount", "-t", "tmpfs", "-o", "size=64k,mode=0700", "tmpfs", "/cache/asteroid", check=True)
sh("systemctl", "stop", "fresh-ssh")
ssh_keys = iface()
ssh_keys.AddKey("ceres", pub("ed25519"), "one")
try:
    with open("/cache/asteroid/fill", "wb") as f:
        while True:
            f.write(b"x" * 4096)
            f.flush()
except OSError:
    pass
before = pathlib.Path("/cache/asteroid/ssh/keys.ceres").read_text()
ok(error(ssh_keys.AddKey, "ceres", pub("ecdsa384"), "two") == "Failed", "full")
ok(pathlib.Path("/cache/asteroid/ssh/keys.ceres").read_text() == before and ssh("ceres", "ed25519") and not ssh("ceres", "ecdsa384"), "the old list")
os.unlink("/cache/asteroid/fill")

# Calls at once, the end when nobody calls, and a package script meanwhile
busy = [subprocess.Popen(["busctl", "--system", "call", NAME, PATH, NAME, "SetPasswordLogin", "b", str(i % 2 == 0).lower()]) for i in range(20)]
ok(sh("timeout", "10", "/usr/libexec/fresh-ssh", "apply").returncode == 0, "apply while it serves")
ok(all(p.wait(20) == 0 for p in busy), "20 at once")
ssh_keys.SetPasswordLogin(False)
time.sleep(36)
ok(sh("systemctl", "is-active", "fresh-ssh").stdout.strip() == "inactive", "ends when idle")
ok(get("Enabled"), "and comes back")
print(f"system: {passed} checks")
