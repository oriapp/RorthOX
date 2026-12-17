#!/usr/bin/env bash
# Kernel build graph checks in a disposable tracked-file copy. No QEMU.
set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh
OUT=${RORTHOX_TEST_ROOT:-build/tests}/kbuild
rm -rf "$OUT"
mkdir -p "$OUT"
OUT=$(cd "$OUT" && pwd)
TREE="$OUT/tree"
mkdir -p "$TREE"
git ls-files -z | tar --null -T - -cf - | tar -xf - -C "$TREE"
TREE=$(cd "$TREE" && pwd)
RESULTS="$OUT/results.txt"
: > "$RESULTS"
record() { printf '%s\n' "$1" >> "$RESULTS"; }
mk() { (cd "$TREE" && env -u MAKEFLAGS -u MFLAGS -u MAKELEVEL -u MAKEOVERRIDES make -s -j4 "$@") > "$OUT/make.log" 2>&1; }
objects() { find "$TREE/build" -name '*.o' ! -name kernelfull.o -printf '%P\n' | sort; }
# Compare mtimes in nanoseconds rather than the human-readable recipe output.
snapshot() { find "$TREE/build" -name '*.o' ! -name kernelfull.o -printf '%P %T@\n' | sort > "$OUT/$1"; }
read_files() { (cd "$TREE" && make -s --eval 'kbuild-files: ; @echo $(FILES)' kbuild-files); }
read_program_sources() { (cd "$TREE" && make -s --eval 'kbuild-sources: ; @echo $(PROG_C_SOURCES)' kbuild-sources); }
if ! mk all; then cat "$OUT/make.log"; exit 1; fi
snapshot baseline
cp "$TREE/bin/kernel.bin" "$OUT/kernel.first"
first=$(stat -c '%Y %y' "$TREE/bin/kernel.bin" "$TREE/bin/os.bin")
if mk all; then
    snapshot noop
    [ "$first" = "$(stat -c '%Y %y' "$TREE/bin/kernel.bin" "$TREE/bin/os.bin")" ] &&
        cmp -s "$OUT/baseline" "$OUT/noop" && record 'no-op'
fi
check "a no-op make retains object and image timestamps" "$RESULTS" 'no-op' line

if mk KCFLAGS=-DKBUILD_PROBE all; then
    snapshot flags
    # Assembly is unaffected by C-only options; every C object must rebuild.
    python3 - "$OUT/baseline" "$OUT/flags" "$TREE" <<'PY' && record 'flags changed'
from pathlib import Path
import sys
old = dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new = dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert set(old) == set(new)
for obj in old:
    if obj.endswith('.asm.o'):
        assert old[obj] == new[obj], obj
    else:
        assert old[obj] != new[obj], obj
PY
fi
check "KCFLAGS rebuilds every C object and no assembly object" "$RESULTS" 'flags changed' line
if mk all && cmp -s "$TREE/bin/kernel.bin" "$OUT/kernel.first"; then
    snapshot restored
    python3 - "$OUT/baseline" "$OUT/restored" <<'PY' && record 'flags restored'
from pathlib import Path
import sys
old = dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new = dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert all(old[k] != new[k] for k in old if not k.endswith('.asm.o'))
PY
fi
check "removing KCFLAGS rebuilds all C objects" "$RESULTS" 'flags restored' line

# An isolated local flag must affect only its own object, then link the image.
cat > "$TREE/kernel/probe.h" <<'C'
#define KBUILD_PROBE_VALUE 7
int kbuild_probe_symbol(void);
C
cat > "$TREE/kernel/probe.c" <<'C'
#include "probe.h"
int kbuild_probe_symbol(void) { return KBUILD_PROBE_VALUE; }
C
printf '\nobj-y += probe.o\nCFLAGS_probe.o := -DKBUILD_LOCAL=1\n' >> "$TREE/kernel/Kbuild"
if mk all; then
    snapshot probe_base
    sed -i 's/-DKBUILD_LOCAL=1/-DKBUILD_LOCAL=2/' "$TREE/kernel/Kbuild"
    if mk all; then
        snapshot probe_flags
        python3 - "$OUT/probe_base" "$OUT/probe_flags" <<'PY' && record 'local flag'
from pathlib import Path
import sys
old=dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new=dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert [name for name in old if old[name]!=new[name]] == ['probe.o']
PY
    fi
fi
check "one object's flags rebuild only that object" "$RESULTS" 'local flag' line

# Same basename in two directories must not share local flags.
snapshot before_scope
printf '\nCFLAGS_process.o := -DKBUILD_SCOPED\n' >> "$TREE/kernel/task/Kbuild"
if mk all; then
    snapshot after_scope
    python3 - "$OUT/before_scope" "$OUT/after_scope" <<'PY' && record 'directory flag'
from pathlib import Path
import sys
old=dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new=dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert [name for name in old if old[name]!=new[name]] == ['task/process.o']
PY
fi
check "directory-local CFLAGS do not affect a same-name object elsewhere" "$RESULTS" 'directory flag' line

# Headers are rebuilt according to the depfiles, not a global rebuild.
snapshot before_header
touch "$TREE/kernel/probe.h"
if mk all; then
    snapshot after_header
    python3 - "$OUT/before_header" "$OUT/after_header" <<'PY' && record 'header'
from pathlib import Path
import sys
old=dict(line.split(' ',1) for line in Path(sys.argv[1]).read_text().splitlines())
new=dict(line.split(' ',1) for line in Path(sys.argv[2]).read_text().splitlines())
assert [name for name in old if old[name]!=new[name]] == ['probe.o']
PY
fi
check "touching a header rebuilds its depfile consumers" "$RESULTS" 'header' line

# NASM -MD does not list %include files: the explicit prerequisite must do it.
snapshot before_asm
touch "$TREE/build/config/rorthox-config.inc"
if mk all; then
    snapshot after_asm
    python3 - "$OUT/before_asm" "$OUT/after_asm" <<'PY' && record 'asm include'
from pathlib import Path
import sys
old=dict(line.split(' ',1) for line in Path(sys.argv[1]).read_text().splitlines())
new=dict(line.split(' ',1) for line in Path(sys.argv[2]).read_text().splitlines())
assert {name for name in old if old[name]!=new[name]} == {name for name in old if name.endswith('.asm.o')}
PY
fi
check "touching the assembly config rebuilds its include consumers" "$RESULTS" 'asm include' line

# A newly listed object must be linked into the image.
if mk all; then
    i686-elf-nm "$TREE/build/kernel.elf" > "$OUT/kernel-nm.txt"
    if grep -q ' T kbuild_probe_symbol$' "$OUT/kernel-nm.txt"; then record 'new object'; fi
fi
check "a new Kbuild entry links its source" "$RESULTS" 'new object' line

# Unrelated fixture commands and objects removed from FILES must not leak into the database.
mkdir -p "$TREE/build/tests/kbuild"
printf '%s\n' 'savedcmd_build/tests/kbuild/stale.o := cc -c ./kernel/stale.c -o build/tests/kbuild/stale.o' > "$TREE/build/tests/kbuild/.stale.o.cmd"
if mk all && python3 - "$TREE/build/compile_commands.json" "$(read_files)" "$(read_program_sources)" <<'PY'
import json,sys
entries=json.load(open(sys.argv[1]))
objects=[p for p in sys.argv[2].split() if p.endswith('.o') and not p.endswith('.asm.o')]
expected={'./kernel/'+p.removeprefix('build/').removesuffix('.o')+'.c' for p in objects}
expected.update(sys.argv[3].split())
files={e['file'] for e in entries}
assert len(entries)==len(objects)+len(sys.argv[3].split()) and files==expected,(files^expected)
assert all(e.get('directory') and e.get('command') for e in entries)
PY
then record 'compile database'; fi
check "the compilation database describes only current C sources" "$RESULTS" 'compile database' line
# A new manifest is sufficient to build and optionally install a program.
mkdir -p "$TREE/programs/probe"
cat > "$TREE/programs/probe/probe.c" <<'C'
int main(void) { return 0; }
C
printf 'prog-y := probe\nprobe-y := probe.o\nimage := test\n' > "$TREE/programs/probe/Kbuild"
if mk all && test -f "$TREE/programs/probe/build/probe.elf" &&
    ! mdir -i "$TREE/bin/os.bin" ::probe.elf > /dev/null 2>&1; then
    record 'test manifest'
fi
check "a test manifest builds an ELF outside the shipped image" "$RESULTS" 'test manifest' line
sed -i 's/image := test/image := main/' "$TREE/programs/probe/Kbuild"
if mk all && mdir -i "$TREE/bin/os.bin" ::probe.elf > /dev/null 2>&1 &&
    mattrib -i "$TREE/bin/os.bin" ::probe.elf | grep -Eq 'R'; then
    record 'main manifest'
fi
check "a main manifest installs a read-only ELF" "$RESULTS" 'main manifest' line

# Rebuild two tracked copies with the same source timestamps. One path uses
# serial make, the other uses parallel make; the manifest fixes image order.
cp -a "$TREE" "$OUT/serial"
SERIAL="$OUT/serial"
(cd "$SERIAL" && make -s clean > /dev/null && make -s -j1 all > "$OUT/serial.log" 2>&1)
(cd "$TREE" && make -s clean > /dev/null && make -s -j16 all > "$OUT/parallel.log" 2>&1)
if cmp -s "$SERIAL/bin/os.bin" "$TREE/bin/os.bin"; then record 'parallel image'; fi
check "parallel and serial builds make the same disk image" "$RESULTS" 'parallel image' line

# The debug prefix map must leave both the executable and debug info
# independent of the absolute directory holding the source tree.
cp -a "$TREE" "$OUT/other-path"
OTHER="$OUT/other-path"
(cd "$OTHER" && make -s clean > /dev/null && make -s -j16 all > "$OUT/path.log" 2>&1)
if cmp -s "$OTHER/bin/os.bin" "$TREE/bin/os.bin" &&
    cmp -s "$OTHER/bin/kernel.bin" "$TREE/bin/kernel.bin"; then
    record 'path independent'
fi
check "two source paths build identical disk and loaded kernel bytes" "$RESULTS" 'path independent' line

# A missing program build include must fail rather than silently making an empty image.
mv "$TREE/scripts/Makefile.prog" "$TREE/scripts/Makefile.prog.tmp"
if ! mk all; then record 'missing program rules'; fi
mv "$TREE/scripts/Makefile.prog.tmp" "$TREE/scripts/Makefile.prog"
check "missing program build rules stop make" "$RESULTS" 'missing program rules' line

printf 'prog-y := probe other\nprobe-y := probe.o\nimage := main\n' > "$TREE/programs/probe/Kbuild"
if ! mk all; then record 'invalid program name'; fi
check "a manifest cannot name an extra program" "$RESULTS" 'invalid program name' line
printf 'prog-y := probe\nprobe-y := probe.o\nprobe.o-src := $(srctree)/programs/probe/probe.c\nimage := main\n' > "$TREE/programs/probe/Kbuild"
if mk all; then record 'absolute program source'; fi
check "a source prefixed with srctree builds in its own directory" "$RESULTS" 'absolute program source' line

# Changing Kconfig's optimization choice must invalidate the C command stamps,
# preserve assembly objects, and restore the original image on switching back.
if mk all; then
    snapshot opt_base
    find "$TREE/programs" -name '*.o' -printf '%P %T@\n' | sort > "$OUT/opt-program-base"
    cp "$TREE/bin/kernel.bin" "$OUT/opt-base.bin"
    (cd "$TREE" && python3 scripts/kconfig.py setconfig CC_OPTIMIZE_FOR_PERFORMANCE=y --build build)
    if mk all; then
        snapshot opt_o2
        find "$TREE/programs" -name '*.o' -printf '%P %T@\n' | sort > "$OUT/opt-program-o2"
        python3 - "$OUT/opt_base" "$OUT/opt_o2" <<'PY' && record 'opt rebuild'
from pathlib import Path
import sys
old = dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new = dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert set(old) == set(new)
assert all(old[k] != new[k] for k in old if not k.endswith('.asm.o'))
PY
        python3 - "$OUT/opt-program-base" "$OUT/opt-program-o2" <<'PY' && record 'opt program rebuild'
from pathlib import Path
import sys
old = dict(line.split(' ', 1) for line in Path(sys.argv[1]).read_text().splitlines())
new = dict(line.split(' ', 1) for line in Path(sys.argv[2]).read_text().splitlines())
assert old and set(old) == set(new)
assert all(old[k] != new[k] for k in old if not k.endswith('.asm.o'))
PY
        if ! cmp -s "$TREE/bin/kernel.bin" "$OUT/opt-base.bin" &&
            grep -qx 'RORTHOX_OPT_LEVEL=2' "$TREE/build/config/rorthox-config.env"; then record 'opt changed'; fi
    fi
    (cd "$TREE" && python3 scripts/kconfig.py setconfig CC_OPTIMIZE_NONE=y --build build)
    if mk all && cmp -s "$TREE/bin/kernel.bin" "$OUT/opt-base.bin" &&
        grep -qx 'RORTHOX_OPT_LEVEL=0' "$TREE/build/config/rorthox-config.env"; then record 'opt restored'; fi
fi
check "switching to -O2 rebuilds C objects" "$RESULTS" 'opt rebuild' line
check "switching to -O2 rebuilds program C objects" "$RESULTS" 'opt program rebuild' line
check "switching to -O2 changes the image and exported level" "$RESULTS" 'opt changed' line
check "switching back restores unoptimized loaded kernel bytes" "$RESULTS" 'opt restored' line

if mk clean; then
    preserved=1
    while IFS= read -r keep; do
        if [ ! -f "$TREE/$keep" ]; then preserved=0; break; fi
    done < <(git ls-files 'programs/**/build/.keep')
    if [ "$preserved" -eq 1 ] &&
        [ -z "$(cd "$TREE" && find programs -path 'programs/*/build/*' ! -name .keep -print -quit)" ] &&
        [ ! -e "$TREE/programs/stdlib/stdlib.elf" ]; then
        record 'program clean'
    fi
fi
check "clean keeps tracked placeholders and removes program objects" "$RESULTS" 'program clean' line

tap_end kbuild
