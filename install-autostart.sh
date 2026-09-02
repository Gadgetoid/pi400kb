#!/bin/bash
# Install pi400kb binary, boot hooks, systemd service, and udev rule.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="${ROOT}/build"

if [[ "$(id -u)" -ne 0 ]]; then
	echo "Run as root: sudo $0" >&2
	exit 1
fi

if [[ ! -x "${BUILD}/pi400kb" ]] || [[ "${FORCE_REBUILD:-0}" == 1 ]]; then
	echo "Building pi400kb..." >&2
	# shellcheck disable=SC2046
	cmake -S "${ROOT}" -B "${BUILD}" $(bash "${ROOT}/scripts/detect-devices.sh")
	cmake --build "${BUILD}" -j"$(nproc)"
fi

install -Dm755 "${BUILD}/pi400kb" /usr/bin/pi400kb
install -Dm755 "${ROOT}/hook.sh" /usr/share/pi400kb/hook.sh
install -Dm755 "${ROOT}/pi400kb-prestart.sh" /usr/libexec/pi400kb/pi400kb-prestart.sh
install -Dm644 "${ROOT}/pi400kb.conf" /etc/modules-load.d/pi400kb.conf
install -Dm644 "${ROOT}/pi400kb.service" /etc/systemd/system/pi400kb.service
install -Dm644 "${ROOT}/99-pi400kb.rules" /etc/udev/rules.d/99-pi400kb.rules

udevadm control --reload-rules

systemctl daemon-reload
systemctl enable pi400kb.service
# Do not block install on service start (hidg0 may wait for Mac USB).
systemctl restart --no-block pi400kb.service

echo "pi400kb installed."
echo "Service is starting in the background; plug USB-C into your Mac when ready."
sleep 1
systemctl --no-pager status pi400kb.service || true
