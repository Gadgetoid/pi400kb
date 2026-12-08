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
- Pi addressing on the cable: NetworkManager connection `pi400kb-usb` (fixed uuid, priority 100) bound to
  `usb0`: DHCP client first (so the computer's Internet Sharing, if on, gives the Pi a route out at
  metric 2000, below Wi-Fi), plus fixed `10.254.64.1/24` and fallback `169.254.64.1/16`. A dnsmasq
  bound to usb0 hands the computer 10.254.64.10-60 with NO router and NO DNS, so the computer's
  internet routing is never changed. An NM dispatcher publishes `pi400-cable.local` (avahi) at the
  current cable address.
- Cable VNC: second wayvnc instance `wayvnc-cable.service` serving ONLY a unix socket (no TCP), plus
  `cable-vnc-auth.service`: a small login go-between on port 5901 (all addresses; guarded below and
  by `RestrictNetworkInterfaces=usb0`) that speaks the classic VNC password login macOS Screen
  Sharing needs (wayvnc has none) and only then relays to the unix socket. Password set on the Pi
  with `sudo pi400kb-cable-password`. Refuses to start if the guard table is missing.
- Guard: nftables table `inet pi400kb_cable` that DROPS tcp/5901 and udp/67 unless `iifname "usb0"`. Loaded at
  boot by a oneshot unit before `cable-vnc-auth.service`, so the no-password
  port is never reachable from Wi-Fi/Ethernet, including by a LAN host that routes a cable address
  via the Pi's LAN address (Linux accepts packets for any local IP on any interface).
- `pi400kb.service` gains `--network`; keeps Restart=on-failure.
- Installer `extras/install-cable.sh` (run as root on the Pi): installs units + NM profile + nft
  file, enables them, idempotent (second run changes nothing), `--uninstall` reverses it.

## Acceptance checks
1. Without `--network`, the gadget exposes only the HID function; the Mac still sees a keyboard and
   typing works (regression).
2. With `--network`, the Mac sees a keyboard AND a new network interface; typing still works.
3. Host/dev MACs are identical across two restarts of the service and across a reboot.
4. After plug-in, from the Mac: `ping 10.254.64.1` answers and `ssh pi@pi400-cable.local` (or
   `ssh pi@10.254.64.1`) works with Wi-Fi turned OFF on the Mac.
5. macOS Screen Sharing to `vnc://pi400-cable.local:5901` (password login) shows the desktop with Wi-Fi OFF on the Mac.
6. From another LAN host, tcp/5901 to the Pi's LAN address is refused/dropped, AND with a host route
   `10.254.64.1 via <Pi LAN IP>` it is still dropped. Port 5900 (password VNC) is unchanged.
7. The Mac's default route/internet is unchanged while the cable is attached (no default route via
   the Pi interface).
8. Stopping the service removes the gadget (`/sys/kernel/config/usb_gadget/g1` gone); starting it
   again works without reboot; killing it with SIGKILL and restarting also works (stale gadget path).
9. Ctrl+Raspberry grab/release and Ctrl+Shift+Raspberry exit still behave as before.
10. `install-cable.sh` twice = no changes the second time; `--uninstall` removes units, NM profile and
    nft table and leaves the keyboard working.
11. Release binary: `readelf -d` shows no libconfig dependency; runs on a fresh Pi OS trixie armhf.
12. Unknown CLI option -> usage + exit 2; `--network=foo` -> usage + exit 2.
13. With the computer's Internet Sharing on, the Pi reaches the internet over the cable when Wi-Fi is
    off, and Wi-Fi still wins when both are up. With it off, nothing changes on the computer.
14. `pi400-cable.local` resolves from the computer to the current cable address.
