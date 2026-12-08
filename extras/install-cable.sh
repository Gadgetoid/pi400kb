#!/bin/bash
# pi400kb "cable" extras: USB network link + cable-only VNC for macOS Screen Sharing.
#   sudo bash install-cable.sh             install / update (safe to run again)
#   sudo bash install-cable.sh --uninstall remove everything this installed
# Needs a pi400kb built with --network support, installed as /usr/bin/pi400kb (or /usr/sbin).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
LIB=/usr/local/lib/pi400kb
ETC=/etc/pi400kb
NM_UUID=dbf82483-1f02-4ae9-aba6-c8ae9de1748e   # must match uuid= in pi400kb-usb.nmconnection
NM_TOMBSTONE=/etc/NetworkManager/system-connections/$NM_UUID.nmmeta
UNITS="pi400kb-cable-guard.service wayvnc-cable.service wayvnc-cable-control.service cable-vnc-auth.service pi400kb-cable-dhcp.service"
changed=0

die() { echo "STOPPED: $*" >&2; exit 1; }
[ "$(id -u)" = 0 ] || die "run it with sudo"

# put SRC at DEST with MODE; count a change only if content or mode differs
put() {
    local src=$1 dest=$2 mode=$3
    if [ -f "$dest" ] && cmp -s "$src" "$dest" && [ "$(stat -c %a "$dest")" = "$mode" ]; then return; fi
    install -D -m "$mode" "$src" "$dest"; echo "  wrote $dest"; changed=1
}

if [ "${1:-}" = "--uninstall" ]; then
    systemctl disable --now $UNITS 2>/dev/null || true
    nft delete table inet pi400kb_cable 2>/dev/null || true
    rm -f /etc/systemd/system/pi400kb-cable-guard.service /etc/systemd/system/wayvnc-cable.service \
          /etc/systemd/system/wayvnc-cable-control.service /etc/systemd/system/cable-vnc-auth.service /etc/systemd/system/pi400kb-cable-dhcp.service /etc/systemd/system/pi400kb-cable-name.service \
          /usr/local/sbin/pi400kb-cable-password /etc/NetworkManager/dispatcher.d/90-pi400kb-cable-name \
          /etc/systemd/system/pi400kb.service.d/network.conf \
          /etc/NetworkManager/system-connections/pi400kb-usb.nmconnection
    rmdir /etc/systemd/system/pi400kb.service.d 2>/dev/null || true
    systemctl stop pi400kb-cable-name.service 2>/dev/null || true; rm -f /run/pi400kb-cable-addr
    [ -f /etc/avahi/hosts ] && sed -i "/ pi400-cable.local\$/d" /etc/avahi/hosts && { avahi-daemon --reload 2>/dev/null || true; }
    # Not 'nmcli connection delete': that leaves a deleted-marker (.nmmeta -> /dev/null)
    # which would silently hide the profile if it is ever installed again.
    nmcli connection reload >/dev/null 2>&1 || true
    rm -rf "$LIB" "$ETC"
    systemctl daemon-reload
    systemctl restart pi400kb.service || true
    echo "Removed. pi400kb is back to keyboard only."
    exit 0
fi
[ -z "${1:-}" ] || die "unknown option $1 (use --uninstall or nothing)"

BIN=$(command -v pi400kb || true)
[ -n "$BIN" ] || for b in /usr/bin/pi400kb /usr/sbin/pi400kb; do [ -x $b ] && BIN=$b && break; done
[ -n "$BIN" ] || die "pi400kb is not installed"
"$BIN" --help 2>/dev/null | grep -q -- '--network' || die "$BIN has no --network support; install the newer pi400kb first"
python3 -c "from cryptography.hazmat.decrepit.ciphers.algorithms import TripleDES" 2>/dev/null || die "python3-cryptography (43+) is needed (sudo apt install python3-cryptography)"
[ -x /usr/bin/avahi-publish-address ] || die "avahi-utils is missing (sudo apt install avahi-utils)"
[ -x /usr/sbin/dnsmasq ] || die "dnsmasq is missing (sudo apt install dnsmasq-base)"
command -v nft >/dev/null || die "nftables is not installed (sudo apt install nftables)"
command -v wayvnc >/dev/null || die "wayvnc is not installed (it comes with the Raspberry Pi desktop)"
[ -f /usr/sbin/wayvnc-control.py ] || die "/usr/sbin/wayvnc-control.py missing (Raspberry Pi OS desktop expected)"

echo "Installing pi400kb cable extras (pi400kb at $BIN)"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
sed "s|@PI400KB@|$BIN|" "$HERE/pi400kb-network.conf" > "$T/network.conf"
sed 's|/run/wayvnc/wayvncctl.sock|/run/wayvnc-cable/wayvncctl.sock|g' /usr/sbin/wayvnc-control.py > "$T/control.py"
grep -q '/run/wayvnc-cable/wayvncctl.sock' "$T/control.py" || die "could not adapt wayvnc-control.py"

put "$HERE/pi400kb-cable-guard.nft"      $ETC/cable-guard.nft 644
put "$HERE/wayvnc-cable.config"          $ETC/wayvnc-cable.config 644
put "$HERE/wayvnc-cable-run.sh"          $LIB/wayvnc-cable-run.sh 755
put "$T/control.py"                      $LIB/wayvnc-cable-control.py 755
put "$HERE/cable-vnc-auth.py"            $LIB/cable-vnc-auth.py 755
put "$HERE/pi400kb-cable-password"       /usr/local/sbin/pi400kb-cable-password 755
put "$HERE/cable-vnc-auth.service"       /etc/systemd/system/cable-vnc-auth.service 644
put "$HERE/pi400kb-cable-dhcp.service"   /etc/systemd/system/pi400kb-cable-dhcp.service 644
put "$HERE/90-pi400kb-cable-name"        /etc/NetworkManager/dispatcher.d/90-pi400kb-cable-name 755
put "$HERE/pi400kb-cable-name.service"   /etc/systemd/system/pi400kb-cable-name.service 644
# Earlier versions wrote the name into /etc/avahi/hosts (which avahi refuses); clean that up.
if [ -f /etc/avahi/hosts ] && grep -q " pi400-cable.local$" /etc/avahi/hosts; then
    sed -i "/ pi400-cable.local$/d" /etc/avahi/hosts; avahi-daemon --reload 2>/dev/null || true; changed=1
fi
put "$HERE/pi400kb-cable-guard.service"  /etc/systemd/system/pi400kb-cable-guard.service 644
put "$HERE/wayvnc-cable.service"         /etc/systemd/system/wayvnc-cable.service 644
put "$HERE/wayvnc-cable-control.service" /etc/systemd/system/wayvnc-cable-control.service 644
put "$T/network.conf"                    /etc/systemd/system/pi400kb.service.d/network.conf 644
put "$HERE/pi400kb-usb.nmconnection"     /etc/NetworkManager/system-connections/pi400kb-usb.nmconnection 600

# Clear a deleted-marker left by an earlier "nmcli connection delete" of this profile.
if [ -L "$NM_TOMBSTONE" ] && [ "$(readlink "$NM_TOMBSTONE")" = /dev/null ]; then
    rm -f "$NM_TOMBSTONE"; echo "  cleared NetworkManager deleted-marker for pi400kb-usb"; changed=1
fi
systemctl daemon-reload
nmcli connection reload || echo "  warning: NetworkManager not reachable; the cable profile loads when it starts"
for u in pi400kb-cable-guard.service wayvnc-cable.service wayvnc-cable-control.service cable-vnc-auth.service pi400kb-cable-dhcp.service; do
    systemctl is-enabled -q $u 2>/dev/null || { systemctl enable -q $u; echo "  enabled $u"; changed=1; }
done
# These two follow usb0 (WantedBy= its device); reenable so an older install's
# multi-user.target links are replaced.
[ $changed = 1 ] && systemctl reenable -q cable-vnc-auth.service pi400kb-cable-dhcp.service
systemctl is-active -q pi400kb-cable-guard.service && [ $changed = 0 ] || systemctl restart pi400kb-cable-guard.service
if [ $changed = 1 ] || ! systemctl show -p ExecStart pi400kb.service | grep -q -- '--network'; then
    systemctl restart pi400kb.service
fi
# If usb0 is already up under another (catch-all) profile, or ours changed, (re)apply ours now.
if ip link show usb0 >/dev/null 2>&1 && { [ $changed = 1 ] || \
   [ "$(nmcli -g GENERAL.CONNECTION device show usb0 2>/dev/null)" != pi400kb-usb ]; }; then
    nmcli connection up pi400kb-usb ifname usb0 >/dev/null 2>&1 && echo "  cable link switched to pi400kb-usb" || true
fi
# Announce the cable name now if the link is already up (otherwise the dispatcher does it on plug-in).
ip link show usb0 >/dev/null 2>&1 && /etc/NetworkManager/dispatcher.d/90-pi400kb-cable-name usb0 up || true
[ $changed = 0 ] && systemctl is-active -q wayvnc-cable.service || systemctl restart wayvnc-cable.service || true
[ $changed = 0 ] && systemctl is-active -q cable-vnc-auth.service || systemctl restart cable-vnc-auth.service || true
[ $changed = 0 ] && systemctl is-active -q pi400kb-cable-dhcp.service || systemctl restart pi400kb-cable-dhcp.service || true
[ -s /etc/pi400kb/cable-vnc.passwd ] || echo "Next: set the Screen Sharing password:  sudo pi400kb-cable-password"
if [ $changed = 1 ]; then
    echo "Done. Re-plug the cable if the computer doesn't show the new network link."
else
    echo "Already installed; nothing changed."
fi
