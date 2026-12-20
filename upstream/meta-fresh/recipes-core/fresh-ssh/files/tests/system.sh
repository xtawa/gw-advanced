#!/bin/bash
# system.sh IMAGE OE_CORE [san]: the service with systemd, a bus, sshd and PAM, configured as in the image.
# IMAGE is Debian with a compiler, libsystemd-dev, libssl-dev, openssh-server, sshpass, sudo, python3-dbus, systemd.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
oe=$(cd "$2" && pwd)/meta
setup=$(cd "$here/../../fresh-setup/files" && pwd)
engine=${ENGINE:-podman}

c=$($engine run -d --rm --security-opt label=disable --cap-add SYS_ADMIN,NET_ADMIN,AUDIT_WRITE,SYS_CHROOT --systemd=always \
    -v "$here:/src:ro" -v "$oe:/oe:ro" -v "$setup:/setup:ro" "$1" /lib/systemd/systemd)
trap '$engine kill "$c" >/dev/null' EXIT
$engine exec -e JOURNAL="${JOURNAL:-}" -e KIND="${3:-}" "$c" bash -euc '
    until systemctl is-system-running 2>/dev/null | grep -qE "running|degraded"; do sleep 0.2; done
    cp -r /src /build && cd /build && make -s all fresh-ssh-san && make -s install

    # As in the image: PAM, sshd, its units, the user, sudo
    rm -rf /etc/ssh/* /etc/systemd/system/ssh* && systemctl disable -q --now ssh.service ssh.socket 2>/dev/null || true
    for f in common-auth common-account common-password common-session; do cp /oe/recipes-extended/pam/libpam/pam.d/$f /etc/pam.d/; done
    cp /oe/recipes-connectivity/openssh/openssh/sshd /etc/pam.d/sshd
    cp /oe/recipes-extended/shadow/files/pam.d/{chpasswd,passwd,su} /etc/pam.d/
    cp /oe/recipes-connectivity/openssh/openssh/sshd_config /etc/ssh/
    sed -i "s:#UsePAM no:UsePAM yes:; s:/usr/libexec/sftp-server:internal-sftp:" /etc/ssh/sshd_config
    mkdir -p /etc/ssh/sshd_config.d /cache/wifi-adb /cache/asteroid /run/fresh /run/sshd /etc/sudoers.d
    cp /setup/sshd-fresh.conf /etc/ssh/sshd_config.d/10-fresh.conf
    printf "AuthorizedKeysCommand /usr/bin/userdbctl ssh-authorized-keys %%u\nAuthorizedKeysCommandUser root\n" > /etc/ssh/sshd_config.d/20-systemd-userdb.conf
    ssh-keygen -q -t ed25519 -N "" -f /etc/ssh/ssh_host_ed25519_key
    for u in sshd.socket sshd@.service; do
        sed "s:@BASE_BINDIR@:/bin:; s:@SBINDIR@:/usr/sbin:; /sshdgenkeys/d" /oe/recipes-connectivity/openssh/openssh/$u > /usr/lib/systemd/system/$u
    done
    groupadd -f wheel
    useradd -m -p "" -s /bin/sh -G wheel ceres
    useradd -m -p "*" -s /bin/sh other
    usermod -p "*" root
    printf "%%wheel ALL=(ALL:ALL) ALL\n" > /etc/sudoers.d/wheel
    chmod 0440 /etc/sudoers.d/wheel
    rm -f /run/nologin /etc/nologin
    if [ "$KIND" = san ]; then
        cp fresh-ssh-san /usr/libexec/fresh-ssh
        mkdir -p /etc/systemd/system/fresh-ssh.service.d
        printf "[Service]\nMemoryMax=infinity\nMemoryDenyWriteExecute=no\nEnvironment=ASAN_OPTIONS=detect_leaks=0\n" > /etc/systemd/system/fresh-ssh.service.d/san.conf
    fi
    systemctl daemon-reload
    systemctl reload dbus
    systemctl enable -q --now sshd.socket
    python3 tests/bus.py || { code=$?; journalctl -b --no-pager -u fresh-ssh -u sshd.socket -u "sshd@*" > /tmp/j; [ -z "${JOURNAL:-}" ] || tail -40 /tmp/j; exit $code; }'
