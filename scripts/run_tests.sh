#!/usr/bin/env bash
set -Eeuo pipefail

# Resolve the real user's home directory when running with sudo.
if [[ -n "${SUDO_USER:-}" ]]; then
    USER_HOME=$(getent passwd "$SUDO_USER" | cut -d: -f6)
else
    USER_HOME="$HOME"
fi

ROOT="$USER_HOME/sbpipe_project"
DRIVER_DIR="$ROOT/driver"
TEST_DIR="$ROOT/tests"
LOG_DIR="$ROOT/logs"

BUILD_LOG="$LOG_DIR/build.log"
RUN_LOG="$LOG_DIR/final_test_run.log"
DMESG_LOG="$LOG_DIR/final_dmesg_run.log"

NORMAL_MODULE="sbpipe"
BUGGY_MODULE="sbpipe_buggy"

PASS=0
FAIL=0
MARKER="SBPIPE_TEST_BEGIN_$$"
TEST_STARTED=0

mkdir -p "$LOG_DIR"
: > "$RUN_LOG"
exec > >(tee -a "$RUN_LOG") 2>&1

pass() {
    echo "PASS $1"
    PASS=$((PASS + 1))
}

fail() {
    echo "FAIL $1"
    FAIL=$((FAIL + 1))
}

run_case() {
    local name="$1"
    shift

    echo "---- $name ----"

    if "$@"; then
        pass "$name"
    else
        fail "$name"
    fi
}

module_loaded() {
    [[ -d "/sys/module/$1" ]]
}

unload_all() {
    if module_loaded "$NORMAL_MODULE"; then
        rmmod "$NORMAL_MODULE" || return 1
    fi

    if module_loaded "$BUGGY_MODULE"; then
        rmmod "$BUGGY_MODULE" || return 1
    fi

    return 0
}

load_normal() {
    local cap="${1:-131}"

    unload_all || return 1

    insmod "$DRIVER_DIR/sbpipe.ko" capacity="$cap" || return 1

    module_loaded "$NORMAL_MODULE"
}

load_buggy() {
    local cap="${1:-131}"

    unload_all || return 1

    insmod "$DRIVER_DIR/sbpipe_buggy.ko" capacity="$cap" || return 1

    module_loaded "$BUGGY_MODULE"
}

check_nodes() {
    [[ -c /dev/sbpipe0 && -c /dev/sbpipe1 ]] || return 1

    [[ -r /sys/class/sbpipe/sbpipe0/dev ]] || return 1
    [[ -r /sys/class/sbpipe/sbpipe1/dev ]] || return 1

    local d0 d1
    local major0 minor0 major1 minor1
    local stat0 stat1

    d0=$(cat /sys/class/sbpipe/sbpipe0/dev)
    d1=$(cat /sys/class/sbpipe/sbpipe1/dev)

    major0=${d0%:*}
    minor0=${d0#*:}
    major1=${d1%:*}
    minor1=${d1#*:}

    stat0=$(stat -c '%t:%T' /dev/sbpipe0)
    stat1=$(stat -c '%t:%T' /dev/sbpipe1)

    [[ "$stat0" == "$(printf '%x:%x' "$major0" "$minor0")" ]] || return 1
    [[ "$stat1" == "$(printf '%x:%x' "$major1" "$minor1")" ]] || return 1
    [[ "$major0" == "$major1" ]] || return 1

    (( minor1 == minor0 + 1 )) || return 1

    echo "major=$major0 minor0=$minor0 minor1=$minor1"
}

wait_nodes_removed() {
    local i

    for i in {1..30}; do
        if [[ ! -e /dev/sbpipe0 &&
              ! -e /dev/sbpipe1 &&
              ! -e /sys/class/sbpipe ]]; then
            return 0
        fi
        sleep 0.1
    done

    echo "Device nodes or class still exist after module removal"
    return 1
}

compile_tests() {
    echo "Compiling test_suite..."

    gcc -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
        -I"$TEST_DIR" \
        "$TEST_DIR/test_suite.c" \
        -o "$TEST_DIR/test_suite" || return 1

    echo "Compiling test_stress..."

    gcc -std=gnu11 -O2 -Wall -Wextra -Werror -pthread \
        -I"$TEST_DIR" \
        "$TEST_DIR/test_stress.c" \
        -o "$TEST_DIR/test_stress" || return 1

    chmod +x "$TEST_DIR/test_suite" "$TEST_DIR/test_stress"

    [[ -x "$TEST_DIR/test_suite" && -x "$TEST_DIR/test_stress" ]]
}

test01() {
    [[ "$(uname -m)" == "x86_64" ]] || {
        echo "Unsupported architecture: $(uname -m)"
        return 1
    }

    local kernel
    kernel=$(uname -r)

    [[ "$kernel" == 7.0.*-generic ]] || {
        echo "Unexpected kernel: $kernel"
        return 1
    }

    (( $(nproc) >= 2 )) || {
        echo "At least 2 CPUs required"
        return 1
    }

    [[ -s "$BUILD_LOG" ]] || {
        echo "Missing build.log"
        return 1
    }

    if grep -Eiq '(^|[[:space:]])warning:' "$BUILD_LOG"; then
        echo "Build log contains warning"
        return 1
    fi

    [[ -s "$DRIVER_DIR/sbpipe.ko" ]] || return 1
    [[ -s "$DRIVER_DIR/sbpipe_buggy.ko" ]] || return 1

    echo "arch=$(uname -m) kernel=$kernel CPUs=$(nproc)"
}

test02() {
    load_normal 131 || return 1

    check_nodes || {
        unload_all
        return 1
    }

    unload_all || return 1
    wait_nodes_removed
}

run_suite_case() {
    "$TEST_DIR/test_suite" "$1"
}

test15_unload_busy() {
    "$TEST_DIR/test_suite" TC15 || return 1

    load_normal 131 || return 1

    exec 9<>/dev/sbpipe0

    if rmmod sbpipe 2>/dev/null; then
        exec 9>&-
        echo "Module unexpectedly unloaded while device was open"
        return 1
    fi

    exec 9>&-

    unload_all || return 1
    wait_nodes_removed
}

test17_stress() {
    module_loaded "$NORMAL_MODULE" || {
        echo "Normal module is not loaded"
        return 1
    }

    check_nodes || return 1

    timeout --signal=TERM --kill-after=5s 120s \
        "$TEST_DIR/test_stress"
}

test18_mutant()
{
    local buggy_log="$LOG_DIR/buggy_run.log"
    local normal_log="$LOG_DIR/normal_run.log"
    local buggy_rc=0
    local normal_rc=0

    echo "[TC18] Step 1: Load buggy driver"

    unload_all || return 1
    wait_nodes_removed || return 1
    load_buggy 131 || return 1

    echo "[TC18] Step 2: Run TC05 against sbpipe_buggy"

    set +e
    timeout --signal=TERM --kill-after=3s 15s \
        "$TEST_DIR/test_suite" TC05 > "$buggy_log" 2>&1
    buggy_rc=$?
    set -e

    cat "$buggy_log"

    if [[ $buggy_rc -eq 0 ]]; then
        echo "FAIL TC18: buggy driver unexpectedly passed TC05"
        unload_all || true
        return 1
    fi

    # Chỉ chấp nhận lỗi đúng như dự kiến: read trả về EAGAIN
    # thay vì block chờ dữ liệu.
    if ! grep -q "errno=11" "$buggy_log"; then
        echo "FAIL TC18: buggy driver failed for an unexpected reason"
        unload_all || true
        return 1
    fi

    echo "PASS: sbpipe_buggy failed TC05 as expected (EAGAIN)"

    echo "[TC18] Step 3: Unload buggy driver"

    unload_all || return 1
    wait_nodes_removed || return 1

    echo "[TC18] Step 4: Load normal sbpipe driver"

    load_normal 131 || return 1

    echo "[TC18] Step 5: Run TC05 against normal sbpipe"

    set +e
    "$TEST_DIR/test_suite" TC05 > "$normal_log" 2>&1
    normal_rc=$?
    set -e

    cat "$normal_log"

    if [[ $normal_rc -ne 0 ]]; then
        echo "FAIL TC18: normal sbpipe did not pass TC05"
        return 1
    fi

    echo "PASS: normal sbpipe passed TC05"

    echo "PASS TC18: buggy driver FAIL, normal driver PASS"
    return 0
}

test19_capacity() {
    unload_all || return 1
    wait_nodes_removed || return 1

    local bad cap actual

    for bad in 0 63; do
        echo "checking invalid capacity=$bad"

        if insmod "$DRIVER_DIR/sbpipe.ko" capacity="$bad"; then
            echo "Invalid capacity unexpectedly accepted: $bad"
            unload_all
            return 1
        else
            echo "invalid capacity rejected: $bad"
        fi

        # Failed module initialization must not leave module loaded.
        if module_loaded "$NORMAL_MODULE"; then
            echo "Module remained loaded after invalid capacity"
            unload_all
            return 1
        fi
    done

    for cap in 4096 64 65 127 4093; do
        echo "checking valid capacity=$cap"

        insmod "$DRIVER_DIR/sbpipe.ko" capacity="$cap" || return 1

        actual=$(cat /sys/module/sbpipe/parameters/capacity) || {
            unload_all
            return 1
        }

        if [[ "$actual" != "$cap" ]]; then
            echo "Expected capacity=$cap, got $actual"
            unload_all
            return 1
        fi

        check_nodes || {
            unload_all
            return 1
        }

        "$TEST_DIR/test_suite" TC19 "$cap" || {
            unload_all
            return 1
        }

        unload_all || return 1
        wait_nodes_removed || return 1
    done

    load_normal 131 || return 1
    check_nodes
}

kernel_log_check() {
    dmesg > "$DMESG_LOG" || return 1

    local section
    section=$(sed -n "/$MARKER/,\$p" "$DMESG_LOG")

    if [[ -z "$section" ]]; then
        echo "Could not find test marker in dmesg"
        return 1
    fi

    if printf '%s\n' "$section" | grep -Eiq \
        'BUG:|Oops:|WARNING:|Kernel panic|soft lockup|hard LOCKUP|hung task|KASAN:|UBSAN:|general protection fault|deadlock'; then

        printf '%s\n' "$section" | grep -Ein \
            'BUG:|Oops:|WARNING:|Kernel panic|soft lockup|hard LOCKUP|hung task|KASAN:|UBSAN:|general protection fault|deadlock'

        return 1
    fi

    return 0
}

test20_cleanup() {
    unload_all || return 1
    wait_nodes_removed || return 1

    [[ ! -d /sys/module/sbpipe ]] || return 1
    [[ ! -d /sys/module/sbpipe_buggy ]] || return 1

    kernel_log_check
}

final_cleanup() {
    local original_status=$?

    trap - EXIT

    set +e

    if [[ "$TEST_STARTED" -eq 1 ]]; then
        unload_all
    fi

    set -e

    return "$original_status"
}

if [[ $EUID -ne 0 ]]; then
    echo "Run this script as root: sudo $0"
    exit 1
fi

if [[ ! -d "$ROOT" || ! -d "$DRIVER_DIR" || ! -d "$TEST_DIR" ]]; then
    echo "Project directory not found: $ROOT"
    exit 1
fi

if [[ ! -w /dev/kmsg ]]; then
    echo "Cannot write /dev/kmsg; kernel-log marker unavailable"
    exit 1
fi

trap final_cleanup EXIT

echo "sbpipe test suite"
echo "root=$ROOT"
echo "kernel=$(uname -r)"
echo "start=$(date -Is)"

# Ensure a clean initial state.
unload_all || {
    echo "Could not remove previously loaded modules"
    exit 1
}

wait_nodes_removed || exit 1

# Pre-build tests before running any test case.
echo "---- BUILD TEST PROGRAMS ----"

if ! compile_tests; then
    echo "FAIL: userspace test compilation"
    exit 1
fi

echo "PASS: userspace test compilation"

# Create kernel log marker.
printf '<6>%s\n' "$MARKER" > /dev/kmsg

TEST_STARTED=1

# TC01
run_case TC01 test01 || exit 1

# TC02
run_case TC02 test02 || exit 1

# Load normal driver for functional tests.
load_normal 131 || exit 1

# TC03 - TC14
for tc in TC03 TC04 TC05 TC06 TC07 TC08 TC09 TC10 TC11 TC12 TC13 TC14; do
    run_case "$tc" run_suite_case "$tc"
done

# TC15 unload/busy test.
run_case TC15 test15_unload_busy

# Restore normal driver for TC16 and TC17.
load_normal 131 || exit 1

# TC16
run_case TC16 run_suite_case TC16

# TC17
run_case TC17 test17_stress

# TC18
run_case TC18 test18_mutant

# TC19
run_case TC19 test19_capacity

# TC20
run_case TC20 test20_cleanup

echo "SUMMARY: $PASS/20 PASS, $FAIL/20 FAIL"
echo "end=$(date -Is)"

if (( FAIL != 0 || PASS != 20 )); then
    exit 1
fi

exit 0