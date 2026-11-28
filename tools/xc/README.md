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
python3 tools/xc/xc-tool.py deploy Example.app --root init
```

To build a new initramfs after staging, use the real GNU `cpio` builder:

```sh
make test-initrd   # stages test/initrd and writes test/initrd.cpio
make iso           # stages init and writes iso/boot/init.cpio
```

## Language

Functions may return `int` (the default) or `string`; locals use `int` or
`string`. Source constructs are arithmetic, comparisons, `&&`/`||`,
`if`/`else`, `while`, `return`, function calls, string literals and the
following builtins:

| Builtin | Result | Description |
| --- | --- | --- |
| `std.out(value)` | `int` | print an integer or string with a newline |
| `std.outs(str)` | `int` | print a string with a newline |
| `std.in([prompt])` | `int` | real console input, parsed as an integer |
| `std.ins([prompt])` | `string` | real console input, one whole line |
| `std.inpass([prompt])` | `string` | console input with keyboard echo off |
| `std.streq(a, b)` | `int` | compare two strings |
| `std.auth(user, pass)` | `int` | 1 if `/etc/loginct/users.conf` matches |
| `std.setuser(user)` | `int` | set the session user reported by `std.whoami()` |
| `std.argc(line)` | `int` | count shell-style tokens in a line |
| `std.arg(line, n)` | `string` | get token `n` from a line |
| `std.tail(line, n)` | `string` | get tokens from `n` to the end |
| `std.ls([path])` | `int` | list a boot-ramfs directory |
| `std.cat(path)` | `int` | print a boot-ramfs file |
| `std.cd([path])` | `int` | change the shell working directory |
| `std.pwd()` | `string` | current working directory |
| `std.uname()` | `string` | kernel release and architecture |
| `std.whoami()` | `string` | current user |
| `std.echo(str)` | `int` | alias for `std.outs(str)` |
| `std.exit([status])` | `int` | stop the VM |

`main()` must be `int main()` with no parameters. The staged
`/Applications/shell.app` uses these builtins for real Unix-style commands
(`help`, `ls`, `cd`, `pwd`, `cat`, `echo`, `uname`, `whoami`, `apps`, `exit`).
`std.app(path)` / `std.run(path)` spawn another bundle in a new task and
return its pid (or -1). The staged `/Applications/loginct.app` uses the
login builtins to authenticate before spawning the shell.
