#!/bin/sh
# Same as Raspberry Pi OS's /usr/sbin/wayvnc-run.sh, with its own runtime dir and config.
. /etc/default/keyboard
export XDG_RUNTIME_DIR=/run/wayvnc-cable
rm -f "$XDG_RUNTIME_DIR/rfb.sock"
export XKB_DEFAULT_MODEL="$XKBMODEL"
export XKB_DEFAULT_LAYOUT="$XKBLAYOUT"
SELF_PID=$$
{
	while ! wayvncctl --socket="$XDG_RUNTIME_DIR/wayvncctl.sock" version >/dev/null 2>&1; do
		sleep 0.1
	done
	systemd-notify --ready --pid=$SELF_PID
} &
if ! raspi-config nonint is_pifive ; then
	export WAYVNC_CMA=/dev/dma_heap/linux,cma
fi
exec wayvnc --detached --gpu --unix-socket \
	--config /etc/pi400kb/wayvnc-cable.config \
	--socket "$XDG_RUNTIME_DIR/wayvncctl.sock" \
	"$XDG_RUNTIME_DIR/rfb.sock"
