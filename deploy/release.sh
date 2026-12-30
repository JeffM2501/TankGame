#!/usr/bin/env bash
# The TankGame releases on this machine: /opt/tankgame/releases/NAME, with
# /opt/tankgame/current pointing at the one in use.
#   sudo bash release.sh add FOLDER      unpack an upload (prints its NAME)
#   sudo bash release.sh use NAME        switch to it and restart; goes back if it doesn't start
#   sudo bash release.sh update FOLDER   back up, add, use
#   sudo bash release.sh list
# FOLDER holds TankGame-*-linux-x64.tar.gz with its .sha256, TankGame.Central/ and TankGame.Central.Admin/,
# and TankGame-*-web.tar.gz with its .sha256 (without it, /play has nothing to show).
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"

add() {
    local from tarball web name
    from="$(cd "$1" && pwd)"
    tarball="$(cd "$from" && ls TankGame-*-linux-x64.tar.gz)"
    [[ "$(wc -l <<<"$tarball")" == 1 ]] || die "More than one game package in $from."
    [[ -f "$from/TankGame.Central/TankGame.Central.dll" && -f "$from/TankGame.Central.Admin/tankgame-admin.dll" ]] ||
        die "No master server or admin tool in $from."
    (cd "$from" && sha256sum -c --quiet "$tarball.sha256") || die "The game package is damaged."

    mkdir -p "$ROOT/releases"
    part="$(mktemp -d "$ROOT/releases/.part.XXXXXX")"
    trap 'rm -rf "${part:?}"' EXIT
    mkdir "$part/game"
    tar -xzf "$from/$tarball" -C "$part/game" --strip-components=1 --no-same-owner
    cp -r "$from/TankGame.Central" "$part/master"
    cp -r "$from/TankGame.Central.Admin" "$part/admin"
    web="$(cd "$from" && find . -maxdepth 1 -name 'TankGame-*-web.tar.gz' -printf '%f\n')"
    if [[ -n "$web" ]]; then
        [[ "$(wc -l <<<"$web")" == 1 ]] || die "More than one browser package in $from."
        (cd "$from" && sha256sum -c --quiet "$web.sha256") || die "The browser package is damaged."
        mkdir "$part/web"
        tar -xzf "$from/$web" -C "$part/web" --strip-components=1 --no-same-owner
        # The two must be one build, or the server may turn browser players away.
        cmp -s <(grep -v ^platform "$part/game/VERSION.txt") <(grep -v ^platform "$part/web/VERSION.txt") ||
            die "The browser package is from another build than the game package (see their VERSION.txt)."
    fi
    chown -R root:root "$part"
    chmod -R u=rwX,go=rX "$part"
    chmod 755 "$part/game/server"

    # Named after the version and commit it was built from.
    name="$(sed -n 's/^TankGame //p' "$part/game/VERSION.txt")-$(sed -n 's/^commit: //p' "$part/game/VERSION.txt")"
    [[ "$name" =~ ^[0-9][0-9A-Za-z.+-]+$ ]] || die "Can't tell the version from VERSION.txt."
    [[ ! -e "$ROOT/releases/$name" ]] || die "$name is already here: release.sh use $name"
    mv "$part" "$ROOT/releases/$name"
    trap - EXIT
    ADDED="$name"
    echo "$name"
}

point_at() {
    ln -sfn "releases/$1" "$ROOT/current.new"
    mv -T "$ROOT/current.new" "$ROOT/current"
}

restart_all() {
    if installed tankgame-master.service; then
        systemctl restart tankgame-master || return 1
        master_healthy || return 1
    fi
    if installed tankgame-server.service; then
        systemctl restart tankgame-server || return 1
        server_steady || return 1
    fi
}

use() {
    local name="$1" before=""
    [[ "$name" != */* && -d "$ROOT/releases/${name:-none}" ]] || die "No release '$name' (release.sh list)."
    [[ ! -L "$ROOT/current" ]] || before="$(basename "$(readlink "$ROOT/current")")"
    point_at "$name"
    if restart_all; then
        say "Now using $name."
        return
    fi
    [[ -n "$before" && "$before" != "$name" ]] ||
        die "$name didn't start: journalctl -u tankgame-master -u tankgame-server"
    point_at "$before"
    restart_all || die "$name didn't start, and neither did $before: journalctl -u tankgame-master -u tankgame-server"
    die "$name didn't start; back on $before. Any database changes it made stay (they only add)."
}

case "${1:-} $#" in
"add 2") add "$2" ;;
"use 2") use "$2" ;;
"update 2")
    bash "$HERE/backup.sh"
    add "$2"
    use "$ADDED"
    ;;
"list 1")
    for r in "$ROOT"/releases/*/; do
        [[ -d "$r" ]] || continue
        [[ "$(readlink -f "$ROOT/current")" == "${r%/}" ]] && mark="*" || mark=" "
        echo "$mark $(basename "$r")"
    done
    ;;
*)
    sed -n '2,9s/^# \{0,1\}//p' "${BASH_SOURCE[0]}"
    exit 2
    ;;
esac
