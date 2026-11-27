# sysrc

A small systemd-style service manager for xkern. It runs from
`kernel_main()` (via `takeover()`) after the initramfs is unpacked and before
the initram getty boots the scheduler.

## Layout

```
osfmk/sysrc/
  incs/                 public headers (sysrc, service, plugin)
  units/*.service       one unit per kernel task
  units.list            unit index copied into /etc/systemd/system
  config/               system.conf, plugins.list, permissions.conf
  osperm.table          permission codes shared with main.c
  sysmain.c             takeover(), lifecycle
  service.c             unit parser, dependency graph, target branching
  plugin.c              hook registry (audit, perm_gate, recovery)
  perm.c                permission table and policy
  syslog.c              console_log()/console_ret()
```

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

## Plugins

Plugins register hooks: `BOOT`, `PRE_START`, `POST_START`, `FAILURE`,
`SHUTDOWN`. Built-ins are `audit`, `perm_gate` and `recovery`; enable or
disable them in `/etc/sysrc/plugins.list`. A hook returning a negative value
vetoes the transition.

## Config helpers

`bsd/filesystems/configfs.c` provides `check_line()`, `check_line_copy()`,
`check_config()`, `check_specific()` and `config_foreach_line()`. Bare file
names are resolved as `<name>`, `/<name>`, `/etc/<name>` and
`/etc/sysrc/<name>`, so a unit containing `header=/etc/config.conf` can be
queried with `check_line("config", "header")`.
