#!/bin/sh
# Boot ukify against the base initrd and check UKI assembly and error paths
# over the serial console.
set -eu

repo=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
root=${ASTIA_ROOT:-$(CDPATH= cd -- "$repo/../.." && pwd)}
build=${UKIFY_TEST_BUILD:-$repo/tests/build}
sysroot=${ASTIA_SYSROOT:-/tmp/astia-zsh-build/sysroot}
crt0=${ASTIA_CRT0:-/tmp/astia-zsh-build/astia/image/crt0.o}
kernel=${ASTIA_KERNEL:-$root/kernel/build-tests/src/astiakrn_test}
base=${ASTIA_INITRD:-$root/kernel/build-tests/tests/fixtures/boot_initrd.cpio}
clang=${CLANG:-clang}
qemu=${QEMU:-qemu-system-x86_64}
cpio=${ASTIA_CPIO:-cpio}
target=x86_64-unknown-elf
resource=$($clang --target=$target -print-resource-dir)
builtins=$resource/lib/linux/libclang_rt.builtins-x86_64.a

for required in "$kernel" "$base" "$sysroot/lib/libastia_libc.a"; do
    test -f "$required" || {
        echo "ukify smoke input missing: $required" >&2
        exit 1
    }
done
test -f "$crt0" || {
    echo "ukify smoke crt0 missing: $crt0" >&2
    exit 1
}

rm -rf "$build"
mkdir -p "$build/root/bin" "$build/root/sbin" "$build/root/lib" \
    "$build/root/lib/astia" "$build/output"

ASTIA_SYSROOT="$sysroot" ASTIA_CRT0="$crt0" UKIFY_BUILD="$build/output" \
    "$repo/build.sh"

common="--target=$target -ffreestanding -fno-builtin -fno-pic -fno-pie \
    -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone"
# shellcheck disable=SC2086
$clang $common -nostdinc -isystem "$resource/include" -isystem "$sysroot/lib/include" -isystem "$sysroot/include" \
    -c "$repo/tests/runner.c" -o "$build/runner.o"
# shellcheck disable=SC2086
$clang $common -nostdinc -isystem "$resource/include" -isystem "$sysroot/lib/include" -isystem "$sysroot/include" \
    -c "$repo/tests/ok_init.c" -o "$build/ok_init.o"
# shellcheck disable=SC2086
$clang $common -nostdlib -nostartfiles -nodefaultlibs -static -Wl,-no-pie \
    -Wl,-e,_start -Wl,-Ttext-segment=0x40000000 -o "$build/runner" \
    "$crt0" "$build/runner.o" "$sysroot/lib/libastia_libc.a" "$builtins"
# shellcheck disable=SC2086
$clang $common -nostdlib -nostartfiles -nodefaultlibs -static -Wl,-no-pie \
    -Wl,-e,_start -Wl,-Ttext-segment=0x40000000 -o "$build/ok_init" \
    "$crt0" "$build/ok_init.o" "$sysroot/lib/libastia_libc.a" "$builtins"

(cd "$build/root" && "$cpio" -idmu --quiet --no-absolute-filenames) <"$base"
cp "$sysroot/lib/libastiautils.so.1" "$build/root/lib/libastiautils.so.1"
cp "$build/output/bin/"* "$build/root/bin/"
cp "$build/runner" "$build/root/sbin/init"
cp "$build/ok_init" "$build/root/bin/init_libc"
(cd "$build/root" && find . -print |
    "$cpio" -o --format=newc --quiet) >"$build/initrd.cpio"

initrd=$("$root/toolchain/compress-initrd.sh" "$build/initrd.cpio")

log=$build/qemu.log
set +e
timeout "${UKIFY_QEMU_TIMEOUT:-285}" "$qemu" -kernel "$kernel" -initrd "$initrd" \
    -serial "file:$log" \
    -display none \
    -monitor none \
    -device isa-debug-exit \
    -no-reboot
status=$?
set -e

cat "$log"

if [ "$status" -ne 1 ]; then
    echo "ukify smoke: qemu status $status" >&2
    exit 1
fi

for pattern in "UKIFY_OK" \
    "runner: ukify used the default stub path" \
    "runner: ukify assembled and rebuilt the UKI"; do
    if ! grep -qF "$pattern" "$log"; then
        echo "ukify smoke: missing output: $pattern" >&2
        exit 1
    fi
done

echo "ukify smoke: PASS"
