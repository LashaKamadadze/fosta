#!/bin/sh
# sys_keepassxc.sh PROGRAM DIR: makes DIR/db.kdbx, password "test", offered as a Secret
# Service, and switches that service on in the settings (HOME is the test's own)
set -e
cli=$(dirname "$1")/keepassxc-cli
cd "$2"
printf 'test\ntest\n' | "$cli" db-create -p first.kdbx
printf 'test\n' | "$cli" export first.kdbx >first.xml
# The group to offer is named by its UUID, in the database's own data
uuid=$(sed -n '/<Root>/,$s#.*<UUID>\(.*\)</UUID>.*#\1#p' first.xml | head -1 | base64 -d | od -An -tx1 | tr -d ' \n' | sed 's/^\(.\{8\}\)\(.\{4\}\)\(.\{4\}\)\(.\{4\}\)/\1-\2-\3-\4-/')
sed "0,/<CustomData>/s//<CustomData><Item><Key>FDO_SECRETS_EXPOSED_GROUP<\/Key><Value>{$uuid}<\/Value><\/Item>/" first.xml >second.xml
printf 'test\ntest\n' | "$cli" import -p second.xml db.kdbx
mkdir -p "$XDG_CONFIG_HOME/keepassxc"
cat >"$XDG_CONFIG_HOME/keepassxc/keepassxc.ini" <<'INI'
[General]
ConfigVersion=2
UpdateCheckMessageShown=true
[FdoSecrets]
Enabled=true
ShowNotification=false
ConfirmDeleteItem=false
ConfirmAccessItem=false
UnlockBeforeSearch=false
[GUI]
CheckForUpdates=false
INI
