# pi400kb fork: keyboard + network over one USB-C cable

## Goal
A Pi 400 plugged into a computer (target: macOS 27 on Apple silicon; Linux/Windows should not break)
with ONE USB-C cable is both (a) the existing pi400kb USB keyboard+mouse and, optionally, (b) a
private network link, so the owner can SSH and screen-share to the Pi while travelling with no Wi-Fi.

## Scope
1. `pi400kb` (C, libusbgx): optional network function in the SAME gadget/config as the HID function.
2. Pi-side config shipped in `extras/` + installer: NetworkManager profile for the cable, a cable-only
   no-password VNC listener for macOS Screen Sharing, an nftables guard, systemd units.
3. Docs (README section) and a release build (armhf; statically linked libconfig so it runs on any
   current Pi OS without hunting for libconfig.so.9).
Out of scope: Bluetooth, changing HID report descriptors, Pi 500 specifics beyond not breaking them.

## Design
- CLI: `pi400kb [--network[=ncm|ecm]]`. No flag = exactly today's behaviour (HID only, same strings,
  same VID/PID). `--network` defaults to `ncm`. Unknown option or value -> usage on stderr, exit 2.
- Gadget: one config, functions `hid.usb0` and `ncm.usb0` (or `ecm.usb0`); interface name `usb0`.
  Host and device MAC addresses are stable across boots (derived from the Pi serial number in
  `/proc/device-tree/serial-number`, falling back to `/etc/machine-id`), locally administered,
  unicast, and host != dev.
- Fix pre-existing bug: `initUSB()` frees the libusbgx state (`usbg_cleanup`) on SUCCESS too, leaving
  `g` dangling; `cleanupUSB()` then uses it (use-after-free on exit, gadget not removed). State must
  live until `cleanupUSB()`, and cleanup must be safe if init failed part-way.
- If the gadget `g1` already exists (previous crash), startup must not fail permanently: remove the
  stale gadget and recreate (today it fails with "Error creating gadget" until reboot).
- Pi addressing on the cable: NetworkManager connection `pi400kb-usb` bound to `usb0`,
  IPv4 manual `169.254.64.1/16` (no DHCP, no gateway, never-default), IPv6 link-local.
  The Mac self-assigns 169.254.x.y, so no DHCP server is needed and the Mac's internet routing is
  never changed. avahi then answers `pi400.local` on the cable too.
- Cable VNC: second wayvnc instance `wayvnc-cable.service` serving ONLY a unix socket (no TCP), plus `cable-vnc-auth.service`: a small login go-between on `169.254.64.1:5901` that speaks the classic VNC password login macOS Screen Sharing needs (wayvnc has none) and only then relays to the unix socket. Password set on the Pi with `sudo pi400kb-cable-password`.
  `address=169.254.64.1`, `port=5901`, `enable_auth=false`. Starts after the main wayvnc and only
  when `usb0` has that address (restart-on-failure loop is acceptable).
- Guard: nftables table `inet pi400kb_cable` that DROPS tcp/5901 unless `iifname "usb0"`. Loaded at
  boot by a oneshot unit before `wayvnc-cable.service` (Requires= + Before=), so the no-password
  port is never reachable from Wi-Fi/Ethernet, including by a LAN host that routes 169.254.64.1
  via the Pi's LAN address (Linux accepts packets for any local IP on any interface).
- `pi400kb.service` gains `--network`; keeps Restart=on-failure.
- Installer `extras/install-cable.sh` (run as root on the Pi): installs units + NM profile + nft
  file, enables them, idempotent (second run changes nothing), `--uninstall` reverses it.

## Acceptance checks
1. Without `--network`, the gadget exposes only the HID function; the Mac still sees a keyboard and
   typing works (regression).
2. With `--network`, the Mac sees a keyboard AND a new network interface; typing still works.
3. Host/dev MACs are identical across two restarts of the service and across a reboot.
4. After plug-in, from the Mac: `ping 169.254.64.1` answers and `ssh pi@pi400.local` (or
   `ssh pi@169.254.64.1`) works with Wi-Fi turned OFF on the Mac.
5. macOS Screen Sharing to `vnc://169.254.64.1:5901` shows the desktop with Wi-Fi OFF on the Mac.
6. From another LAN host, tcp/5901 to the Pi's LAN address is refused/dropped, AND with a host route
   `169.254.64.1 via <Pi LAN IP>` it is still dropped. Port 5900 (password VNC) is unchanged.
7. The Mac's default route/internet is unchanged while the cable is attached (no default route via
   the Pi interface).
8. Stopping the service removes the gadget (`/sys/kernel/config/usb_gadget/g1` gone); starting it
   again works without reboot; killing it with SIGKILL and restarting also works (stale gadget path).
9. Ctrl+Raspberry grab/release and Ctrl+Shift+Raspberry exit still behave as before.
10. `install-cable.sh` twice = no changes the second time; `--uninstall` removes units, NM profile and
    nft table and leaves the keyboard working.
11. Release binary: `readelf -d` shows no libconfig dependency; runs on a fresh Pi OS trixie armhf.
12. Unknown CLI option -> usage + exit 2; `--network=foo` -> usage + exit 2.
