#!/usr/bin/env python3
"""Create and prepare XC .app bundles for XKERN deployment."""

import argparse
import pathlib
import shutil
import struct
import sys
import zipfile

from xc import CompileError, compile_source

MAGIC = b"XA\x02\x00"
DEFAULT_SOURCE = """func main() {
    std.out(42);
    return 0;
}
"""
DEFAULT_CONFIG = "main=src/main.xa\nmode=console\n"


def app_source(app):
    for candidate in (app / "src" / "main.xc", app / "main.xc"):
        if candidate.is_file():
            return candidate
    raise ValueError(f"no XC source found under {app} (expected src/main.xc)")


def app_main_path(app):
    config = app / "config.conf"
    relative = "src/main.xa"
    if config.is_file():
        for line in config.read_text(encoding="utf-8").splitlines():
            line = line.strip()
            if line and not line.startswith("#") and "=" in line:
                key, value = (part.strip() for part in line.split("=", 1))
                if key == "main":
                    relative = value.lstrip("/") if value.startswith("/") else value
                    break
    target = (app / relative).resolve()
    if not target.is_relative_to(app.resolve()):
        raise ValueError("configured main path escapes the app bundle")
    return target


def command_new(args):
    name = args.name if args.name.endswith(".app") else f"{args.name}.app"
    app = (args.output / name).resolve()
    if app.exists() and not args.force:
        raise ValueError(f"{app} already exists (use --force to replace it)")
    if app.exists():
        shutil.rmtree(app)
    (app / "src").mkdir(parents=True)
    (app / "src" / "main.xc").write_text(DEFAULT_SOURCE, encoding="utf-8")
    (app / "config.conf").write_text(DEFAULT_CONFIG, encoding="utf-8")
    (app / "README.md").write_text(
        f"# {app.stem}\n\nBuild with `xc-tool.py build {app}`.\n",
        encoding="utf-8")
    print(app)


def command_build(args):
    app = args.app.resolve()
    source = app_source(app)
    output = app / "src" / "main.xa"
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(compile_source(source.read_text(encoding="utf-8")))
    if not (app / "config.conf").exists():
        (app / "config.conf").write_text(DEFAULT_CONFIG, encoding="utf-8")
    print(f"built {output} ({output.stat().st_size} bytes)")


def command_check(args):
    app = args.app.resolve()
    config = app / "config.conf"
    if not config.is_file():
        raise ValueError(f"missing {config}")
    main = app_main_path(app)
    if not main.is_file():
        raise ValueError(f"configured entry does not exist: {main}")
    image = main.read_bytes()
    if not image.startswith(MAGIC):
        raise ValueError(f"{main} is not an XA v2 image")
    print(f"valid XKERN app: {app} -> {main.relative_to(app)}")


def command_package(args):
    command_check(argparse.Namespace(app=args.app))
    app = args.app.resolve()
    output = args.output or app.with_suffix(".xapp")
    output.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(output, "w", zipfile.ZIP_DEFLATED) as archive:
        for path in sorted(app.rglob("*")):
            if path.is_file():
                archive.write(path, pathlib.Path(app.name) / path.relative_to(app))
    print(f"packaged {output}")


def cpio_newc(root, output):
    entries = [root]
    entries.extend(sorted(p for p in root.rglob("*") if p.is_dir()))
    entries.extend(sorted(p for p in root.rglob("*") if p.is_file()))
    with output.open("wb") as archive:
        ino = 1
        for path in entries:
            relative = path.relative_to(root).as_posix()
            name = "." if relative == "." else relative
            encoded_name = name.encode() + b"\0"
            is_dir = path.is_dir()
            data = b"" if is_dir else path.read_bytes()
            mode = (0o040755 if is_dir else 0o100644)
            fields = (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0,
                      len(encoded_name), 0)
            archive.write(b"070701" + b"".join(f"{n:08x}".encode() for n in fields))
            archive.write(encoded_name)
            archive.write(b"\0" * ((-archive.tell()) % 4))
            archive.write(data)
            archive.write(b"\0" * ((-archive.tell()) % 4))
            ino += 1
        trailer = b"TRAILER!!!\0"
        fields = (ino, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, len(trailer), 0)
        archive.write(b"070701" + b"".join(f"{n:08x}".encode() for n in fields))
        archive.write(trailer)
        archive.write(b"\0" * ((-archive.tell()) % 4))


def command_deploy(args):
    app = args.app.resolve()
    command_check(argparse.Namespace(app=app))
    root = args.root.resolve()
    destination = root / "Applications" / app.name
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists():
        if not args.force:
            raise ValueError(f"deployment destination exists: {destination}")
        shutil.rmtree(destination)
    shutil.copytree(app, destination)
    print(f"staged {destination}")
    if args.cpio:
        args.cpio.parent.mkdir(parents=True, exist_ok=True)
        cpio_newc(root, args.cpio)
        print(f"wrote {args.cpio}")


def main(argv=None):
    parser = argparse.ArgumentParser(prog="xc-tool", description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)

    new = commands.add_parser("new", help="create a starter .app project")
    new.add_argument("name")
    new.add_argument("-o", "--output", type=pathlib.Path, default=pathlib.Path.cwd())
    new.add_argument("--force", action="store_true")
    new.set_defaults(func=command_new)

    build = commands.add_parser("build", help="compile XC source in an app")
    build.add_argument("app", type=pathlib.Path)
    build.set_defaults(func=command_build)

    check = commands.add_parser("check", help="validate an app bundle")
    check.add_argument("app", type=pathlib.Path)
    check.set_defaults(func=command_check)

    package = commands.add_parser("package", help="create a portable .xapp archive")
    package.add_argument("app", type=pathlib.Path)
    package.add_argument("-o", "--output", type=pathlib.Path)
    package.set_defaults(func=command_package)

    deploy = commands.add_parser("deploy", help="stage an app in an initramfs root")
    deploy.add_argument("app", type=pathlib.Path)
    deploy.add_argument("--root", required=True, type=pathlib.Path)
    deploy.add_argument("--cpio", type=pathlib.Path,
                        help="also create a newc archive of the entire root")
    deploy.add_argument("--force", action="store_true")
    deploy.set_defaults(func=command_deploy)

    args = parser.parse_args(argv)
    try:
        args.func(args)
    except (OSError, ValueError, CompileError, UnicodeError) as exc:
        print(f"xc-tool: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())