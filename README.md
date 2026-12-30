# HMB2260 web server

Turns an Arcadyan HMB2260 (a KPN TV set-top box) into a small Linux web server with a
command line, with the help of an ESP32.

The box stops at its boot prompt (`CFE>`) after power-up. The ESP32 sees that, sends Linux over
the serial port (about 30 seconds) and starts it. Linux runs entirely from memory:
**nothing is written to the box's flash**.

## What it does

- Starts by itself after every power-up, without a PC
- Serves the files in `linux/www`, plus `/api/status` (JSON)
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

## Files

| Path | Purpose |
|---|---|
| `HMB2260_AutoStart/` | ESP32 program that starts the box |
| `HMB2260_SerialReader/` | ESP32 program that only shows the box's serial output |
| `upload-test.ps1` | sends a tiny "hello" program to the box |
| `linux/init.c` | process 1: web server, DHCP client |
| `linux/loader.c` | small program that receives Linux on the box |
| `linux/upload-linux.ps1` | sends Linux from a PC instead, through either ESP32 program |
| `linux/flash_ro.c`, `linux/backup-flash.py` | read-only flash backup (see below) |
| `linux/port/` | kernel patches from the bcm7429-linux port |

## Backing up the flash

`bash linux/02-build.sh backup` builds a separate version with a read-only flash driver. Load it with
`linux/upload-linux.ps1 -Image out-backup`, then run
`linux/backup-flash.py http://<address> <code from linux/out-backup/token.txt> flash-backup`.

A backup contains the identity data of your box. **Never publish it.** `.gitignore` leaves it out.

## Licence and credits

This project is licensed under the [GNU General Public License, version 2](LICENSE) (GPL-2.0).
It builds on:

- [bcm7429-linux](https://github.com/lehuymanhtan/bcm7429-linux) (GPL-2.0): the files in
  `linux/port/`, and the basis of `linux/add-quirk.py` and `linux/hmb2260.dts`
- [Linux](https://kernel.org) and [BusyBox](https://busybox.net) (GPL-2.0), and
  [musl](https://musl.libc.org) (MIT), downloaded during the build


## Note
This project is made by using claude opus 5.6 on high. This is a personal project to see what I can do with hardware that I have laying around.
