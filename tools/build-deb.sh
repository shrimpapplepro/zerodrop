#!/usr/bin/env bash
# Build the .deb natively on an arm64 Debian 13 machine (a Raspberry Pi 4 or 5,
# say) reached over SSH, with cargo (Rust 1.88 or newer) and Docker on it.
#
#   BUILD_HOST=user@host tools/build-deb.sh     # result: dist/*.deb
#
# BUILD_DIR is the folder used there, under the home folder.
set -euo pipefail
: "${BUILD_HOST:?set BUILD_HOST=user@host}"
DIR="${BUILD_DIR:-zerodrop-build}"
cd "$(dirname "$0")/.."
tools/get-owly.sh
ssh -o BatchMode=yes "$BUILD_HOST" "mkdir -p '$DIR'"
rsync -a --delete --exclude /build/ --exclude /.cache/ --exclude .git/ --exclude /daemon/target/ \
    --exclude /dist/ --exclude .DS_Store --exclude /owly/out/ \
    --exclude /owly/source/target/ ./ "$BUILD_HOST:$DIR/"
# The daemon and the UI don't need each other until packaging.
ssh -o BatchMode=yes "$BUILD_HOST" "cd '$DIR' && bash -s" <<'REMOTE'
set -euo pipefail
rm -rf dist; mkdir -p dist
(
    cd daemon
    if [ -f ~/.cargo/env ]; then . ~/.cargo/env; fi
    export RUSTFLAGS="--remap-path-prefix=$HOME=/build"
    cargo build --release --locked > ../dist/daemon.log 2>&1
) & daemon=$!
docker build -q -t zerodrop-build -f tools/Dockerfile.build tools > /dev/null
in_image() { docker run --rm -v "$PWD":/src -w /src -u "$(id -u):$(id -g)" -e HOME=/tmp -e TMPDIR=/tmp zerodrop-build bash -c "$1"; }
ui=0
# Configured once: a second configure would compile LVGL again.
in_image 'cmake --preset cp0-native -DCM0_SDK_ROOT=/ -U "APP_*" -DZERODROP_DAEMON_BINARY=/src/daemon/target/release/zerodrop-daemon &&
    cmake --build --preset cp0-native-rel --target zerodrop_core zerodrop_view' \
    > dist/ui.log 2>&1 || ui=1
wait $daemon || { tail -40 dist/daemon.log; exit 1; }
[ $ui = 0 ] || { grep -E "error|FAILED" dist/ui.log | head -30 || true; tail -15 dist/ui.log; exit 1; }
grep -E "^warning" dist/daemon.log || true
in_image 'cmake --build --preset cp0-native-rel && cpack --config build/cp0-native/CPackConfig.cmake -G DEB -C Release -B /src/dist' \
    > dist/package.log 2>&1 || { tail -40 dist/package.log; exit 1; }
md5sum dist/*.deb daemon/target/release/zerodrop-daemon
REMOTE
mkdir -p dist
rsync -a "$BUILD_HOST:$DIR/dist/*.deb" dist/
ls -la dist/*.deb
