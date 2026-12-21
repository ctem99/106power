#!/bin/sh
# P2: run once as root in the Leopard guest, by src/p2-guests/leopard.sh's setup run ("sudo sh /Volumes/SETUP/setup.sh" typed in
# Terminal), from the disk image leopard.sh makes of it and of the guest key's public half (authorized_keys):
# Remote Login on, the key put in for `user`, sshd's host keys made (its first connection would wait for them), no sleep,
# no screen saver, no scheduled Software Update (its windows would cover the screen). Automatic login is Setup Assistant's
# own setting for the first account; it is only checked here, as is that Software Update has downloaded nothing: at the first
# login it looks for updates, so the run unplugs the network before.
# Every setting is read back; then the window shows "SETUP DONE", or a line "SETUP BAD: ..." for each that is not so, and
# Enter shuts the guest down.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
here=$(dirname "$0")
bad=
check() { what=$1; shift; "$@" || bad="$bad
SETUP BAD: $what"; }

echo "setting up"
exec 3>&2 2> /dev/null  # every tool complains that the host has no UUID
systemsetup -setremotelogin on > /dev/null
install -d -m 700 -o user -g staff /Users/user/.ssh
install -m 600 -o user -g staff "$here/authorized_keys" /Users/user/.ssh/authorized_keys
# as /usr/libexec/sshd-keygen-wrapper makes them
[ -f /etc/ssh_host_key ] || ssh-keygen -q -t rsa1 -f /etc/ssh_host_key -N "" -C "" < /dev/null > /dev/null
[ -f /etc/ssh_host_rsa_key ] || ssh-keygen -q -t rsa -f /etc/ssh_host_rsa_key -N "" -C "" < /dev/null > /dev/null
[ -f /etc/ssh_host_dsa_key ] || ssh-keygen -q -t dsa -f /etc/ssh_host_dsa_key -N "" -C "" < /dev/null > /dev/null
pmset -a sleep 0 displaysleep 0 disksleep 0
sudo -H -u user defaults -currentHost write com.apple.screensaver idleTime -int 0
sudo -H -u user softwareupdate --schedule off > /dev/null

remote_login() { systemsetup -getremotelogin | grep -q 'Remote Login: On'; }
key() { cmp -s "$here/authorized_keys" /Users/user/.ssh/authorized_keys; }
host_keys() { [ -s /etc/ssh_host_key.pub ] && [ -s /etc/ssh_host_rsa_key.pub ] && [ -s /etc/ssh_host_dsa_key.pub ]; }
no_sleep() { [ "$(pmset -g | awk '$1 ~ /^(sleep|displaysleep|disksleep)$/ && $2 == 0' | wc -l)" -eq 3 ]; }
no_saver() { [ "$(sudo -H -u user defaults -currentHost read com.apple.screensaver idleTime)" = 0 ]; }
no_update() { sudo -H -u user softwareupdate --schedule | grep -qi "is off"; }
no_download() { [ -z "$(ls /Library/Updates | grep -v "^index.plist$")" ]; }
auto_login() { [ "$(defaults read /Library/Preferences/com.apple.loginwindow autoLoginUser)" = user ] && [ -f /etc/kcpassword ]; }
check "Remote Login" remote_login
check "ssh key" key
check "host keys" host_keys
check "no sleep" no_sleep
check "no screen saver" no_saver
check "no scheduled Software Update" no_update
check "no downloaded updates" no_download
check "automatic login" auto_login
sync
exec 2>&3
printf '\033[H\033[2J'
echo "${bad:-SETUP DONE}"
read answer
shutdown -h now
