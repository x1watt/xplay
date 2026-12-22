#!/bin/sh
# xplay one-line installer and updater.
#
# Install:
#   curl -fsSL https://raw.githubusercontent.com/x1watt/xplay/main/install.sh | sh
#
# Update to the newest version: run the same line again.  The installer
# downloads the source, rebuilds and reinstalls in one step and skips the
# build when the installed copy is already current.
#
# Everything is installed into $HOME/.local without root permissions.
# Override the location with XPLAY_PREFIX, the source checkout with
# XPLAY_SRC_DIR, and the repository with XPLAY_REPO_URL.

set -eu

REPO_URL="${XPLAY_REPO_URL:-https://github.com/x1watt/xplay.git}"
BRANCH="${XPLAY_BRANCH:-main}"
SRC_DIR="${XPLAY_SRC_DIR:-$HOME/.local/src/xplay}"
PREFIX="${XPLAY_PREFIX:-$HOME/.local}"
BUILD_DIR="$SRC_DIR/build"
REV_FILE="$BUILD_DIR/.xplay-rev"

say() { printf '%s\n' "$*"; }
die() { printf 'xplay-install: error: %s\n' "$*" >&2; exit 1; }

UNAME_S=$(uname -s)
case "$UNAME_S" in
  Linux)  OS_NAME=Linux ;;
  Darwin) OS_NAME=macOS ;;
  *) die "unsupported OS: $UNAME_S (Linux and macOS are supported)" ;;
esac

missing=""
for tool in git cmake make cc c++; do
  command -v "$tool" >/dev/null 2>&1 || missing="$missing $tool"
done
if [ -n "$missing" ]; then
  say "Missing tools:$missing"
  if [ "$OS_NAME" = Linux ]; then
    if command -v apt-get >/dev/null 2>&1; then
      say "Install them with:"
      say "  sudo apt-get update && sudo apt-get install -y git cmake build-essential"
    elif command -v dnf >/dev/null 2>&1; then
      say "Install them with:"
      say "  sudo dnf install -y git cmake gcc-c++ make"
    elif command -v pacman >/dev/null 2>&1; then
      say "Install them with:"
      say "  sudo pacman -S --needed git cmake base-devel"
    fi
  else
    say "Install the Xcode command line tools with:"
    say "  xcode-select --install"
    say "Then install cmake, for example with Homebrew:"
    say "  brew install cmake"
  fi
  exit 1
fi

NEW_REV=""
OLD_REV=""
if [ -d "$SRC_DIR/.git" ]; then
  say "Checking for updates..."
  if ! git -C "$SRC_DIR" fetch --depth 1 origin "$BRANCH"; then
    die "git fetch failed in $SRC_DIR (network problem?)"
  fi
  NEW_REV=$(git -C "$SRC_DIR" rev-parse FETCH_HEAD)
  OLD_REV=$(git -C "$SRC_DIR" rev-parse HEAD)
fi

if [ -n "$NEW_REV" ] && [ "$NEW_REV" = "$OLD_REV" ] &&
   [ -f "$REV_FILE" ] && [ "$(cat "$REV_FILE" 2>/dev/null)" = "$NEW_REV" ] &&
   [ -x "$PREFIX/bin/xplay" ]; then
  say "xplay is already up to date."
  "$PREFIX/bin/xplay" -V || true
  exit 0
fi

if [ -n "$NEW_REV" ]; then
  say "New version found, updating source to $NEW_REV..."
  git -C "$SRC_DIR" reset --hard "$NEW_REV" >/dev/null 2>&1 ||
    die "git reset failed in $SRC_DIR (remove the directory and retry)"
else
  say "Downloading xplay source..."
  if ! git clone --depth 1 --branch "$BRANCH" "$REPO_URL" "$SRC_DIR"; then
    die "git clone failed (network problem?)"
  fi
  NEW_REV=$(git -C "$SRC_DIR" rev-parse HEAD)
fi

say "Configuring and building xplay (this compiles all bundled codecs and can take a few minutes)..."
cmake -S "$SRC_DIR" -B "$BUILD_DIR" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$PREFIX" ||
  die "cmake configure failed"
cmake --build "$BUILD_DIR" --parallel ||
  die "cmake build failed"
cmake --install "$BUILD_DIR" ||
  die "cmake install failed"
printf '%s\n' "$NEW_REV" > "$REV_FILE"

say "Installed xplay to $PREFIX/bin/xplay"
"$PREFIX/bin/xplay" -V || true

case ":$PATH:" in
  *":$PREFIX/bin:"*) ;;
  *) say "Add it to your PATH with:"
     say "  export PATH=\"$PREFIX/bin:\$PATH\"" ;;
esac
say "Run this installer again at any time to update xplay to the newest version."
