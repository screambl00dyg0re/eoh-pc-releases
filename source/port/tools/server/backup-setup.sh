#!/bin/bash
# tools/server/backup-setup.sh IP [KEY]: sets up the daily copy of the player accounts on this PC. Safe to run again.
#   server: /usr/local/sbin/eoh-backup (eoh-backup.py), and a second key that can start only that
#   PC:     the key ~/.ssh/eoh-backup.key, D:\EoH server backups, and the Windows task "EoH server backup" (backup-pc.ps1)
set -euo pipefail
IP=${1:?usage: backup-setup.sh IP [KEY]}
KEY=${2:-$HOME/.ssh/eoh-server.key}
BACK=$HOME/.ssh/eoh-backup.key
here=$(cd "$(dirname "$0")" && pwd)
[ -f "$BACK" ] || ssh-keygen -q -t ed25519 -N '' -C eoh-backup -f "$BACK"
scp -q -i "$KEY" "$here/eoh-backup.py" "root@$IP:/usr/local/sbin/eoh-backup"
ssh -i "$KEY" "root@$IP" "chmod 755 /usr/local/sbin/eoh-backup
  sed -i '/ eoh-backup\$/d' ~/.ssh/authorized_keys
  cat >> ~/.ssh/authorized_keys" <<<"restrict,command=\"/usr/local/sbin/eoh-backup\" $(cat "$BACK.pub")"
powershell -NoProfile -ExecutionPolicy Bypass -File "$(cygpath -w "$here/backup-pc.ps1")" -Install -Server "$IP"
