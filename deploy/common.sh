# Shared by the scripts here (sourced, not run).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT=/opt/tankgame
ETC=/etc/tankgame
DB=tankgame

die() { echo "$*" >&2; exit 1; }
say() { echo "== $*"; }
[[ $EUID == 0 ]] || die "Run it with sudo."

installed() { systemctl cat "$1" >/dev/null 2>&1; }

# Whether the master server answers (its database included) within a minute.
master_healthy() {
    local i
    for ((i = 0; i < 30; ++i)); do
        curl -fs -m 2 -o /dev/null http://127.0.0.1:5080/health && return 0
        sleep 2
    done
    return 1
}

# Whether the game server has stayed up: the same process, 8 seconds on.
server_steady() {
    local pid
    sleep 2
    pid="$(systemctl show -p MainPID --value tankgame-server)"
    [[ "$pid" != 0 ]] || return 1
    sleep 8
    [[ "$(systemctl show -p MainPID --value tankgame-server)" == "$pid" ]]
}
