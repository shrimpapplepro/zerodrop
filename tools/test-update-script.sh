#!/usr/bin/env bash
# Run the in-app update script (net::kUpdateScript) in throwaway Debian trixie
# containers on an arm64 Docker host, with ZeroDrop's real releases on GitHub.
# Every case has its own container, removed afterwards; nothing touches the
# host. The cases run at the same time.
#
#   HOST=user@arm64-host tools/test-update-script.sh
set -euo pipefail
HOST="${HOST:?set HOST to an arm64 machine with Docker}"
SRC="$(cd "$(dirname "$0")/.." && pwd)/src/net/app_update.cpp"
script=$(python3 -c 'import sys
s = open(sys.argv[1]).read()
a = s.index("R\"UPDATE(") + 9
print(s[a:s.index(")UPDATE\"")])' "$SRC")
dir=$(ssh "$HOST" mktemp -d)
ssh "$HOST" "cat > $dir/update.sh" <<< "$script"

ssh "$HOST" "bash -s $dir" <<'REMOTE'
set -u
dir=$1; mkdir "$dir/out"
trap 'rm -rf "$dir"' EXIT
page=https://github.com/shrimpapplepro/zerodrop/releases/download
new="$page/v0.4.0/ZeroDrop_0.4.0_m5stack1_arm64.deb 213c31ce744b798fc2814b506f69f47cf34ebbbb6780df6bda838cad6ae4c785"
get='apt-get -qq update >/dev/null; apt-get -qq install -y --no-install-recommends ca-certificates'
show='show() { echo "RESULT zerodrop $(dpkg-query -W -f="\${db:Status-Status} \${Version}" zerodrop 2>/dev/null || echo none), $(ls -d /tmp/tmp.* 2>/dev/null | wc -l) folders left"; }; u() { sh /t/update.sh "$@"; echo "exit=$?"; }'
run() { # name, script, docker options
    docker run --rm -v "$dir:/t:ro" ${3:-} debian:trixie-slim sh -c "$show; $2" > "$dir/out/$1.log" 2>&1
}
fake() { echo "mkdir -p /tmp/p/DEBIAN; printf 'Package: zerodrop\nVersion: $1\nArchitecture: arm64\nMaintainer: x\nDescription: x\n' > /tmp/p/DEBIAN/control; dpkg-deb -b /tmp/p /tmp/f.deb >/dev/null; dpkg -i /tmp/f.deb >/dev/null; rm -r /tmp/p /tmp/f.deb"; }
sum=$(printf '%064d' 0)
run 1-bad-arguments "u; u https://example.com/shrimpapplepro/x/releases/download/v1/x.deb $sum zerodrop; u http://github.com/shrimpapplepro/zerodrop/releases/download/v1/x.deb $sum zerodrop; u $page/../../../../someone/x/releases/download/v1/x.deb $sum zerodrop
     u https://github.com/someone/zerodrop/releases/download/v1/x.deb $sum zerodrop; u '$page/v1/x;reboot.deb' $sum zerodrop; u $page/v1/x.deb 1234 zerodrop; u $page/v1/x.deb ${sum%0}g zerodrop; u $page/v1/x.deb $sum '-o x'; show" &
run 2-no-downloader "u $new zerodrop; show" &
run 3-changed-file "$get curl >/dev/null 2>&1; u ${new% *} $sum zerodrop; show" &
run 4-another-package "$get curl >/dev/null 2>&1; u $page/owly-0.5.0-1zerodrop2/owly_0.5.0-1zerodrop2_arm64.deb cec8f1ba4ae2f5760dcbd9437fc97f471ce263323d864abe2a633906170c03a3 zerodrop; show" &
run 5-no-internet "$get curl >/dev/null 2>&1; u $new zerodrop; show" "--add-host github.com:127.0.0.1" &
run 6-stale-lists-wget "$get wget >/dev/null 2>&1; rm -rf /var/lib/apt/lists/*; u $new zerodrop; show" &
run 7-python-keeps-own-settings "$get python3 >/dev/null 2>&1; $(fake 0.3.9-m5stack1); python3 -c 'import urllib.request as r; r.urlretrieve(\"$page/v0.3.0/ZeroDrop_0.3.0_m5stack1_arm64.deb\", \"/tmp/old.deb\")'
     dpkg -P zerodrop >/dev/null; apt-get -qq install -y --no-install-recommends /tmp/old.deb >/dev/null 2>&1; echo '# mine' >> /etc/zerodrop.conf; show; u $new zerodrop; show; echo \"RESULT \$(tail -1 /etc/zerodrop.conf)\"" &
run 8-same-and-newer "$get curl >/dev/null 2>&1; $(fake 0.4.0-m5stack1); u $new zerodrop; show; $(fake 9.9); u $new zerodrop; show" &
wait
for f in "$dir"/out/*.log; do
    echo "== $(basename "$f" .log)"
    grep -E '^STEP|^E:|^exit=|^RESULT|^Could not|^The download|^Needs|^Unexpected|^That is not' "$f" || cat "$f"
done
REMOTE
