# ukify

`ukify` assembles an Astia Unified Kernel Image (UKI): the Astia EFI stub with
the kernel ELF, initrd and kernel command line appended as `.astia`, `.initrd`
and `.cmdline` PE sections. It edits the PE32+ container in place so the stub's
own sections keep their virtual addresses and bytes, and rebuilding from an
existing image replaces the payload sections instead of duplicating them.

## Configuration

`ukify` reads `/etc/uki.yaml` (override with `-c CONFIG`):

```yaml
kernel: /boot/astiakrn
initrd: /boot/initrd.cpio.zst
args:
  - --console-mirror=on
output: /boot/efi/EFI/astia/astia.efi
```

`kernel` is required and must be absolute. `initrd`, `args` (a block list) and
`output` are optional. Kernel arguments are Astia boot options (for example
`--init /sbin/init` and `--console-mirror=on|off`), not Linux kernel
parameters. The config uses the same line-oriented subset as the
daemond unit files: flat `key: value` entries, `#` comments, quoted scalars and
indented `- item` block lists. The default output path is
`/boot/efi/EFI/astia/astia.efi`.

## Stub

The EFI stub is read from `/lib/astia/uki-stub.efi`; set `UKIFY_STUB` to point
at another stub, for tests or packaging. A packaging build can pass
`ASTIA_UKI_STUB=<stub.efi>` to `build.sh` so the stub is staged under
`lib/astia/uki-stub.efi` in the build output.

## Usage

```sh
ukify [-c CONFIG] [-o OUTPUT]
ukify --help
ukify --version
```

`-o OUTPUT` overrides the `output` from the configuration. The tool is
intended for an installed or initrd system: it needs the kernel, initrd, stub
and config files, with no host objcopy step.

## Build and stage

```sh
ASTIA_SYSROOT=<sysroot> ASTIA_CRT0=<crt0.o> sh build.sh
```

`ASTIA_ARCH` selects the target: `x86_64` (default), `aarch64`, `sparc`,
`armv7`, `i686`, `riscv64` or `ppc32`. `CLANG` overrides the compiler and
`UKIFY_BUILD` the output directory (default `build/`). The build stages:

- `bin/ukify`
- `etc/uki.yaml`
- `lib/astia/uki-stub.efi` when `ASTIA_UKI_STUB` is provided

## Tests

`tests/run.sh` builds `ukify`, boots it in QEMU against the Astia kernel and
boot initrd, and checks the generated PE image and error paths. It expects an
Astia integration tree for the kernel, crt0, sysroot and initrd; see
`.github/workflows/ci.yml` for the CI invocation.
