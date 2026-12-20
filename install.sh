#!/bin/sh
set -eu

REPO_URL="${SOFTSHELL_REPO:-https://git.colony.technology/softshell.git}"
INSTALL_DIR="${SOFTSHELL_DIR:-$HOME/.local/share/softshell}"
BIN_DIR="${SOFTSHELL_BIN_DIR:-$HOME/.local/bin}"

mkdir -p "$(dirname "$INSTALL_DIR")" "$BIN_DIR"

if [ -d "$INSTALL_DIR/.git" ]; then
  git -C "$INSTALL_DIR" pull --ff-only origin main
else
  git clone --depth 1 "$REPO_URL" "$INSTALL_DIR"
fi

if command -v make >/dev/null 2>&1 && command -v cc >/dev/null 2>&1 && [ -f "$INSTALL_DIR/Makefile" ]; then
  make -C "$INSTALL_DIR" native >/dev/null 2>&1 || true
fi

if [ ! -x "$INSTALL_DIR/bin/softshell" ] && command -v cc >/dev/null 2>&1 && [ -f "$INSTALL_DIR/src/softshell_core.c" ]; then
  cc -O3 -std=c11 -Wall -Wextra -Werror -ffp-contract=off -DSOFTSHELL_NATIVE_MAIN \
    "$INSTALL_DIR/src/softshell_core.c" -o "$INSTALL_DIR/bin/softshell" 2>/dev/null || true
fi

if [ -x "$INSTALL_DIR/bin/softshell" ]; then
  echo "[softshell] compiled native C11 binary -> $INSTALL_DIR/bin/softshell"
fi

chmod +x "$INSTALL_DIR/bin/softshell.mjs"
if [ -x "$INSTALL_DIR/bin/softshell" ] && ! command -v node >/dev/null 2>&1; then
  ln -sf "$INSTALL_DIR/bin/softshell" "$BIN_DIR/softshell"
else
  ln -sf "$INSTALL_DIR/bin/softshell.mjs" "$BIN_DIR/softshell"
fi

echo "[softshell] installed -> $BIN_DIR/softshell"
"$BIN_DIR/softshell" verify
