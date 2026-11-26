# hbtray — headphone battery in the system tray

A tiny Linux tray icon written in C (~31 KB binary, ~3.5 MB RAM, 0% CPU). It shows
your headphones' battery level as a colored number: green above 35%, yellow,
red at 15% or below, and blue while charging. Hover over it to see a tooltip like
"🎧 85%" with the headphones' name. When the headphones are disconnected, a plain
headphones icon with "🎧 disconnected" is shown instead.

Supported battery sources:

- **Bluetooth headphones** that report battery to BlueZ (`org.bluez.Battery1`)
- **SteelSeries Arctis Nova 5 / 5X** on the 2.4 GHz USB dongle

For Bluetooth there is no polling at all. The icon updates only on D-Bus signals
from BlueZ. The SteelSeries dongle is queried every 30 seconds (a 2-byte request).
The icon re-registers itself after a Plasma restart.

## Requirements

- Linux with systemd (`libsystemd`), `gcc`, `make`, `pkg-config`
- A system tray that supports StatusNotifierItem. KDE Plasma works out of the box.
  GNOME needs the "AppIndicator and KStatusNotifierItem Support" extension.

## Install

```bash
git clone https://github.com/Bobusiek/hbtray.git
cd hbtray
./install.sh
```

The script builds the program, installs it to `~/.local/bin`, adds an autostart
entry (`~/.config/autostart/hbtray.desktop`) and installs the udev rule for the
SteelSeries dongle (it will ask for your sudo password). Then it starts the icon.

To uninstall, run `./uninstall.sh`.

## Manual install

```bash
make install         # binary + autostart, no sudo
make install-udev    # only for Arctis Nova 5 / 5X on the dongle (sudo)
setsid ~/.local/bin/hbtray &
```

To stop it, run `pkill hbtray`. To uninstall, run `make uninstall`.

### SteelSeries Arctis Nova 5 / 5X on the USB dongle

These headphones connect through a 2.4 GHz dongle, not Bluetooth. hbtray reads the
battery directly from the dongle (`/dev/hidraw*`), but by default only root can
access it. `make install-udev` installs
[`70-hbtray-steelseries.rules`](70-hbtray-steelseries.rules). The rule gives the
logged-in user (`uaccess`) access to **interface 3 only**, the status and battery
interface. No restart is needed, because hbtray picks up the access by itself.

The protocol (request `00 B0`, byte 3 of the reply is the percentage) comes from
[HeadsetControl](https://github.com/Sapd/HeadsetControl).

## Options

- `hbtray --any` shows the battery of any Bluetooth device, not only audio ones
  (for example gamepads or mice). Headphones still take priority.

## Security

- Runs as a normal user, with no root and no network access.
- The Bluetooth device name is sanitized before it reaches the tooltip. HTML
  characters are escaped, control characters are removed and UTF-8 is never cut in
  the middle of a character. Plasma renders tooltips as rich text, so without this
  a nearby device could inject formatting into the tooltip.
- All external values (the percentage from BlueZ and from the dongle) are clamped
  to 0–100.
- Built with hardening flags: PIE, full RELRO, stack protector and
  `_FORTIFY_SOURCE=3`.
- On the session bus it exposes only the StatusNotifierItem interface, and its
  methods do nothing.

## No percentage shown although Bluetooth headphones are connected

Check whether the headphones report their battery at all:

```bash
bluetoothctl info | grep -i battery
```

If there is no `Battery Percentage` line, the headphones are not sending their
battery level to BlueZ. In that case, set `Experimental = true` in the `[General]`
section of `/etc/bluetooth/main.conf` and restart the service:

```bash
sudo systemctl restart bluetooth
```

Then reconnect the headphones. Some headphones simply do not report their battery
over Bluetooth, and there is nothing hbtray can do about that.

## License

MIT, see [LICENSE](LICENSE).
