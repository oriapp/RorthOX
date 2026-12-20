#!/usr/bin/env bash
#
# The rules of the `worm` game (programs/worm/worm_game.c): the start, steps and turns (a turn straight
# back is ignored), growing on food, the four walls and the worm's own body ending the game (the cell
# its tail leaves in the same step is free), food never placed on the worm, and 10,000 seeded steps.
#
# Host check only (no QEMU): scripts/tests/host/worm-game.c builds the real worm_game.c on its own (no
# library code) with the sanitizers on and checks it against a model of the worm as a list of cells
# written in the check. The QEMU side (quitting with q, a game that ends by itself) is worm.sh.
#
# Env: HOST_CC=cc

set -euo pipefail
cd "$(dirname "$0")/../.."
. ./scripts/qemu-lib.sh

host_begin worm-game programs/worm/worm_game.c
echo "worm-game: host check"
host_check worm-game $HOST_UBSAN -I programs/worm -- scripts/tests/host/worm-game.c programs/worm/worm_game.c --
host_cases "host check" checks moves reverse growth wall self food model
host_end
