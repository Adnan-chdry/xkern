# XC and XKERN apps

XC compiles to XA v2 bytecode, executed by the kernel VM in `osfmk/os.d/xvm`.
The Linux tool creates app bundles with the layout expected by the kernel:

```text
Example.app/
  config.conf
  src/main.xc
  src/main.xa
```

## Quick start

```sh
python3 tools/xc/xc-tool.py new Example
python3 tools/xc/xc-tool.py build Example.app
python3 tools/xc/xc-tool.py check Example.app
python3 tools/xc/xc-tool.py package Example.app
python3 tools/xc/xc-tool.py deploy Example.app --root initrd_stage
```

To build a new initramfs after staging:

```sh
python3 tools/xc/xc-tool.py deploy Example.app --root initrd_stage \
  --cpio iso/boot/init.cpio
```

The app entry is selected with `main=src/main.xa` in `config.conf`. Supported
source constructs are `func`/`int` functions, integer parameters and locals,
integer and string literals, arithmetic and comparisons, calls, `if`/`else`,
`while`, `return`, and `std.out(value)`. `main()` must have no parameters.