# HD60 S USB protocol notes

These notes were reverse engineered from Elgato Game Capture HD 2.11.14 on macOS by logging its IOUSBLib calls (see [CAPTURING.md](CAPTURING.md)). Inside Elgato's software the HD60 S is called **"BeddoRT"**, and its USB bridge chip is a **UB530**.

## Device

| | |
|---|---|
| USB ID | `0fd9:005e` ("Game Capture HD60 S"); some units report `0fd9:0074` and behave the same |
| Speed | USB 3.0 SuperSpeed (5 Gb/s) |
| Class | vendor specific (`ff/00/00`), so no macOS driver binds to it |
| Config | 1 configuration, 2 interfaces |

| Interface | Alt | Endpoint | Type | Notes |
|---|---|---|---|---|
| 0 | 0 | 0x83 | isoch, 0 bytes | idle |
| 0 | 1–3 | 0x83 | isoch, 1024 × burst | alt 2 = 32 KiB per microframe (used) |
| 0 | 4 | 0x83 | bulk 1024 | not used by Game Capture HD on macOS |
| 1 | 0 | 0x81 | interrupt 64 | HDMI/status events (not needed for capture) |

## Control requests (EP0, vendor, recipient = device)

| bmRequestType | bRequest | wValue | Meaning (best guess) |
|---|---|---|---|
| 0x40 / 0xC0 | 0xC0 | 0x5066 | **I2C bridge.** OUT data = `[addr8, reg, value…]`, IN reads the last addressed register. Chips seen: `0x9A/0x9B` and `0x9C–0xAD` (HDMI receiver pages), `0xD4/0xD5`, others. |
| 0x40 | 0xC0 | 0x509C | Bridge register write, 2 data bytes (≈2,170 writes during init) |
| 0x40 | 0xC0 | 0x5098 | Bridge register write, 2 bytes |
| 0x40 | 0xC1 | 0xC039 / 0x4134 / 0x4034 | GPIO / reset lines |
| 0xC0 | 0xC1 | 0x0039 | Read GPIO / ready state (1 byte, `01` = ready) |
| 0x40 | 0xC2 | 0 | Bridge reset/start |
| 0x40 | 0xC6 | 0x0000 idx 0x0100 | Stream control |
| 0x40 | 0xC6 | 0x0064 idx 0x0101, 44 bytes | Stream/format parameter block |
| 0x40 | 0xC7 | 0x0064 | Timing/clock setup |
| 0x40 | 0xEC | 0, 10 bytes | Bridge config block (`b8 22 … ca`) |

The full init is about 3,600 requests and takes about 3.5 s. bridge60 replays it verbatim from [`src/init_seq.h`](../src/init_seq.h), keeping the original timing. Game Capture HD runs init twice: once, then again after it has read the input format. No firmware is uploaded; the 27 KB `ub530_v200819.bin` shipped with Game Capture HD is only used by its firmware *updater*.

## Per-source settings (what a static replay gets wrong)

The recorded init was captured with an RGB 1080p60 source, and two settings depend on the input:

**Colour-space converter.** The HDMI receiver is I2C chip `0x9C`, reached through `0x509C` writes of `[reg, value]`, where reg `0x00` selects the bank. Reads are `0x5066` OUT `[0x9D, 0x01, reg]` followed by a 1-byte IN. Bank 0 regs `0x92`–`0xA4` (plus reg `0x03`) hold the CSC:

| Input | reg 0x03 | 0x92 | 0x93–0xA4 |
|---|---|---|---|
| RGB | `c8` | `40` | RGB→YCbCr matrix `08 02 03 65 7e 28 78 b9 0b 65 79 d6 7f 45 01 27 08 02` |
| YCbCr | `c0` | `62` | identity `10 00 00 00 00 00 00 00 10 00 00 00 00 00 00 00 10 00` |

The receiver is an MStar MST3367. The input type comes from the source's AVI InfoFrame:

| Bank, reg | Meaning |
|---|---|
| 2, `0x0B` | packet-received flags; bit 3 = AVI InfoFrame seen. **Not** InfoFrame data |
| 2, `0x48`… | AVI InfoFrame data bytes 1…; in `0x48`, bits 6:5 = `00` RGB, `01` 4:2:2, `10` 4:4:4 (bit 7 is a chip flag) |
| 1, `0x01` | bit 2 = HDMI; clear = DVI (no InfoFrames, always RGB) |

With the RGB matrix on a YCbCr source, black (16,128,128) is converted as R=128 G=16 B=128, so the picture turns purple. With the identity matrix on an RGB source, black (0,0,0) is read as Y=0 Cb=0 Cr=0, so black turns green and white turns pink. bridge60 0.1.1 to 0.2.0 read the colour space from `0x0B` by mistake, which did exactly that on sources like the Switch 2.

**Audio packing interval.** Chip `0xD4`, 16-bit register `0x002A` (written as `0x5066` OUT `[D4 00 2A val]`), sets how often the bridge inserts audio into the stream. Game Capture HD writes `0x6E` for 1080p60 and `0x37` for 1080i60. With the wrong value, audio arrives at a multiple of the real rate (e.g. 24 kHz). The delivered rate is inversely proportional to the value, so bridge60 measures the sample rate every 2 s and rescales the value until it lands on 48 or 44.1 kHz.

After streaming starts, Game Capture HD also sends `0xC6` (`wValue 0x0064`, `wIndex 0x0101`) with a 44-byte list of `[reg, bank|0x80, mask, 0]` entries. It appears to tell the bridge which receiver registers to watch for changes (AVI InfoFrame, timing) and report on the interrupt endpoint.

## HDMI out (TV passthrough)

The HDMI OUT port is driven by an ITE IT66121 transmitter at I2C `0x9A` (reads `0x9B`). The card's microcontroller configures it without help from the host. Useful registers: `0x04` bit 3 = video held in reset, `0x0E` bit 6 = TV connected and bit 5 = TV powered, `0xC1` bit 0 = mute (black picture).

Game Capture HD takes the transmitter over and mutes it during init. The recorded init has `0xC1 = 1` eight times but never `0xC1 = 0`, so replaying it left the TV black until the card was replugged (#2). bridge60 therefore skips every `0x9A` write. The finding that the host can leave this chip alone comes from [Kusqqq/hd60s-linux-driver](https://github.com/Kusqqq/hd60s-linux-driver).

## Interlaced input

1080i sources produce fields marked with `XY = 0xC7` (field 1, active) and `0xEC` (field 1, blanking), alongside `0x80`/`0xAB` for field 0. bridge60 weaves the two fields into one 1080-line frame (1080i60 → 30 fps). Game Capture HD shows the same signal as "1080p30".

## Video stream

After `SET_INTERFACE(0, alt 2)`, the isochronous IN endpoint 0x83 delivers a continuous byte stream. Packet boundaries carry no meaning and there are no per-packet headers. Zero-length packets fill idle time.

The stream is BT.656-style:

```
FF 00 00 XY   <width*2 bytes of YUY2: Y0 U Y1 V ...>   FF 00 00 XY   ...
```

* `XY` is the standard timing-reference byte. Bit 6 = F (field), bit 5 = V (vertical blanking), bit 4 = H (EAV). Only SAV codes (H=0) were observed.
  * `0x80`: active line, field 0
  * `0xAB`: vertical blanking line
  * `0xC7` / `0xEC`: same as above for field 1 (interlaced sources)
* A frame is the run of active lines between blanking periods. At 1080p60 each line is `FF 00 00 80` + 3,840 bytes.
* Colour is Rec.709 YCbCr 4:2:2, normally limited range (16–235).

## Audio

Audio is interleaved into the same byte stream, even in the middle of a line:

```
FF 00 FF NN   <NN*4 bytes>
```

`NN` is the number of stereo frames that follow (2 or 3 observed): stereo frames of signed 16-bit little-endian PCM at 48 kHz, roughly every 2.9 video lines. These packets must be removed from the video data before lines are reassembled. A line that contains one is 12 bytes longer on the wire.

## Bandwidth

1080p60 YUY2 is 248.8 MB/s. Alt 2 provides 32 KiB × 8,000 microframes/s = 262 MB/s, so the card bursts full packets during active video and sends zero-length packets in blanking.
