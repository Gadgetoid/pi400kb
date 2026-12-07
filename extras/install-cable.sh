#!/bin/bash
# pi400kb "cable" extras: USB network link + cable-only VNC for macOS Screen Sharing.
#   sudo bash install-cable.sh             install / update (safe to run again)
#   sudo bash install-cable.sh --uninstall remove everything this installed
# Needs a pi400kb built with --network support, installed as /usr/bin/pi400kb (or /usr/sbin).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
LIB=/usr/local/lib/pi400kb
ETC=/etc/pi400kb
UNITS="pi400kb-cable-guard.service wayvnc-cable.service wayvnc-cable-control.service"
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
          /etc/systemd/system/wayvnc-cable-control.service \
          /etc/systemd/system/pi400kb.service.d/network.conf \
          /etc/NetworkManager/system-connections/pi400kb-usb.nmconnection
    rmdir /etc/systemd/system/pi400kb.service.d 2>/dev/null || true
    nmcli connection delete pi400kb-usb >/dev/null 2>&1 || true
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
put "$HERE/pi400kb-cable-guard.service"  /etc/systemd/system/pi400kb-cable-guard.service 644
put "$HERE/wayvnc-cable.service"         /etc/systemd/system/wayvnc-cable.service 644
put "$HERE/wayvnc-cable-control.service" /etc/systemd/system/wayvnc-cable-control.service 644
put "$T/network.conf"                    /etc/systemd/system/pi400kb.service.d/network.conf 644
put "$HERE/pi400kb-usb.nmconnection"     /etc/NetworkManager/system-connections/pi400kb-usb.nmconnection 600

if [ $changed = 1 ]; then
    systemctl daemon-reload
    nmcli connection reload
    systemctl enable pi400kb-cable-guard.service wayvnc-cable.service wayvnc-cable-control.service
    systemctl restart pi400kb-cable-guard.service
    systemctl restart pi400kb.service
    systemctl restart wayvnc-cable.service || true
    echo "Done. Re-plug the cable if the computer doesn't show the new network link."
else
    echo "Already installed; nothing changed."
fi
