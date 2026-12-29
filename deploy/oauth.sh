#!/usr/bin/env bash
# Sets a sign-in provider's client id and secret, and restarts the master server.
#   sudo bash oauth.sh github|google [CLIENT_ID]
# It asks for what isn't given. The secret isn't shown, nor kept in the shell's history.
source "$(dirname "${BASH_SOURCE[0]}")/common.sh"
case "${1:-}" in
github) key=Central__GitHub__ClientId ;;
google) key=Central__Google__ClientId ;;
*) die "oauth.sh github|google [CLIENT_ID]" ;;
esac
[[ -f "$ETC/master.env" ]] || die "Run install-master.sh first."

# Keys typed (or pasted with the password) before the question aren't answers to it.
fresh() { [[ ! -t 0 ]] || while read -r -s -t 0.3 _; do :; done; }

id="${2:-}"
if [[ -z "$id" ]]; then
    fresh
    read -rp "$1 client ID (empty: leave $1 as it is): " id || true # no input: the same as empty
    [[ -n "$id" ]] || { say "No client ID: $1 is left as it was."; exit 0; }
fi
[[ "$id" =~ ^[A-Za-z0-9._-]+$ ]] || die "That doesn't look like a client ID; nothing was changed."
secret=""
for try in 1 2 3; do
    fresh
    read -rsp "$1 client secret (paste it, then Enter; it isn't shown): " secret || break
    echo
    [[ -z "$secret" ]] || break
    echo "That was empty."
done
[[ -n "$secret" && ! "$secret" =~ [[:space:]] ]] || die "No secret, or one with spaces; nothing was changed."
echo "Got a secret of ${#secret} characters."

file="$ETC/$1_client_secret"
(umask 077 && printf '%s\n' "$secret" > "$file.new")
chown root:tankmaster "$file.new"
chmod 640 "$file.new"
mv "$file.new" "$file"
sed -i "s|^$key=.*|$key=$id|" "$ETC/master.env"
if systemctl is-active -q tankgame-master; then
    systemctl restart tankgame-master
    master_healthy || die "The master server didn't come back: journalctl -u tankgame-master"
fi
say "$1 is set."
