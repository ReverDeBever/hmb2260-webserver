# HMB2260 web server

Turns an Arcadyan HMB2260 (a KPN TV set-top box) into a small Linux web server with a
command line, with the help of an ESP32.

The box stops at its boot prompt (`CFE>`) after power-up. The ESP32 sees that, sends Linux over
the serial port (about 30 seconds) and starts it. Linux runs entirely from memory:
**nothing is written to the box's flash**.

![The dashboard: CPU, memory and network at a glance, with graphs](docs/dashboard.png)

## What it does

- Starts by itself after every power-up, without a PC
- Serves the files in `linux/www`
- Shows a live system dashboard at `/dashboard`: CPU, memory, network, storage and half an hour of history
- Gets its address by DHCP
- Gives a BusyBox command line (93 commands) on the serial console
- Drops to a slower speed on bad wiring and resumes interrupted transfers

## Hardware

- Arcadyan HMB2260: Broadcom BCM7241B0, MIPS32 r1, 1 GB memory
- ESP32 with at least 4 MB flash

| HMB2260 | ESP32 |
|---|---|
| TX | GPIO16 |
| RX | GPIO17 |
| GND | GND |

Use 3.3 V logic only, and do not connect the box's VCC. Connect the box to a router with a
network cable.

This works on a box that stops at `CFE>`. One that still starts its original TV software has not
been tried.

## Build

The Linux image is not in this repository, so build it once. You need Ubuntu 24.04 (WSL is fine):

```sh
apt install bc bison cpio curl flex gcc g++ gcc-mipsel-linux-gnu libelf-dev libssl-dev \
    make patch python3 qemu-system-mips xz-utils
bash linux/01-unpack.sh     # downloads about 155 MB: Linux, musl and BusyBox
bash linux/02-build.sh      # writes HMB2260_AutoStart/payload.h
bash linux/03-test.sh       # optional: tests everything on an emulated computer
```

Run these as root. They work in `/root/hmb`; set `HMB=<directory>` to use another place.

Then open `HMB2260_AutoStart/HMB2260_AutoStart.ino` in Arduino IDE:

1. Board: **ESP32 Dev Module**. Partition Scheme: **Huge APP**.
2. Upload. If it does not connect, hold BOOT, tap RST and keep holding BOOT.

## Use

Serial Monitor: 115200 baud, line ending **Newline**.

| Command | Effect |
|---|---|
| `!stop` | do not start Linux automatically (until the ESP32 restarts) |
| `!boot` | start Linux now |
| `!c` | Ctrl+C: stop the running command |
| anything else | is sent to the box |

On the box, `website` shows the address, `fixed-ip a.b.c.d` sets one and `reboot` restarts it.
The website's files are in `/www`; changes there are lost at the next restart. To keep a change,
edit `linux/www`, run `02-build.sh` and upload the sketch again.

There is no password or encryption. Keep it on your home network.

## Dashboard and API

The dashboard asks for new values every two seconds. The box itself measures all the time and
remembers the last 30 minutes, so the graphs are filled as soon as you open the page.

![Details: memory, storage, network interfaces and system](docs/dashboard-details.png)

<p>
  <img src="docs/dashboard-light.png" width="68%" alt="The same dashboard in the light theme">
  <img src="docs/dashboard-phone.png" width="21%" alt="The dashboard on a phone">
</p>

`GET /api/status` returns the current values. What the box cannot tell is `null`.

| Field | Meaning |
|---|---|
| `uptime`, `memTotalKb`, `memFreeKb`, `requests` | as in version 1.0 |
| `sample` | number of the newest measurement |
| `cpu` | `usagePercent` (over 2 s), `load` (1, 5, 15 min), `temperatureC`, `cores`, `model`, `instructionSet`, `bogoMips` |
| `memory` | `totalKb`, `usedKb` (total minus available), `freeKb`, `availableKb`, `cachedKb`, `buffersKb`, `usedPercent` |
| `network` | `gateway` and `interfaces`: `name`, `ip`, `netmask`, `mac`, `state`, `duplex`, `speedMbps`, `mtu`, `rxRate` and `txRate` (bytes per second), and `Bytes`, `Packets`, `Errors` and `Dropped` for `rx` and `tx` |
| `system` | `hostname`, `machine`, `architecture`, `kernel`, `kernelBuild`, `processes` (kernel tasks included), `running` |
| `filesystems` | `mount`, `device`, `type`, `totalKb`, `usedKb`, `availableKb` |

`GET /api/history?since=N` returns the measurements after number `N`, or all 900 without `since`:

```json
{"intervalMs":2000,"from":0,"to":3,"cpuPercent":[0.0,1.5,0.4],"memUsedKb":[7768,7768,7780],
 "rxRate":[120,988,460],"txRate":[0,1079,900]}
```

Limits of this box:

- **No CPU temperature.** Linux has no sensor driver for this chip. If one appears under
  `/sys/class/thermal` or `/sys/class/hwmon`, it is shown automatically.
- **Storage means files in memory**, at most half of it. The box's flash is not visible, on purpose.
- **One processor core and 256 MB** are in use, because the board description enables no more.

## Files

| Path | Purpose |
|---|---|
| `HMB2260_AutoStart/` | ESP32 program that starts the box |
| `HMB2260_SerialReader/` | ESP32 program that only shows the box's serial output |
| `upload-test.ps1` | sends a tiny "hello" program to the box |
| `linux/init.c` | process 1: web server, DHCP client |
| `linux/metrics.h` | measurements for the dashboard, `/api/status` and `/api/history` |
| `linux/www/` | home page and dashboard, without external libraries |
| `linux/loader.c` | small program that receives Linux on the box |
| `linux/upload-linux.ps1` | sends Linux from a PC instead, through either ESP32 program |
| `linux/flash_ro.c`, `linux/backup-flash.py` | read-only flash backup (see below) |
| `linux/hdmi/` | HDMI driver, terminal on the TV and test pictures (see below) |
| `docs/` | screenshots |
| `linux/port/` | kernel patches from the bcm7429-linux port |

## HDMI: the command line on a TV

`bash linux/02-build.sh hdmi` builds a separate version that also shows the command line on a TV, at
720p or 1080p. You type over the serial cable. It works on the real box and needs no firmware.
[How to use it, how it works and what was tested](linux/hdmi/README.md).

![The command line on the TV](docs/hdmi-terminal.png)

## Backing up the flash

`bash linux/02-build.sh backup` builds a separate version with a read-only flash driver. Load it with
`linux/upload-linux.ps1 -Image out-backup`, then run
`linux/backup-flash.py http://<address> <code from linux/out-backup/token.txt> flash-backup`.

A backup contains the identity data of your box. **Never publish it.** `.gitignore` leaves it out.

## Licence and credits

This project is licensed under the [GNU General Public License, version 2](LICENSE) (GPL-2.0).
It builds on:

- [bcm7429-linux](https://github.com/lehuymanhtan/bcm7429-linux) (GPL-2.0): the files in
  `linux/port/`, and the basis of `linux/add-quirk.py`, `linux/hmb2260.dts` and the HDMI driver
- [Linux](https://kernel.org) and [BusyBox](https://busybox.net) (GPL-2.0), and
  [musl](https://musl.libc.org) (MIT), downloaded during the build


## Note
This project is made by using claude opus 5.6 on high. This is a personal project to see what I can do with hardware that I have laying around.
