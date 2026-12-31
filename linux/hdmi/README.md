# HDMI for the HMB2260

A small framebuffer driver that puts the box's command line on a TV, and a program that shows test
pictures. This is a separate version of the Linux image: the normal website version and the ESP32
program do not contain it. The website works in both.

**Status: works on a real HMB2260** at 720p and 1080p.

![The command line, copied from the box's display memory](../../docs/hdmi-terminal.png)

## Try it

The image is loaded into the box's memory over the serial cable. Nothing is written to its flash.

1. Build it: `bash linux/02-build.sh hdmi` (see the main README for what you need). Test it on an
   emulated computer with `bash linux/03-test.sh hdmi` if you like.
2. Connect the HDMI cable. In the Serial Monitor, type `!stop` and then `reboot`, and wait for `CFE>`.
   Close the Serial Monitor.
3. Load it from Windows, which takes about 5 minutes: `linux\upload-linux.ps1 -Image out-hdmi`
4. The command line appears on the TV. Open the Serial Monitor again to type.

To return to the normal version, restart the ESP32 and then the box.

## The terminal

There is one command line, visible in two places. Type it in the Serial Monitor; the TV shows the same
text. At 1080p there is room for 120 columns and 33 lines. `!c` is Ctrl+C, as always.

- Kernel messages go to serial only.
- A USB keyboard does not work: this version has no USB support.
- There is no password. Everyone who sees the TV can read along.
- If HDMI does not start, the command line over serial works as usual.

## Test pictures

| Command | Effect |
|---|---|
| `hdmi-test run [720p\|1080p]` | start the output, draw colour bars and show the details |
| `hdmi-test start [720p\|1080p]` | only start the output |
| `hdmi-test terminal [720p\|1080p]` | back to the command line, or change its resolution |
| `hdmi-test draw <pattern>` | `bars` `rgb` `gradient` `shapes` `red` `green` `blue` `white` `grey` `black` |
| `hdmi-test info` | mode, pixel format, memory address, connected screen, measured refresh rate |
| `hdmi-test hold <seconds>` | keep checking that the picture memory does not change |
| `hdmi-test stop` | switch the output off |
| `hdmi-test read <address> [count]` | show clock or display registers; `--------` does not exist |
| `hdmi-test write <address> <value>` | change one |
| `hdmi-test watch <address> <count> [seconds]` | show which registers change |

Other programs can use `/dev/fb0` in the usual way: set `/dev/tty1` to `KD_GRAPHICS` so the terminal
keeps off the screen, then `mmap` it and write 32-bit pixels, `0x00RRGGBB`, from line `yoffset` on.

## What was found out

| Question | Answer |
|---|---|
| Chip | The box is sold as BCM7241B0, but its chip id register says `74290010`: BCM7429 B0 |
| Display controller | Broadcom BVN (feeder and compositor), VEC (timing) and HDMI_TX, all inside the chip |
| Firmware needed | None. Everything is set with registers |
| Does CFE start HDMI? | No. Its program contains no display register addresses, and on the box the transmitter was still in reset with its 640x480 defaults |
| Existing driver | Mainline Linux has none. The [bcm7429-linux](https://github.com/lehuymanhtan/bcm7429-linux) port has one (GPL-2.0) that this driver is based on |
| Original TV software | Not usable: it is in encrypted partitions. The readable partition holds only settings |

DRM/KMS was not chosen: it would need a much larger driver to do the same.

## How it starts

A pixel travels like this:

```
memory -> GFD_0 -> CMP_0 -> VEC -> HDMI_TX -> HDMI_TX PHY -> connector
          feeder   compositor  timing  transmitter  outputs
```

`init` starts `hdmi-term`, which switches HDMI on, runs the shell in a pseudo terminal and copies its
text to `/dev/tty1` (the TV) and to serial. Linux's own text console (fbcon) draws the letters.

`HMB_HDMI_START` on `/dev/fb0` does the following, and reports each step on the serial console:

1. Switch on the clocks, then read one register of all nine blocks. If one does not answer, stop.
2. Stop the display lists (RDC) that may still be active.
3. Reset HDMI_TX, set the PLLs, the video timing and the rate manager, then the transmitter. The
   values are in `bcm7429_modes.h`, unchanged from the port.
4. Clear the InfoFrame memory and send only the message that describes the picture.
5. Give RDC a list of register writes that it repeats at every vertical sync. This keeps the feeder
   reading the picture from memory.

For the text console the kernel draws in cached memory and writes the changes back at once, as the
port does. Scrolling moves the start address in the RDC list, so only the new line is drawn. That
gives about 600 lines per second at 1080p.

Differences from the port's driver that turned out to matter on this box:

- **InfoFrame memory is random after power-up.** In 720p the original driver sends four messages but
  fills only two. The first start gave a black screen; with step 4 it works immediately.
- **Edges.** The original tells the screen that the picture may be cropped. The TV did that. Now it is
  announced as a computer picture that must not be cropped, and all edges are visible.
- **Reading a register that does not exist** gives a bus error, which this processor reports two
  instructions late. The kernel's own `get_dbe()` misses that, so the driver has its own safe read.

Registers found by experiment, not from documentation:

| Register | Meaning |
|---|---|
| `106a098c` bit 0 | 1 when a screen is connected |
| `106a0ab8` bits 0-3 | become 1 when the cable is out |
| `106a0920`-`106a0948` | the transmitter's own measurement of the video timing |
| `106a0928` bit 26 | drops during every vertical sync; used to measure the refresh rate |
| `106a0890` | the port calls this a wire order for its circuit board; changing it had no visible effect here |

Safety: the driver can only reach clock and display registers. The flash controller is out of its
reach, and it does nothing until a program asks for it; here `hdmi-term` does so at start-up. In this test version a kernel error restarts
the box.

## What was tested, and how

| Tested | Compiled | Emulator | Real HMB2260 |
|---|---|---|---|
| Register writes identical to the port's driver, apart from the differences above | | yes, on the PC | |
| Driver interface: start, stop, both modes, all patterns read back | yes | yes, with imitation registers | **yes** |
| Refused addresses and missing hardware | yes | yes, with imitation registers | |
| 720p colour bars, also at the first start after power-up | yes | | **yes, seen on a screen** |
| 1080p shapes: right colours, all four edges visible | yes | | **yes, seen on a screen** |
| 60 seconds steady at 1080p, while the website served 29,465 pages without an error | yes | | **yes** |
| Terminal: text readable on the TV | yes | | **yes, seen on a screen** |
| Terminal: typing, scrolling, Ctrl+C, restart, switching to pictures and back | yes | yes | **yes** |
| Scrolled text is pixel for pixel equal to freshly drawn text | yes | yes | **yes** |
| Refresh rate 59.94 Hz in both modes | yes | | **yes, measured in the transmitter** |
| Picture returns after unplugging and plugging in the cable | | | **yes** |

The emulator does not have this display hardware. Its tests say nothing about a real picture.

## Limits and open questions

- Tested with one screen (1080p). The screen's list of supported modes (EDID) is not read, so 720p or
  1080p is sent without asking. Both are at 59.94 Hz.
- No sound, HDCP, scaling or double buffering. Drawing directly can show a torn picture for a moment.
- The picture memory takes 16 MB of the 256 MB that Linux uses, also when HDMI is off.
- Reading picture memory is slow, because it is not cached. Writing a full 1080p picture takes about 0.2 s.
- During one cable test the network and part of the display hardware stopped until the box was
  restarted, while cables were being moved. It did not happen again when only the HDMI cable was
  pulled. The cause was not found.
- The longest run so far was a little over an hour.
