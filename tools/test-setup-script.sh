#!/usr/bin/env bash
# Run the in-app setup script (net::kSetupScript) in throwaway Debian trixie
# containers on an arm64 Docker host. Every case has its own container, removed
# afterwards; nothing touches the host. The cases run at the same time.
#
#   HOST=user@arm64-host tools/test-setup-script.sh
#
# By default Owly comes from its real address on GitHub. OWLY_DEB=file serves
# that file from inside the container instead, for trying a package before it is
# published (its SHA-256 still has to match).
set -euo pipefail
HOST="${HOST:?set HOST to an arm64 machine with Docker}"
SRC="$(cd "$(dirname "$0")/.." && pwd)/src/net/radio_setup.cpp"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
python3 - "$SRC" "$tmp/setup.sh" "${OWLY_DEB:-}" <<'PY'
import re, sys
s = open(sys.argv[1]).read()
a = s.index('R"SETUP(') + 8
s = s[a:s.index(')SETUP"')]
if sys.argv[3]:
    s = re.sub(r'URL="[^"]*"', 'URL="http://127.0.0.1:8000/owly.deb"', s)
    s = s.replace("--proto '=https' --tlsv1.2 ", "").replace("--https-only ", "")
open(sys.argv[2], "w").write(s)
PY
[ -z "${OWLY_DEB:-}" ] || cp "$OWLY_DEB" "$tmp/owly.deb"
dir=$(ssh "$HOST" mktemp -d)
scp -q "$tmp"/* "$HOST:$dir/"

ssh "$HOST" "bash -s $dir" <<'REMOTE'
set -u
dir=$1; mkdir "$dir/out"
trap 'rm -rf "$dir"' EXIT
serve=:
[ ! -f "$dir/owly.deb" ] || serve='(cd /t && python3 -m http.server 8000 >/dev/null 2>&1 &) ; sleep 1'
get='apt-get -qq update >/dev/null; apt-get -qq install -y --no-install-recommends'
show='show() { echo "RESULT owly $(dpkg-query -W -f="\${db:Status-Status}" owly 2>/dev/null || echo none)"; for f in /etc/polkit-1/rules.d/49-zerodrop.rules /etc/owly/radio.toml /etc/systemd/network/10-zerodrop.link; do echo "RESULT $f: $(grep -v "^#\|^//" $f 2>/dev/null | tr -s "\n " " ")"; done; }'
run() { # name, image, script
    docker run --rm -v "$dir:/t:ro" "$2" sh -c "useradd -m pi; $show; $3" > "$dir/out/$1.log" 2>&1
}
run 1-bad-user debian:trixie-slim 'sh /t/setup.sh "pi;reboot"; echo exit=$?; sh /t/setup.sh nobody2; echo exit=$?; sh /t/setup.sh; echo exit=$?; show' &
run 2-no-downloader debian:trixie-slim 'sh /t/setup.sh pi; echo exit=$?; show' &
run 3-old-debian debian:bookworm-slim 'sh /t/setup.sh pi; echo exit=$?; show' &
run 4-changed-file debian:trixie-slim "$get python3 curl ca-certificates >/dev/null 2>&1; $serve
     sed 's/^OWLY_SHA256=./OWLY_SHA256=z/' /t/setup.sh > /tmp/bad.sh; sh /tmp/bad.sh pi; echo exit=\$?; show" &
run 5-no-internet debian:trixie-slim "$get curl ca-certificates >/dev/null 2>&1
     sed 's|^URL=.*|URL=https://github.invalid/x|' /t/setup.sh > /tmp/off.sh; sh /tmp/off.sh pi; echo exit=\$?; show" &
run 6-python-stale-lists debian:trixie-slim "$get python3 tzdata >/dev/null 2>&1; rm -rf /var/lib/apt/lists/*; ln -sf /usr/share/zoneinfo/Europe/Paris /etc/localtime; $serve
     sh /t/setup.sh pi; echo exit=\$?; show; echo 'RESULT -- again'; sh /t/setup.sh pi; echo exit=\$?; show" &
run 7-keeps-own-config debian:trixie-slim "$get python3 curl ca-certificates >/dev/null 2>&1; $serve
     mkdir -p /etc/owly; printf 'station = \"wlan7\"\ncountry = \"SE\"\n' > /etc/owly/radio.toml; sh /t/setup.sh pi; echo exit=\$?; show" &
run 8-country-of-the-device debian:trixie-slim "$get python3 curl ca-certificates >/dev/null 2>&1; $serve
     printf '#!/bin/sh\necho AE\n' > /usr/bin/raspi-config; printf '#!/bin/sh\necho country US: DFS-FCC\n' > /usr/sbin/iw; chmod +x /usr/bin/raspi-config /usr/sbin/iw
     sh /t/setup.sh pi; echo exit=\$?; show" &
old() { echo "curl -fsSLo /tmp/old.deb https://github.com/shrimpapplepro/zerodrop/releases/download/owly-$1/owly_$1_arm64.deb && apt-get -qq install -y --no-install-recommends /tmp/old.deb >/dev/null 2>&1; dpkg-query -W -f='RESULT before \${Version}\n' owly"; }
restarts='printf "#!/bin/sh\necho RESULT systemctl \$*\n" > /usr/bin/systemctl; chmod +x /usr/bin/systemctl'
for v in 0.5.0-1 0.5.0-1zerodrop1 0.5.0-1zerodrop2; do
run 9-updates-owly-$v debian:trixie-slim "$get python3 curl ca-certificates >/dev/null 2>&1; $serve
     $(old $v); $restarts
     sh /t/setup.sh pi; echo exit=\$?; dpkg-query -W -f='RESULT after \${Version}\n' owly; show" &
done
run 10-keeps-a-newer-owly debian:trixie-slim "$get python3 curl ca-certificates >/dev/null 2>&1; $serve
     mkdir -p /tmp/p/DEBIAN /etc/polkit-1/rules.d; printf 'Package: owly\nVersion: 0.5.1-1\nArchitecture: arm64\nMaintainer: x\nDescription: x\n' > /tmp/p/DEBIAN/control; dpkg-deb -b /tmp/p /tmp/new.deb >/dev/null; dpkg -i /tmp/new.deb >/dev/null; $restarts
     sh /t/setup.sh pi; echo exit=\$?; dpkg-query -W -f='RESULT after \${Version}\n' owly; show" &
wait
for f in "$dir"/out/*.log; do
    echo "== $(basename "$f" .log)"
    grep -E '^STEP|^E:|^exit=|^RESULT|^Could not|^The download|^Needs|^Unexpected|^No such|^ZeroDrop' "$f" || cat "$f"
done
REMOTE
