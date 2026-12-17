# Development style

Use the root `.editorconfig` for line endings and indentation: LF, a final newline, four spaces in C and Kconfig files, and tabs in Makefiles and Kbuild. Keep existing code as it is unless the line needs to change.

C and header files use `.clang-format` with clang-format-18: four-space indentation, Allman braces, no one-line functions or `if` statements, no column limit, and no include reordering. Before committing, inspect changed lines with `git clang-format-18 --diff --extensions c,h HEAD`. To apply formatting to those lines, run `git clang-format-18 --extensions c,h HEAD`, then review the diff. The style check does not require reformatting untouched lines.

CI checks C and header lines changed since the selected base revision. Locally, after committing, run `./scripts/check-format.sh <base-revision>` to check the same revision range. A missing formatting tool causes the check to exit 77; CI treats that as a failure. The check is skipped with a notice if CI cannot determine a base revision.
