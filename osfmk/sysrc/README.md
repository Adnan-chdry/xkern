# sysrc

A small service manager for xkern. sysrc is created as **PID 1** before the
scheduler starts. It unpacks the initramfs unit graph, runs plugins, checks
permissions and starts the requested target, then resumes the `/init` task.
It never runs synchronously from `kernel_main()`.

## Layout

```
osfmk/sysrc/
  incs/                 public headers (sysrc, service, plugin)
  units/*.service       one unit per kernel task
  units.list            unit index copied into /etc/sysrc/units
  config/               system.conf, plugins.list, permissions.conf
  loginct/users.conf    login credentials staged at /etc/loginct/users.conf
  initrd.apps           XC bundles staged into the initramfs
  osperm.table          permission codes shared with main.c
  sysmain.c             sysrc_task_main(), lifecycle
  service.c             unit parser, dependency graph, target branching
  plugin.c              hook registry (audit, perm_gate, recovery, trace,
                        xc_validate, bootargs, status)
  perm.c                permission table and policy
  syslog.c              console_log()/console_ret()
```

The generated rootfs is packed as a macOS-style newc cpio archive by
`scripts/build_initramfs.sh`: it stages `init/` and writes
`iso/boot/init.cpio`.

## Configuration

Run `make kmenuconfig` (or `make menuconfig`) for an ncurses editor with four
pages:

- **Kernel** — every `#define` in `include/kernel.config`; 0/1 values toggle
  with `SPACE`, other values are edited with `ENTER`.
- **Sysrc Units** — enable/disable entries in `units.list`.
- **Sysrc Plugins** — toggle entries in `config/plugins.list`.
- **Initrd Apps** — choose which XC examples are staged from `initrd.apps`
  (`init.app` and `second.app` are always present for sysrc units).

Press `s` to save, `b` to rebuild the customized initrd, or `i` to rebuild
the whole ISO. `build_initramfs.sh` reads `initrd.apps` directly, so saved
choices also apply to plain `make iso`.

## Unit keys

| Key | Meaning |
| --- | --- |
| `Description` | human readable label |
| `Type` | `oneshot`, `app` or `fork` |
| `ExecStart` | init command (`true`, `echo`, `app`, `spawn`, ...) |
| `After` / `Wants` / `Requires` | dependency names (space separated) |
| `Target` | `sysinit`, `basic`, `multi-user`, `graphical`, `rescue` |
| `ConditionHardware` | `usb`, `ps2`, `serial`, `gui`, `always`, `never` |
| `ConditionBootArg` | GRUB argument that must be present |
| `ConditionFile` | initramfs file that must exist |
| `ConditionPerm` / `Perm` | permission code from `osperm.table` |
| `OnFailure` | service started when this one fails |

`Requires` is mandatory; `Wants` and `After` are ordering hints. Cycles are
detected and reported through the `recovery` plugin.

## Login control

`loginct.service` gates the login path at boot: it requires
`/etc/loginct/users.conf` and keyboard/app permissions. The interactive
`/Applications/loginct.app` is started by `/init` on console 2 (where
keyboard input works), not by the unit, which would run on the log console.

The credential file is one `username=password` pair per line. It is plaintext
in the initramfs and replaces the hardcoded password previously in
`shell.xc`. `loginct.app` allows three attempts, records the successful user
for `std.whoami()`, then spawns `shell.app` with `std.app()`. Password input
uses `std.inpass()`, which suppresses keyboard echo.

## Plugins

Plugins register hooks: `BOOT`, `PRE_START`, `POST_START`, `FAILURE`,
`SHUTDOWN`. Built-ins are:

| Plugin | Purpose |
| --- | --- |
| `audit` | logs each unit transition |
| `perm_gate` | enforces `Perm=` before `ExecStart` |
| `recovery` | branches to the rescue target on failure |
| `trace` | TSC timing for units and the whole graph |
| `xc_validate` | verifies `Type=app` units point at a valid XA bundle |
| `bootargs` | reads `sysrc-debug` from the GRUB command line |
| `status` | prints unit counts and the final unit state dump |

Enable or disable them in `/etc/sysrc/plugins.list`. A hook returning a
negative value vetoes the transition.

## Config helpers

`bsd/filesystems/configfs.c` provides `check_line()`, `check_line_copy()`,
`check_config()`, `check_specific()` and `config_foreach_line()`. Bare file
names are resolved as `<name>`, `/<name>`, `/etc/<name>` and
`/etc/sysrc/<name>`, so a unit containing `header=/etc/config.conf` can be
queried with `check_line("config", "header")`.
