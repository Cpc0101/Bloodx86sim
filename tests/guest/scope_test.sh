#!/bin/sh
# Guest-only service. No test ever starts or stops a host unit.
set -eu
[ -f /etc/systemd/system/bx.target ] && [ -x /bin/busybox ] || exit 1
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
dir=/run/user/1000
if [ "${1-}" = report ]; then
    for n in $(seq 1 60); do
        [ ! -f "$dir/finished" ] || break
        sleep 1
    done
    cat "$dir/results" || true
    exec /bin/busybox poweroff -f
fi
[ "$(id -u)" = 1000 ]
trap 'touch "$dir/finished"' EXIT
b=/bin/bloodx86sim
"$b" scope run worker 96 /bin/sh -ec '
    /bin/bloodx86sim run-macho --demo
    dd if=/dev/zero of=/dev/shm/workload bs=1048576 count=4
    touch /run/user/1000/ready
    exec /bin/sleep 80
' &
child=$!
for n in $(seq 1 20); do
    [ ! -f "$dir/ready" ] || break
    sleep 1
done
[ -f "$dir/ready" ]
"$b" scope list | grep -F bloodx86sim-worker.scope
"$b" scope status worker
"$b" scope stats worker
"$b" scope pause worker
"$b" scope status worker
"$b" scope stats worker
"$b" scope resume worker
"$b" scope limit worker 128
"$b" scope status worker
"$b" scope stats worker
"$b" scope stop worker
wait "$child" || true
units=$("$b" scope list)
if echo "$units" | grep -F bloodx86sim-worker.scope; then exit 1; fi
echo BX-SCOPE-OK
