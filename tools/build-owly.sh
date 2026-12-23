#!/usr/bin/env bash
# Build ZeroDrop's owly package on an arm64 Debian 13 machine reached over SSH,
# with cargo (Rust 1.88 or newer) and dpkg-dev on it.
#
#   BUILD_HOST=user@host tools/build-owly.sh     # result: dist/owly_*.deb
#
# A new package needs a new RELEASE in packaging/package.sh (the last patch),
# and its version and SHA-256 in kSetupScript, src/net/radio_setup.cpp.
set -euo pipefail
: "${BUILD_HOST:?set BUILD_HOST=user@host}"
DIR="${BUILD_DIR:-zerodrop-build}"
cd "$(dirname "$0")/.."
tools/get-owly.sh
ssh -o BatchMode=yes "$BUILD_HOST" "mkdir -p '$DIR/owly/source' '$DIR/owly/out'"
rsync -a --delete --exclude .git/ --exclude /target/ owly/source/ "$BUILD_HOST:$DIR/owly/source/"
ssh -o BatchMode=yes "$BUILD_HOST" "cd '$DIR/owly' && bash -s" <<'REMOTE'
set -euo pipefail
rm -f out/*
if [ -f ~/.cargo/env ]; then . ~/.cargo/env; fi
export RUSTFLAGS="--remap-path-prefix=$HOME=/build" OUT="$PWD/out"
source/packaging/package.sh deb > out/build.log 2>&1 || { tail -40 out/build.log; exit 1; }
sha256sum out/*.deb
REMOTE
mkdir -p dist
rsync -a "$BUILD_HOST:$DIR/owly/out/*.deb" dist/
ls -la dist/owly_*.deb
