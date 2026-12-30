#!/bin/sh
# PID 1 of the throwaway QEMU initramfs built by tests/linux_guest.py.
[ "$$" -eq 1 ] && [ -f /run-test ] || exit 1
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
/bin/busybox --install -s
mount -t devtmpfs devtmpfs /dev
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t tmpfs tmpfs /run
exec </dev/console >/dev/console 2>&1
hostname linux
mkdir -p /dev/pts /dev/shm /home/test /run/user/1000
mount -t devpts devpts /dev/pts
mount -t tmpfs tmpfs /dev/shm
chmod 1777 /tmp /var/tmp /dev/shm
chown 1000:1000 /home/test /run/user/1000
chmod 0700 /run/user/1000
ip link set lo up
echo "Linux $(uname -r)"
if [ -f /etc/systemd/system/bx.target ]; then
    exec /usr/lib/systemd/systemd --system --unit=bx.target --log-target=console --log-level=warning --show-status=0
fi
su -s /bin/sh test -c /run-test </dev/null
rc=$?
if [ "$rc" -ne 0 ]; then
    tail -15 /home/test/dprefix/private/var/log/dserver.log 2>/dev/null
fi
echo "BX-GUEST-EXIT $rc"
poweroff -f
