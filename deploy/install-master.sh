#!/usr/bin/env bash
# Installs the TankGame master server beside what this machine already runs:
#   sudo bash install-master.sh FOLDER      (the upload; see release.sh)
# .NET and PostgreSQL, the database, the service, and its site in the Caddy
# already here. Safe to run again: it keeps settings, secrets and data.
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"
[[ $# == 1 && -d "$1" ]] || die "sudo bash install-master.sh FOLDER"
[[ -f /etc/caddy/Caddyfile ]] || die "No /etc/caddy/Caddyfile: this expects Caddy to be here."

if ! installed tankgame-master.service; then
    for port in 5080 5081; do
        [[ -z "$(ss -Hltn "sport = :$port")" ]] || die "Port $port is already in use; nothing was changed."
    done
fi

if [[ -f /opt/blockquest/bq-backup.sh ]]; then
    say "Backing up BlockQuest first"
    bash /opt/blockquest/bq-backup.sh
fi

say "Installing .NET and PostgreSQL"
export DEBIAN_FRONTEND=noninteractive
export NEEDRESTART_SUSPEND=1 # don't restart the other game's services
apt-get update -q
apt-get install -yq aspnetcore-runtime-10.0 curl ca-certificates postgresql-common
if [[ ! -e /usr/lib/postgresql/18/bin/postgres ]]; then
    # Ubuntu 24.04 has PostgreSQL 16; compose.yaml and CI use 18.
    /usr/share/postgresql-common/pgdg/apt.postgresql.org.sh -y
    apt-get install -yq postgresql-18
fi
systemctl enable --now postgresql

say "Users, settings and database"
id tankmaster >/dev/null 2>&1 || useradd -r -M -d /nonexistent -s /usr/sbin/nologin tankmaster
install -d -m 755 "$ETC"
[[ -e "$ETC/master.env" ]] || install -m 640 -o root -g tankmaster "$HERE/master.env" "$ETC/master.env"
pg() { (cd / && runuser -u postgres -- psql -v ON_ERROR_STOP=1 -qAtc "$1" postgres); }
found="$(pg "SELECT 1 FROM pg_roles WHERE rolname = 'tankmaster'")"
[[ -n "$found" ]] || pg "CREATE ROLE tankmaster LOGIN"
found="$(pg "SELECT 1 FROM pg_database WHERE datname = '$DB'")"
[[ -n "$found" ]] || pg "CREATE DATABASE $DB OWNER tankmaster"
pg "REVOKE ALL ON DATABASE $DB FROM PUBLIC"

if [[ ! -L "$ROOT/current" ]]; then
    say "Unpacking the release"
    name="$(bash "$HERE/release.sh" add "$1")"
    bash "$HERE/release.sh" use "$name"
fi

for provider in github google discord; do
    [[ -s "$ETC/${provider}_client_secret" ]] || bash "$HERE/oauth.sh" "$provider"
done

say "Starting the master server"
install -m 644 "$HERE/tankgame-master.service" /etc/systemd/system/
install -m 755 "$HERE/tankgame-admin" /usr/local/bin/tankgame-admin
systemctl daemon-reload
systemctl enable -q tankgame-master
systemctl restart tankgame-master
master_healthy || die "It didn't start (Caddy wasn't touched): journalctl -u tankgame-master"

say "Nightly backups"
install -d -m 755 "$ROOT/bin"
install -m 755 "$HERE/common.sh" "$HERE/backup.sh" "$ROOT/bin/"
printf '30 4 * * * root bash %s/bin/backup.sh >/dev/null\n' "$ROOT" > /etc/cron.d/tankgame-backup
bash "$ROOT/bin/backup.sh"

say "The Caddy site"
line="import /etc/caddy/tankgame.caddy"
saved=/etc/caddy/Caddyfile.before-tankgame
install -m 644 "$HERE/tankgame.caddy" /etc/caddy/tankgame.caddy
if ! grep -qxF "$line" /etc/caddy/Caddyfile; then
    cp -p /etc/caddy/Caddyfile "$saved"
    printf '\n%s\n' "$line" >> /etc/caddy/Caddyfile
    if ! caddy validate --adapter caddyfile --config /etc/caddy/Caddyfile || ! systemctl reload caddy; then
        cat "$saved" > /etc/caddy/Caddyfile
        systemctl reload caddy || true
        die "Caddy refused the new site; its old configuration is back."
    fi
else
    caddy validate --adapter caddyfile --config /etc/caddy/Caddyfile
    systemctl reload caddy
fi

for ((i = 0; i < 30; ++i)); do # the certificate takes a moment the first time
    if curl -fs -m 5 https://tanks.realmsofslop.com/health; then
        echo
        say "The master server is up at https://tanks.realmsofslop.com"
        exit 0
    fi
    sleep 3
done
die "The service runs, but https://tanks.realmsofslop.com doesn't answer yet: journalctl -u caddy"
