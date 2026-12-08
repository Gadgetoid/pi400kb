# Raspberry Pi 400 and Pi 500 as a USB HID Keyboard & Mouse <!-- omit in toc -->

Hook your Pi 400 up to your PC somehow, using a USB Type-C cable into the *power* port of the Pi.
Anker make good ones- I used a 3m white one for my tests.

Our USB-C to USB-A is great if you're using a USB-A port (but make sure it's a *high power* one): https://shop.pimoroni.com/products/usb-c-to-usb-a-cable-1m-black

A Raspberry Pi Mouse is also supported if plugged in, eg: https://shop.pimoroni.com/products/raspberry-pi-mouse?variant=29390982119507

:warning: The Pi 400 and Pi 500 are power hungry, in some cases your computer may not supply enough current, or trigger a low voltage warning.

You may need to *inject* additional power from an official supply, using something like this: https://thepihut.com/products/usb-c-data-power-splitter

## Contents <!-- omit in toc -->

- [Quickstart (Ish)](#quickstart-ish)
  - [Mouse Support](#mouse-support)
- [One cable: keyboard + network + screen](#one-cable-keyboard--network--screen)
- [Building & Contributing](#building--contributing)
  - [Building](#building)
  - [Custom Mouse/Keyboard Devices](#custom-mousekeyboard-devices)

## Quickstart (Ish)

Add `dtoverlay=dwc2` to `/boot/config.txt`

Reboot!

`sudo modprobe libcomposite`

Grab the latest pi400kb for your system from releases: https://github.com/Gadgetoid/pi400kb/releases

`chmod +x pi400kb`

`sudo ./pi400kb`

:sparkles: YOUR PI 400 IS NOW A FREAKING KEYBOARD & MOUSE FOR YOUR PC WHAAAAT!? :sparkles: 

Your keyboard input will be detached from your Pi while it's forwarded to your host computer.

Press `Ctrl + Raspberry` to grab/release your keyboard and mouse, switching between local use and USB.

Press `Ctrl + Shift + Raspberry` (on the grabbed keyboard) to exit.

### Mouse Support

Pi 400 KB supports the official Raspberry Pi Mouse VID:PID = 093a:2510 by default, but other mice should work.

### Autostart

```
sudo cp pi400kb /usr/bin/pi400kb
sudo systemctl edit --force --full pi400kb.service
```

Add the contents of the `pi400kb.service` file.

Start the service and check its status:

```
sudo systemctl start pi400kb.service
sudo systemctl status pi400kb.service
```

Enable start on boot if it's okay:

```
sudo systemctl enable pi400kb.service
```

Finally copy pi400kb.conf into /etc/modules-load.d/:

```
sudo cp pi400kb.conf /etc/modules-load.d/
```

## One cable: keyboard + network + screen

With `--network`, the same USB-C cable also carries a small private network between the Pi and
the computer, so you can SSH into the Pi or see its desktop with nothing but that one cable.
Tested with a Pi 400 on Raspberry Pi OS (trixie, 32-bit) and a Mac.
Windows and Linux are untested: the keyboard works as usual, and the network should (use the
default NCM mode on Windows; it has no built-in ECM driver). Neither has macOS Screen Sharing,
so use a VNC viewer (RealVNC Viewer, TigerVNC, Remmina) to `10.254.64.1:5901`, and use the
address rather than `pi400-cable.local` on Windows.

```
sudo pi400kb --network        # keyboard + mouse + network (NCM; use --network=ecm for older hosts)
```

The optional extras in `extras/` set the rest up for you:

```
sudo bash extras/install-cable.sh      # install or update (safe to run again)
sudo pi400kb-cable-password            # set the Screen Sharing password for the cable
sudo bash extras/install-cable.sh --uninstall
```

After that, from the computer on the cable:

* `ssh pi@pi400-cable.local` (or `ssh pi@10.254.64.1`)
* macOS Screen Sharing: `vnc://pi400-cable.local:5901`, with the password you set.
  Screen Sharing greys out copy/paste for non-Apple VNC servers; use RealVNC Viewer to
  `10.254.64.1:5900` (your normal Pi VNC login) if you need the clipboard.

What it does:

* The Pi gives the computer an address in `10.254.64.10-60` with **no router and no DNS**, so
  the computer's own internet connection is never changed.
* If the computer shares its internet over the cable (macOS: System Settings > General >
  Sharing > Internet Sharing, sharing *from* your Wi-Fi *to* the Pi's link), the Pi uses it as a
  backup only: its own Wi-Fi or Ethernet always wins. macOS switches Internet Sharing off when
  the Pi is unplugged, so turn it on again after each plug-in if you want it.
* The cable Screen Sharing port (5901) only answers on the cable. A firewall table
  (`inet pi400kb_cable`) drops it on every other interface, and the service itself is limited
  to the cable interface.

Things to know:

* **The computer on the cable is trusted.** The cable login is the classic VNC password that
  macOS Screen Sharing requires: only the first 8 characters count and the session is not
  encrypted. Do not reuse an account password for it.
* **Address clash.** If the computer is on a VPN or network that also uses `10.254.64.x`, those
  addresses will go to the Pi while the cable is plugged in. Change the range in
  `extras/pi400kb-usb.nmconnection` and `extras/pi400kb-cable-dhcp.service` if that matters to you.
* **The Pi handing out addresses elsewhere.** The firewall also drops DHCP requests (UDP 67)
  that do not come over the cable. If your Pi runs a hotspot or DHCP server on Wi-Fi or
  Ethernet, remove that line from `extras/pi400kb-cable-guard.nft` before installing.
* `-v` / `--verbose` logs every key you type to the journal. It is off by default; leave it off
  unless you are debugging.

## Building & Contributing

### Building

```
sudo apt install libconfig-dev git cmake
git clone https://github.com/Gadgetoid/pi400kb
cd pi400kb
git submodule update --init
mkdir build
cd build
cmake ..
make
```

To build a binary that runs on any current Pi OS without `libconfig.so.9`, link libconfig
statically (needs the static `libconfig.a` for the target architecture):

```
cmake .. -DSTATIC_LIBCONFIG=ON
make
readelf -d pi400kb | grep libconfig   # should print nothing
```

### Building for Pi 500

Replace the `cmake ..` command above with:

```
cmake .. -DKEYBOARD_VID=0x2e8a -DKEYBOARD_PID=0x0010 -DKEYBOARD_DEV=/dev/input/by-id/usb-Raspberry_Pi_Ltd_Pi_500_Keyboard-event-kbd
```

(thanks to 57r31 for the above command)

### Custom Mouse/Keyboard Devices

CMake accepts the following build arguments to customise the VID/PID and device path for the mouse/keyboard:

* `KEYBOARD_VID` - Keyboard Vendor ID, default: 0x04d9
* `KEYBOARD_PID` - Keyboard Product ID, default: 0x0007
* `KEYBOARD_DEV` - Keyboard device path, default: /dev/input/by-id/usb-_Raspberry_Pi_Internal_Keyboard-event-kbd
* `MOUSE_VID` - Mouse Vendor ID, default: 0x093a
* `MOUSE_PID` - Mouse Product ID, default: 0x2510
* `MOUSE_DEV` - Mouse device path, default: /dev/input/by-id/usb-PixArt_USB_Optical_Mouse-event-mouse

Supply these arguments when configuring with CMake, eg:

```
cmake .. -DMOUSE_DEV="/dev/input/by-id/usb-EndGameGear_XM1_Gaming_Mouse_0000000000000000-event-mouse" -DMOUSE_VID=0x3367 -DMOUSE_PID=0x1903
```

## Info

This project started out life as a gist - https://gist.github.com/Gadgetoid/5a8ceb714de8e630059d30612503653f

Thank you to all the people who dropped by with kind words, suggestions and improvements.


