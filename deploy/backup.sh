#!/usr/bin/env bash
# Backs up TankGame while it runs: the database, settings and secrets, and the
# game server's identity.
#   sudo bash backup.sh            into /var/backups/tankgame/DATE_TIME (root only; two weeks kept)
#   sudo bash backup.sh check      restores the newest one into a scratch database, and drops that
# They hold secrets and stay on this machine: see docs/OPERATIONS.md before copying them off it.
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"
umask 077
DIR=/var/backups/tankgame
as_postgres() { (cd / && runuser -u postgres -- "$@"); }

if [[ "${1:-}" == check ]]; then
    newest="$(find "$DIR" -mindepth 1 -maxdepth 1 -type d -name '20??-??-??_??????' | sort | tail -1)"
    [[ -n "$newest" ]] || die "No backups in $DIR."
    scratch=tankgame_restore_check
    as_postgres dropdb --if-exists "$scratch"
    trap 'as_postgres dropdb --if-exists "$scratch"' EXIT
    as_postgres createdb "$scratch"
    as_postgres pg_restore --exit-on-error --no-owner -d "$scratch" < "$newest/tankgame.dump"
    as_postgres psql -v ON_ERROR_STOP=1 -d "$scratch" -c \
        "SELECT (SELECT count(*) FROM accounts) AS accounts, (SELECT max(at) FROM audit_log) AS last_audit,
                (SELECT max(version) FROM schema_migrations) AS schema"
    say "$newest restores."
    exit 0
fi
[[ $# == 0 ]] || die "backup.sh [check]"

mkdir -p "$DIR"
name="$(date +%Y-%m-%d_%H%M%S)"
part="$DIR/$name.part"
mkdir "$part"
trap 'rm -rf "${part:?}"' EXIT # one that failed halfway leaves nothing that looks like a backup
as_postgres pg_dump -Fc "$DB" > "$part/tankgame.dump"
as_postgres pg_restore -l < "$part/tankgame.dump" >/dev/null
cp -a "$ETC" "$part/etc"
[[ ! -d /var/lib/tankgame-server ]] || cp -a /var/lib/tankgame-server "$part/server"
mv -T "$part" "$DIR/$name"
trap - EXIT
find "$DIR" -mindepth 1 -maxdepth 1 -type d -name '20??-??-??_??????' -mtime +14 -exec rm -rf {} +
echo "$DIR/$name"
