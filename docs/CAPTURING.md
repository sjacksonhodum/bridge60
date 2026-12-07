# Capturing Game Capture HD's USB traffic

This is how the init sequence in `src/init_seq.h` was obtained. You only need to do this if your HD60 S doesn't work with the shipped sequence, for example because it has different firmware, or if you're adding support for another card.

Wireshark can't capture USB on Apple Silicon Macs. Instead, `tools/usbhook.c` is injected into Game Capture HD and logs every IOUSBLib call. That's possible because Elgato signed the app with the `allow-dyld-environment-variables` and `disable-library-validation` entitlements.

```sh
# Game Capture HD is an Intel app (it runs under Rosetta), so the hook must be x86_64.
clang -arch x86_64 -dynamiclib -O1 -o usbhook.dylib tools/usbhook.c -framework IOKit -framework CoreFoundation

mkdir -p capture
# Launch the binary directly; tools in /usr/bin (nohup, env...) strip DYLD_* variables.
cd "/Applications/Game Capture HD.app/Contents/MacOS"
USBHOOK_DIR=$OLDPWD/capture DYLD_INSERT_LIBRARIES=$OLDPWD/usbhook.dylib ./Game\ Capture\ HD
```

Let it show video for a few seconds, then quit it normally (Cmd-Q). Killing it mid-init can leave the card wedged until it resets itself or is replugged.

* `capture/usb.log`: every control request with its data, alt-setting changes and isochronous submissions.
* `capture/raw.bin`: the raw video stream (records of `'R', pipe, len32le, payload`), capped at 400 MB.

Generate a new init sequence from the log:

```sh
python3 tools/log2seq.py capture/usb.log > src/init_seq.h
```

If you do this because your card needed it, please open an issue or PR with the log. Include your card's `bcdDevice` (`ioreg -p IOUSB -l -n "Game Capture HD60 S" | grep bcdDevice`).
