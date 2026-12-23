#!/usr/bin/env bash
# Get the Owly source that ZeroDrop is built from into owly/source: one
# upstream commit with owly/patches on top. The daemon uses its owly-airdrop
# and owly-awdl crates, and tools/build-owly.sh packages its radio service.
# Does nothing when it is there already. Needs git and the internet.
set -euo pipefail
cd "$(dirname "$0")/.."
REV=b611c3024924cf9fa20a048dfeaaafd3ce1e39c2
want="$REV $(cat owly/patches/*.patch | git hash-object --stdin)"
[ "$(cat owly/source/.zerodrop 2>/dev/null)" != "$want" ] || exit 0
rm -rf owly/source
git init -q owly/source
cd owly/source
git fetch -q --depth 1 https://github.com/t4t5/owly "$REV"
git -c advice.detachedHead=false checkout -q FETCH_HEAD
git apply --whitespace=nowarn ../patches/*.patch
echo "$want" > .zerodrop
echo "owly/source: $REV with $(ls ../patches/*.patch | wc -l | tr -d ' ') patches"
