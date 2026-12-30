#!/usr/bin/env bash
# Installs the TankGame game server, after install-master.sh:
#   sudo bash install-server.sh
# Safe to run again: it keeps the rooms' config and the server's identity.
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"
[[ -x "$ROOT/current/game/server" ]] || die "No release yet: run install-master.sh first."
master_healthy || die "The master server isn't answering: journalctl -u tankgame-master"
if ! installed tankgame-server.service && [[ -n "$(ss -Hlun 'sport = :27650')" ]]; then
    die "UDP port 27650 is already in use; nothing was changed."
fi
if ! installed tankgame-server.service && [[ -n "$(ss -Hltn 'sport = :27651')" ]]; then
    die "TCP port 27651 is already in use; nothing was changed."
fi

id tankserver >/dev/null 2>&1 || useradd -r -M -d /var/lib/tankgame-server -s /usr/sbin/nologin tankserver
[[ -e "$ETC/server.json" ]] || install -m 644 "$HERE/server.json" "$ETC/server.json"
if command -v ufw >/dev/null; then
    ufw allow 27650/udp comment "TankGame"
fi

install -m 644 "$HERE/tankgame-server.service" "$HERE/tankgame-server.socket" /etc/systemd/system/
systemctl daemon-reload
systemctl enable -q tankgame-server
systemctl restart tankgame-server
server_steady || die "It didn't stay up: journalctl -u tankgame-server"
say "The game server is up. What it says about its account service:"
journalctl -u tankgame-server --no-pager -o cat -n 200 | grep -E "account service|fingerprint|warning|error" || true
