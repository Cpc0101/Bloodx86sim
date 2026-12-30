#!/bin/sh
set -eu
[ "$(id -u)" = 1000 ]
cd /home/test
export USER=test LOGNAME=test DPREFIX=/home/test/dprefix DARLING_NONROOT=1 XDG_RUNTIME_DIR=/run/user/1000
/bin/arm64host --check-darling --json
d=/darling/bin/darling
timeout -k 3 120 "$d" shell echo DARLING-READY
trap 'timeout -k 3 20 "$d" shutdown || true' EXIT

# Exercise mldr's architecture selection. Never invoke arm64host by hand.
run() {
    echo "BX-CASE $1"
    expected=$2
    shift 2
    rc=0
    if [ "$1" = cli ]; then
        shift
        timeout -k 3 60 /bin/bloodx86sim exec --darling /darling --stats "$@" || rc=$?
    else
        timeout -k 3 60 "$d" shell env BLOODX86SIM_STATS=1 "$@" || rc=$?
    fi
    echo "BX-EXIT $rc"
    [ "$rc" -eq "$expected" ]
}

p=/Volumes/SystemRoot/fixtures
run cold 7 BLOODX86SIM_PROFILE=/home/test/hello.live "$p/hello.sim" one two
/bin/bloodx86sim aot maintain /fixtures/hello.sim /home/test/hello.live /home/test/hello.baot
run warm 7 cli --aot /home/test/hello.baot /fixtures/hello.sim one two
"$d" shell cp "$p/hello.sim" /tmp/in-prefix.sim
run prefix 7 /tmp/in-prefix.sim one two
root=/Volumes/SystemRoot/runtime
run split 0 BLOODX86SIM_RUNTIME_ROOT="$root" BLOODX86SIM_DYLD_TRACE=1 "$p/cache.sim"
run shards 0 cli --runtime-root /runtime --dyld-trace --shards /shards /fixtures/cache.sim
run display 0 cli --dyld-trace --frame-ring /bx-display.ring --library-path /fixtures/Frameworks \
    --load-dylib @executable_path/Frameworks/libsystem_blocks.dylib /fixtures/display.sim unattended
/bin/simfb info /dev/shm/bx-display.ring
/bin/simfb snapshot /dev/shm/bx-display.ring >/home/test/frame.bgra
cmp /home/test/frame.bgra /fixtures/expected.bgra
echo BX-PIXELS-OK
printf 'tap 246 123\ntree\nquit\n' | run tide 0 cli --frame-ring /bx-tide.ring \
    --library-path /fixtures/Frameworks /fixtures/Tide.app/Tide
/bin/simfb snapshot /dev/shm/bx-tide.ring >/home/test/tide.bgra
cmp /home/test/tide.bgra /fixtures/tide.bgra
echo BX-TIDE-OK
# Exercise the packaged Python launcher too. This uses --app, a clean
# environment, a custom size and a preloaded ARM64 MH_BUNDLE under mldr.
timeout -k 3 90 /bin/bloodx86sim app capture /fixtures/Tide.app --darling /darling \
    --library-path /fixtures/Frameworks --size 356 792 -o /home/test/custom.bgra --format bgra
[ "$(wc -c </home/test/custom.bgra)" -eq $((356 * 792 * 4)) ]
set --
if [ -x /bin/llvm-cov ]; then
    set -- --coverage /home/test/coverage --minimum-coverage 1
fi
timeout -k 3 120 /bin/bloodx86sim app test /fixtures/TideTests.xctest --host /fixtures/Tide.app "$@" \
    --library-path /fixtures/Frameworks --darling /darling --timeout 80 \
    --json /home/test/report.json --junit /home/test/tide.xml
grep -q 'tests="2"' /home/test/tide.xml
if [ -x /bin/llvm-cov ]; then
    grep -q '^FNDA:1,main$' /home/test/coverage/lcov.info
    grep -q 'TideTests.m' /home/test/coverage/lcov.info
fi
echo BX-TEST-REPORT
cat /home/test/report.json
echo
echo BX-TEST-END
for name in fp16 fp16v sigmaskprobe procident fused rootvol setattrprobe dualbind; do
    run "$name" 0 "$p/$name.sim"
done
