#!/bin/sh
# Build ukify against the Astia sysroot.
#
# The layout and flags mirror utils/sysutils/build.sh: ukify is statically
# linked through libc.so and the Astia crt0, and uses libastiautils for the
# shared help and version output.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
sysroot=${ASTIA_SYSROOT:-/tmp/astia-zsh-build/sysroot}
crt0=${1:-${ASTIA_CRT0:-/tmp/astia-zsh-build/astia/image/crt0.o}}
clang=${CLANG:-clang}
arch=${ASTIA_ARCH:-x86_64}
case "$arch" in
    x86_64)
        target=${ASTIA_TARGET:-x86_64-unknown-elf}
        arch_flags=-mno-red-zone
        builtins_name=libclang_rt.builtins-x86_64.a
        link_flags=
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc=
        ;;
    aarch64)
        target=${ASTIA_TARGET:-aarch64-unknown-elf}
        arch_flags="-mno-outline-atomics -mstrict-align"
        builtins_name=libclang_rt.builtins-aarch64.a
        link_flags=-fuse-ld=lld
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc=aarch64-linux-gnu-gcc
        ;;
    sparc)
        target=${ASTIA_TARGET:-sparc-linux-gnu}
        # clang keeps 128-bit long double; the sparc-elf libgcc has no
        # soft-quad helpers, so select the hardware quad encoding.
        arch_flags=-mhard-quad-float
        builtins_name=libclang_rt.builtins-sparc.a
        sparc_ld=$(command -v sparc-elf-ld) ||
            { echo "ukify: sparc-elf-ld not found in PATH" >&2; exit 1; }
        link_flags="-fuse-ld=$sparc_ld"
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc=sparc-elf-gcc
        ;;
    armv7)
        target=${ASTIA_TARGET:-armv7-linux-gnueabihf}
        arch_flags="-march=armv7-a -marm -mfloat-abi=soft"
        builtins_name=libclang_rt.builtins-arm.a
        link_flags=-fuse-ld=lld
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc=arm-none-eabi-gcc
        ;;
    i686)
        target=${ASTIA_TARGET:-i686-linux-gnu}
        arch_flags=-mstackrealign
        builtins_name=libclang_rt.builtins-i386.a
        link_flags=-fuse-ld=lld
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc="gcc -m32"
        ;;
    riscv64)
        target=${ASTIA_TARGET:-riscv64-unknown-elf}
        arch_flags="-march=rv64gc_zicsr_zifencei_zicntr -mabi=lp64d -mcmodel=medany -msmall-data-limit=0"
        builtins_name=libclang_rt.builtins-riscv64.a
        link_flags=-fuse-ld=lld
        pie_flag=-Wl,-pie
        softfp=
        builtins_cc=riscv64-linux-gnu-gcc
        ;;
    ppc32)
        # Link through the Linux triple so clang invokes ld.lld directly
        # instead of delegating to the host GCC; -U__linux__ keeps the
        # freestanding Astia headers on their non-Linux paths.
        target=${ASTIA_TARGET:-powerpc-linux-gnu}
        arch_flags="-m32 -mbig-endian -mno-altivec -mno-vsx -msoft-float -mabi=ibmlongdouble -U__linux__ -U__linux"
        builtins_name=libclang_rt.builtins-powerpc.a
        link_flags=-fuse-ld=lld
        pie_flag=-Wl,--no-pie
        softfp=$sysroot/lib/libsoftfp-ppc32.a
        builtins_cc=powerpc-elf-gcc
        ;;
    *)
        echo "ukify: unknown ASTIA_ARCH '$arch'" >&2
        exit 1
        ;;
esac
resource_dir=$($clang --target=$target -print-resource-dir)
builtins=$(find "$resource_dir" -name "$builtins_name" -print -quit 2>/dev/null || true)
if [ -z "$builtins" ] && [ -n "$builtins_cc" ]; then
    # shellcheck disable=SC2086
    builtins=$($builtins_cc -print-libgcc-file-name)
fi
if [ -z "$builtins" ] || [ ! -f "$builtins" ]; then
    echo "ukify: compiler builtins not found for $arch" >&2
    exit 1
fi
out=${UKIFY_BUILD:-$root/build}

if [ ! -f "$sysroot/lib/libastia_libc.a" ]; then
    echo "ukify: Astia sysroot missing: $sysroot/lib/libastia_libc.a" >&2
    exit 1
fi
if [ ! -f "$crt0" ]; then
    echo "ukify: Astia crt0 missing: $crt0" >&2
    exit 1
fi

mkdir -p "$out/obj" "$out/bin" "$out/etc"

compile_flags() {
    "$clang" --target="$target" -ffreestanding -fno-builtin -fPIE \
        -fno-stack-protector -fno-asynchronous-unwind-tables $arch_flags \
        -nostdinc -isystem "$resource_dir/include" -isystem "$sysroot/lib/include" -isystem "$sysroot/include" "$@"
}

compile_flags -I"$root/src" -c "$root/src/ukify.c" -o "$out/obj/ukify.o"
compile_flags $link_flags -nostdlib -Wl,-Bdynamic $pie_flag -Wl,-e,_start \
    -Wl,--allow-shlib-undefined \
    -Wl,--dynamic-linker=/lib/ld.astia.so -Wl,-rpath-link,"$sysroot/lib" \
    -o "$out/bin/ukify" "$crt0" "$out/obj/ukify.o" \
    "$sysroot/lib/libastiautils.so" "$sysroot/lib/libc.so" $softfp "$builtins"

printf 'built Astia ukify: %s\n' "$out/bin/ukify"

# The UKI stub is data, not a program.  A packaging build that carries one
# stages it where ukify expects to find it on the installed system.
if [ -n "${ASTIA_UKI_STUB:-}" ]; then
    if [ ! -f "$ASTIA_UKI_STUB" ]; then
        echo "ukify: UKI stub missing: $ASTIA_UKI_STUB" >&2
        exit 1
    fi

    mkdir -p "$out/lib/astia"
    cp "$ASTIA_UKI_STUB" "$out/lib/astia/uki-stub.efi"
fi

# The default ukify configuration is data too; packaging installs it under
# /etc so the tool has inputs on an installed system.
cp "$root/etc/uki.yaml" "$out/etc/uki.yaml"
