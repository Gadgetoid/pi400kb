#!/bin/bash
# Print CMake -D flags for the Pi 500+ keyboard and first USB mouse found.
set -euo pipefail

keyboard_dev=""
mouse_dev=""
mouse_vid=""
mouse_pid=""

if [[ -d /dev/input/by-id ]]; then
	for path in /dev/input/by-id/*-event-kbd; do
		[[ -e "$path" ]] || continue
		if [[ "$path" == *Keyboard* ]] || [[ "$path" == *keyboard* ]] || [[ "$path" == *Pi_500* ]]; then
			keyboard_dev="$path"
			break
		fi
	done

	for path in /dev/input/by-id/*-event-mouse; do
		[[ -e "$path" ]] || continue
		if [[ "$path" == *Keyboard* ]] || [[ "$path" == *keyboard* ]] || [[ "$path" == *Pi_500* ]]; then
			continue
		fi
		mouse_dev="$path"
		sysfs="$(readlink -f "$path")"
		sysfs="${sysfs%/event*}"
		if [[ -f "${sysfs}/device/id/vendor" ]]; then
			mouse_vid="0x$(cat "${sysfs}/device/id/vendor")"
			mouse_pid="0x$(cat "${sysfs}/device/id/product")"
		fi
		break
	done
fi

keyboard_dev="${keyboard_dev:-/dev/input/by-id/usb-Raspberry_Pi_Ltd_Pi_500+_Keyboard__ANSI_-event-kbd}"
mouse_dev="${mouse_dev:-/dev/input/by-id/usb-PixArt_USB_Optical_Mouse-event-mouse}"
mouse_vid="${mouse_vid:-0x046d}"
mouse_pid="${mouse_pid:-0xc08b}"

printf '%s\n' \
	"-DKEYBOARD_VID=0x2e8a" \
	"-DKEYBOARD_PID=0x0011" \
	"-DKEYBOARD_DEV=${keyboard_dev}" \
	"-DMOUSE_VID=${mouse_vid}" \
	"-DMOUSE_PID=${mouse_pid}" \
	"-DMOUSE_DEV=${mouse_dev}" \
	"-DHOOK_PATH=/usr/share/pi400kb/hook.sh"
