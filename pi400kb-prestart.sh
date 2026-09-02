#!/bin/bash
# Wait for USB gadget controller and Pi keyboard hidraw nodes before pi400kb starts.
set -euo pipefail

KEYBOARD_VID="${PI400KB_KEYBOARD_VID:-2e8a}"
KEYBOARD_PID="${PI400KB_KEYBOARD_PID:-0011}"
TIMEOUT="${PI400KB_BOOT_TIMEOUT:-45}"

log() { echo "pi400kb-prestart: $*"; }

modprobe libcomposite 2>/dev/null || true
modprobe dwc2 2>/dev/null || true

if command -v udevadm >/dev/null 2>&1; then
	udevadm settle --timeout=30 2>/dev/null || true
fi

# Kernel HID_ID uses zero-padded hex, e.g. HID_ID=0003:00002E8A:00000011
hid_keyboard_present() {
	local uevent
	for uevent in /sys/bus/hid/devices/*/uevent; do
		[[ -f "$uevent" ]] || continue
		if grep -qiE "HID_ID=[^:]*:0*${KEYBOARD_VID}:0*${KEYBOARD_PID}([^0-9a-f]|$)" "$uevent" 2>/dev/null; then
			return 0
		fi
	done
	return 1
}

keyboard_sysfs_hidraw() {
	local d uevent dev

	for uevent in /sys/bus/hid/devices/*/uevent; do
		[[ -f "$uevent" ]] || continue
		if ! grep -qiE "HID_ID=[^:]*:0*${KEYBOARD_VID}:0*${KEYBOARD_PID}([^0-9a-f]|$)" "$uevent" 2>/dev/null; then
			continue
		fi
		d="${uevent%/uevent}"
		for dev in "$d"/hidraw/hidraw*; do
			[[ -e "$dev" ]] && return 0
		done
	done
	return 1
}

keyboard_hidraw_ready() {
	local d uevent dev name

	for uevent in /sys/bus/hid/devices/*/uevent; do
		[[ -f "$uevent" ]] || continue
		if ! grep -qiE "HID_ID=[^:]*:0*${KEYBOARD_VID}:0*${KEYBOARD_PID}([^0-9a-f]|$)" "$uevent" 2>/dev/null; then
			continue
		fi

		d="${uevent%/uevent}"
		for dev in "$d"/hidraw/hidraw*; do
			[[ -e "$dev" ]] || continue
			name="$(basename "$dev")"
			if [[ -c "/dev/${name}" ]]; then
				return 0
			fi
			if command -v udevadm >/dev/null 2>&1; then
				udevadm trigger --subsystem-match=hidraw --action=add 2>/dev/null || true
				udevadm settle --timeout=5 2>/dev/null || true
			fi
			[[ -c "/dev/${name}" ]] && return 0
		done
	done
	return 1
}

udc_ready() {
	[[ -d /sys/class/udc ]] && [[ -n "$(ls -A /sys/class/udc 2>/dev/null)" ]]
}

log "waiting up to ${TIMEOUT}s for keyboard (${KEYBOARD_VID}:${KEYBOARD_PID}) and USB device controller"
for ((i = 0; i < TIMEOUT; i++)); do
	if udc_ready && keyboard_hidraw_ready; then
		log "ready after ${i}s"
		exit 0
	fi
	# Keyboard HID registered in sysfs but hidraw /dev node still pending.
	if udc_ready && hid_keyboard_present; then
		log "keyboard HID present, waiting for hidraw device node (${i}s)..."
	fi
	sleep 1
done

# UDC + keyboard sysfs is enough; pi400kb opens /dev/hidraw itself once udev catches up.
if udc_ready && keyboard_sysfs_hidraw; then
	log "hidraw device node not in /dev yet; continuing (pi400kb will retry)"
	exit 0
fi

log "timed out (udc=$(udc_ready && echo ok || echo missing), hid=$(hid_keyboard_present && echo ok || echo missing), hidraw=$(keyboard_hidraw_ready && echo ok || echo missing), sysfs=$(keyboard_sysfs_hidraw && echo ok || echo missing))"
exit 1
