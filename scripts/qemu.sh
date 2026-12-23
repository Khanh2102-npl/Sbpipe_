
#!/usr/bin/env bash
# Host entry point: build project, create initramfs and run QEMU.
# All kernel module operations take place inside the disposable guest.

set -Eeuo pipefail

# ============================================================
# 1. PROJECT CONFIGURATION
# ============================================================

PROJECT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$PROJECT_ROOT"

RELEASE="${KERNEL_RELEASE:-$(uname -r)}"
KDIR="${KDIR:-/lib/modules/$RELEASE/build}"
KERNEL_IMAGE="${KERNEL_IMAGE:-/boot/vmlinuz-$RELEASE}"
KERNEL_CC="${KERNEL_CC:-x86_64-linux-gnu-gcc}"

CC="${CC:-gcc}"
LOG_DIR="${LOG_DIR:-logs}"

mkdir -p "$LOG_DIR"
LOG_DIR="$(cd "$LOG_DIR" && pwd)"

# ============================================================
# 2. CHECK ENVIRONMENT
# ============================================================

echo "============================================================"
echo "SBPIPE QEMU TEST RUNNER"
echo "============================================================"
echo "Project      : $PROJECT_ROOT"
echo "Kernel       : $RELEASE"
echo "Kernel build : $KDIR"
echo "Kernel image : $KERNEL_IMAGE"
echo "Kernel CC    : $KERNEL_CC"
echo "Userspace CC : $CC"
echo "Log directory: $LOG_DIR"
echo

if [[ ! -d "$KDIR" ]]; then
    echo "ERROR: Kernel headers not found: $KDIR" >&2
    exit 1
fi

if [[ ! -f "$KERNEL_IMAGE" ]]; then
    echo "ERROR: Kernel image not found: $KERNEL_IMAGE" >&2
    exit 1
fi

if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "ERROR: qemu-system-x86_64 not found" >&2
    exit 1
fi

if ! command -v cpio >/dev/null 2>&1; then
    echo "ERROR: cpio not found" >&2
    exit 1
fi

if ! command -v gzip >/dev/null 2>&1; then
    echo "ERROR: gzip not found" >&2
    exit 1
fi

if ! command -v timeout >/dev/null 2>&1; then
    echo "ERROR: timeout not found" >&2
    exit 1
fi

BUSYBOX="$(command -v busybox || true)"

if [[ -z "$BUSYBOX" ]]; then
    echo "ERROR: BusyBox not found" >&2
    exit 1
fi

# ============================================================
# 3. PREPARE TEMPORARY DIRECTORY
# ============================================================

TMP="$(mktemp -d "${TMPDIR:-/tmp}/sbpipe.XXXXXXXX")"

cleanup() {
    rm -rf "$TMP"
}

trap cleanup EXIT

ROOT="$TMP/root"

mkdir -p \
    "$ROOT/bin" \
    "$ROOT/dev" \
    "$ROOT/proc" \
    "$ROOT/sys" \
    "$ROOT/tmp" \
    "$ROOT/project/driver" \
    "$ROOT/project/tests" \
    "$ROOT/project/scripts" \
    "$ROOT/project/logs"

# ============================================================
# 4. BUILD KERNEL MODULES
# ============================================================

echo "---- BUILD KERNEL MODULES ----"

: > "$LOG_DIR/build.log"

if ! make -C driver \
    KDIR="$KDIR" \
    CC="$KERNEL_CC" 2>&1 | tee "$LOG_DIR/build.log"; then
    echo "ERROR: Kernel module build failed"
    exit 1
fi

if grep -Ei '(^|[[:space:]])warning:' "$LOG_DIR/build.log"; then
    echo "FAIL TC01: compiler warning found"
    exit 1
fi

[[ -f driver/sbpipe.ko ]] || {
    echo "ERROR: driver/sbpipe.ko not found"
    exit 1
}

[[ -f driver/sbpipe_buggy.ko ]] || {
    echo "ERROR: driver/sbpipe_buggy.ko not found"
    exit 1
}

# ============================================================
# 5. BUILD STATIC USERSPACE TEST PROGRAMS
# ============================================================

echo
echo "---- BUILD USERSPACE TEST PROGRAMS ----"

for name in test_suite test_stress; do
    "$CC" \
        -std=gnu11 \
        -O2 \
        -Wall \
        -Wextra \
        -Werror \
        -pthread \
        -static \
        -Itests \
        "tests/$name.c" \
        -o "tests/$name"
done

file tests/test_suite tests/test_stress

# ============================================================
# 6. COPY FILES INTO INITRAMFS
# ============================================================

echo
echo "---- PREPARE INITRAMFS ----"

cp "$BUSYBOX" "$ROOT/bin/busybox"

cp driver/sbpipe.ko "$ROOT/project/driver/"
cp driver/sbpipe_buggy.ko "$ROOT/project/driver/"

cp tests/test_suite "$ROOT/project/tests/"
cp tests/test_stress "$ROOT/project/tests/"

cp scripts/run_tests.sh "$ROOT/project/scripts/"
cp "$LOG_DIR/build.log" "$ROOT/project/logs/"

chmod +x "$ROOT/project/scripts/run_tests.sh"

# ============================================================
# 7. CREATE GUEST INIT
# ============================================================

cat > "$ROOT/init" <<'INIT'
#!/bin/busybox sh

# Install BusyBox applets.
 /bin/busybox --install -s /bin

export PATH=/bin
export SBPIPE_ROOT=/project
export PREBUILT_TESTS=1

# Mount essential virtual filesystems.
mkdir -p /dev /proc /sys /tmp

mount -t devtmpfs devtmpfs /dev || {
    echo "ERROR: cannot mount devtmpfs"
    poweroff -f
}

mount -t proc proc /proc || {
    echo "ERROR: cannot mount proc"
    poweroff -f
}

mount -t sysfs sysfs /sys || {
    echo "ERROR: cannot mount sysfs"
    poweroff -f
}

exec </dev/console >/dev/console 2>&1

echo "============================================================"
echo "SBPIPE QEMU GUEST"
echo "============================================================"
echo "guest kernel: $(uname -r)"
echo "guest CPUs: $(grep -c '^processor' /proc/cpuinfo)"
echo

# Run the complete test suite.
set +e
/bin/sh /project/scripts/run_tests.sh
rc=$?
set -e

# Export test logs to the first serial console.
echo
echo "=== SBPIPE_TEST_LOG_BEGIN ==="
cat /project/logs/final_test_run.log
echo "=== SBPIPE_TEST_LOG_END ==="

echo
echo "=== SBPIPE_BUGGY_LOG_BEGIN ==="
cat /project/logs/buggy_run.log
echo "=== SBPIPE_BUGGY_LOG_END ==="

echo
echo "=== SBPIPE_NORMAL_LOG_BEGIN ==="
cat /project/logs/normal_run.log
echo "=== SBPIPE_NORMAL_LOG_END ==="

# Send guest kernel messages through the second serial port.
dmesg > /dev/ttyS1 || rc=1

echo
echo "SBPIPE_SUITE_EXIT=$rc"

sync
poweroff -f
INIT

# Remove accidental leading whitespace before the BusyBox command.
sed -i 's/^ \/bin\/busybox/\/bin\/busybox/' "$ROOT/init"

chmod +x "$ROOT/init"

# ============================================================
# 8. CREATE INITRAMFS
# ============================================================

echo
echo "---- CREATE INITRAMFS ----"

(
    cd "$ROOT"
    find . -print0 |
        cpio --quiet -o -0 -H newc |
        gzip -1
) > "$TMP/initrd"

echo "Initramfs size: $(du -h "$TMP/initrd" | cut -f1)"

# ============================================================
# 9. MAKE KERNEL IMAGE READABLE
# ============================================================

BOOT_KERNEL="$TMP/vmlinuz"

if [[ -r "$KERNEL_IMAGE" ]]; then
    cp "$KERNEL_IMAGE" "$BOOT_KERNEL"
else
    echo "Kernel image requires elevated read permission."
    sudo cp "$KERNEL_IMAGE" "$BOOT_KERNEL"
fi

chmod 644 "$BOOT_KERNEL"

# ============================================================
# 10. RUN QEMU
# ============================================================

echo
echo "---- START QEMU ----"

CONSOLE_LOG="$TMP/qemu_console.log"

set +e

timeout 240 \
    qemu-system-x86_64 \
        -machine q35 \
        -accel tcg,thread=multi \
        -cpu max \
        -smp 4 \
        -m 768M \
        -display none \
        -nic none \
        -monitor none \
        -no-reboot \
        -serial stdio \
        -serial "file:$LOG_DIR/final_dmesg_run.log" \
        -kernel "$BOOT_KERNEL" \
        -initrd "$TMP/initrd" \
        -append 'console=ttyS0 rdinit=/init loglevel=4 panic=1' \
        2>&1 | tee "$CONSOLE_LOG"

QEMU_RC=${PIPESTATUS[0]}

set -e

# ============================================================
# 11. EXTRACT GUEST LOGS
# ============================================================

extract_section() {
    local begin="$1"
    local end="$2"
    local output="$3"

    awk -v begin="$begin" -v end="$end" '
        $0 ~ begin { capture=1; next }
        $0 ~ end   { capture=0 }
        capture     { print }
    ' "$CONSOLE_LOG" > "$output"
}

extract_section \
    '=== SBPIPE_TEST_LOG_BEGIN ===' \
    '=== SBPIPE_TEST_LOG_END ===' \
    "$LOG_DIR/final_test_run.log"

extract_section \
    '=== SBPIPE_BUGGY_LOG_BEGIN ===' \
    '=== SBPIPE_BUGGY_LOG_END ===' \
    "$LOG_DIR/buggy_run.log"

extract_section \
    '=== SBPIPE_NORMAL_LOG_BEGIN ===' \
    '=== SBPIPE_NORMAL_LOG_END ===' \
    "$LOG_DIR/normal_run.log"

# ============================================================
# 12. VERIFY FINAL RESULT
# ============================================================

echo
echo "============================================================"
echo "QEMU RESULT"
echo "============================================================"

if grep -qx 'SBPIPE_SUITE_EXIT=0' "$CONSOLE_LOG" &&
   grep -q 'SUMMARY: 20/20 PASS, 0/20 FAIL' "$LOG_DIR/final_test_run.log"; then

    echo "RESULT: ALL TESTS PASSED"
    echo "Logs: $LOG_DIR"
    exit 0
else
    echo "RESULT: TEST SUITE FAILED"
    echo "QEMU exit code: $QEMU_RC"
    echo "Check logs in: $LOG_DIR"
    exit 1
fi
