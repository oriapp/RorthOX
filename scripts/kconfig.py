#!/usr/bin/env python3
"""Synchronize Kconfig selections with make, C, NASM and shell builds."""

import argparse
import os
from pathlib import Path
import sys
import tempfile

try:
    import kconfiglib
except ImportError:
    sys.exit("error: kconfiglib 14.x is required (install python3-kconfiglib)")


def replace_if_changed(path, data):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.exists() and path.read_bytes() == data:
        return
    temp = path.with_name(path.name + ".tmp")
    temp.write_bytes(data)
    temp.replace(path)


def rendered(kconf, method):
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "output"
        getattr(kconf, method)(str(path), header="")
        return path.read_bytes()


def validate(kconf):
    for symbol in kconf.unique_defined_syms:
        node = next((node for node in symbol.nodes if node.prompt), None)
        if node is None or not node.help or not node.help.strip():
            place = symbol.nodes[0].filename + ":" + str(symbol.nodes[0].linenr)
            sys.exit(f"{place}: error: {symbol.name} needs a prompt and help")
        selected = ({0: "n", 1: "m", 2: "y"}[symbol.user_value]
                    if symbol.type in (kconfiglib.BOOL, kconfiglib.TRISTATE)
                    and isinstance(symbol.user_value, int) else symbol.user_value)
        if selected is not None and symbol.str_value != selected:
            place = symbol.nodes[0].filename + ":" + str(symbol.nodes[0].linenr)
            sys.exit(f"{place}: error: invalid value for {symbol.name}: {symbol.user_value}")
    if kconf.warnings:
        sys.exit("error: invalid Kconfig input:\n" + "\n".join(kconf.warnings))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("sync", "savedefconfig", "check-defconfig", "setconfig"))
    parser.add_argument("--build", default="build")
    parser.add_argument("--profile", default="test", choices=("test", "debug", "release"))
    parser.add_argument("argument", nargs="?")
    args = parser.parse_args()
    if kconfiglib.VERSION[0] != 14:
        sys.exit("error: kconfiglib 14.x is required")
    for name in list(os.environ):
        if name == "CONFIG_" or name.startswith("KCONFIG_"):
            del os.environ[name]
    os.environ["srctree"] = "."
    os.environ["KCONFIG_WARN_UNDEF"] = "y"
    os.environ["KCONFIG_WARN_UNDEF_ASSIGN"] = "y"
    os.environ["ARCH"] = os.environ.get("ARCH", "i686")
    kconf = kconfiglib.Kconfig("Kconfig", warn_to_stderr=False)
    config = Path(args.build) / ".config"
    defconfig = Path("configs") / (args.profile + "_defconfig")
    if args.action == "check-defconfig":
        if not args.argument:
            parser.error("check-defconfig needs a path")
        kconf.load_config(args.argument)
        validate(kconf)
        if rendered(kconf, "write_min_config") != Path(args.argument).read_bytes():
            sys.exit(f"{args.argument}: error: not in savedefconfig form")
        return
    if args.action == "setconfig":
        if not args.argument or "=" not in args.argument:
            parser.error("setconfig needs NAME=VALUE")
        if not config.exists():
            sys.exit(f"{config}: error: run make all before setconfig")
        kconf.load_config(str(config))
        name, value = args.argument.split("=", 1)
        symbol = kconf.syms.get(name.removeprefix("CONFIG_"))
        if symbol is not None and value == "y" and symbol.choice is not None:
            for other in symbol.choice.syms:
                if other is not symbol:
                    other.unset_value()
        if symbol is None or not symbol.set_value(value) or symbol.str_value != value:
            sys.exit(f"{name}: error: invalid option or value")
        validate(kconf)
        replace_if_changed(config, rendered(kconf, "write_config"))
        return
    if args.action == "savedefconfig":
        if not config.exists():
            sys.exit(f"{config}: error: no .config")
        kconf.load_config(str(config))
        validate(kconf)
        replace_if_changed(Path(args.build) / "defconfig", rendered(kconf, "write_min_config"))
        return
    if not defconfig.exists():
        sys.exit(f"{defconfig}: error: unknown profile")
    source = (config if config.exists() and config.stat().st_mtime_ns >= defconfig.stat().st_mtime_ns
              and args.profile != "release" else defconfig)
    kconf.load_config(str(source))
    validate(kconf)
    replace_if_changed(config, rendered(kconf, "write_config"))
    directory = Path(args.build) / "config"
    auto_header = directory / "autoconf.h"
    replace_if_changed(auto_header, rendered(kconf, "write_autoconf"))
    auto_header.touch()
    lines = []
    for symbol in kconf.unique_defined_syms:
        if symbol.type == kconfiglib.BOOL:
            lines.append(f"CONFIG_{symbol.name} := {symbol.str_value}\n")
        elif symbol.type == kconfiglib.INT:
            lines.append(f"CONFIG_{symbol.name} := {symbol.str_value}\n")
    auto_conf = directory / "auto.conf"
    replace_if_changed(auto_conf, "".join(lines).encode())
    # A rewritten .config may have identical selections; record the successful sync.
    auto_conf.touch()


if __name__ == "__main__":
    main()
