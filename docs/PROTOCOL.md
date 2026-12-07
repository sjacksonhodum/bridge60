# HD60 S USB protocol notes

These notes were reverse engineered from Elgato Game Capture HD 2.11.14 on macOS by logging its IOUSBLib calls (see [CAPTURING.md](CAPTURING.md)). Inside Elgato's software the HD60 S is called **"BeddoRT"**, and its USB bridge chip is a **UB530**.

## Device

| | |
|---|---|
| USB ID | `0fd9:005e` ("Game Capture HD60 S") |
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

## Video stream

After `SET_INTERFACE(0, alt 2)`, the isochronous IN endpoint 0x83 delivers a continuous byte stream. Packet boundaries carry no meaning and there are no per-packet headers. Zero-length packets fill idle time.

The stream is BT.656-style:

```
FF 00 00 XY   <width*2 bytes of YUY2: Y0 U Y1 V ...>   FF 00 00 XY   ...
```

* `XY` is the standard timing-reference byte. Bit 6 = F (field), bit 5 = V (vertical blanking), bit 4 = H (EAV). Only SAV codes (H=0) were observed.
  * `0x80`: active line, field 0
  * `0xAB`: vertical blanking line
* A frame is the run of active lines between blanking periods. At 1080p60 each line is `FF 00 00 80` + 3,840 bytes.
* Colour is Rec.709 YCbCr 4:2:2, normally limited range (16–235).

## Audio

Audio is interleaved into the same byte stream, even in the middle of a line:

```
FF 00 FF NN   <NN*4 bytes>
```

`NN` was always `02`: two stereo frames of signed 16-bit little-endian PCM at 48 kHz, roughly every 2.9 video lines. These packets must be removed from the video data before lines are reassembled. A line that contains one is 12 bytes longer on the wire.

## Bandwidth

1080p60 YUY2 is 248.8 MB/s. Alt 2 provides 32 KiB × 8,000 microframes/s = 262 MB/s, so the card bursts full packets during active video and sends zero-length packets in blanking.
