#!/usr/bin/env bash
# Fork-local (HelaFaye/FEX): install a pinned llvm-mingw release at the path
# the upstream self-hosted MinGW runners use ($HOME/llvm-mingw/build), on a
# GitHub-hosted ARM64 runner. The release asset is verified by SHA-256.
set -uo pipefail

version=20261202
case "$(uname -m)" in
  aarch64)
    asset="llvm-mingw-$version-ucrt-ubuntu-22.04-aarch64.tar.xz"
    sha256=b2cf20bc5e8ca2a1c9a15b4d060ab8de51cde47df4c98dd3eb4e7fab755bf4b7 ;;
  *)
    echo "no pinned llvm-mingw asset for $(uname -m)" >&2
    exit 1 ;;
esac

dest="$HOME/llvm-mingw/build"
tmp="$(mktemp -d)"
curl -fL --retry 5 --retry-delay 10 -o "$tmp/$asset" \
  "https://github.com/mstorsjo/llvm-mingw/releases/download/$version/$asset" || exit 1
echo "$sha256  $tmp/$asset" | sha256sum -c - || exit 1
rm -rf "$dest" && mkdir -p "$dest" || exit 1
tar -xJf "$tmp/$asset" -C "$dest" --strip-components=1 || exit 1
rm -rf "$tmp"
"$dest/bin/aarch64-w64-mingw32-clang" --version | head -n 1
test -x "$dest/bin/arm64ec-w64-mingw32-clang" || exit 1
