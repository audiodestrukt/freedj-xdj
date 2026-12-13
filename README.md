# freedj-xdj

FreeDJ on the XDJ-1000MK2, with a rear-USB RAM bootstrap under development.

Resume here: [USB bootstrap handoff](docs/usb-bootstrap-handoff.md), including
the latest physical-deck checks and remaining upload work.

The firmware source is imported from freedj-esp's existing cdj2000 target,
including its XDJ board support and the shared playback/Link code it needs.
The original layout is retained to preserve build paths. See ORIGIN.txt and
LICENSE. Historical emulator results are documented in cdj2000/README.md;
this extracted repository has not yet been rebuilt or tested on hardware.

Build: `make`. Emulator tests: `make test`. The build uses Docker toolchains
as described in cdj2000/README.md.

## Confirmed on the physical deck

Stock 1.45 diagnostic handshake and memory reads work over USB HID.
The GD command-table pointer was changed through its uncached alias to the
stock version handler. GD returned 1.45; the original pointer was restored
and read back successfully. This proves RAM pointer writes and redirected
execution, not execution of uploaded instructions.

Host tools: `host/xdj_probe.py --verify-145` and
`host/xdj_hook_test.py --run` (the latter temporarily modifies RAM).

## Next: load our image

The existing image links at 0xA8000000 and enters at 0xA8000800. Uploading
it directly there while stock firmware runs would overwrite the running
system. Establish a reserved staging region and a returning uploaded-code
probe first. Then implement a small resident USB loader, followed by a
relocation/takeover trampoline that quiesces interrupts and DMA, copies the
staged image, establishes CPU state and enters FreeDJ. The new firmware
needs USB-device support for repeated uploads after takeover; its current
USB-stick host driver does not provide that service.

RAM reservation, cache handling, takeover and physical board initialization
remain unverified. There is no working arbitrary-image loader yet.

Firmware implementation remains in cdj2000/; host bootstrap investigation
is in host/ and research/. No vendor firmware or unpacked images are included.

## Credits

- [Ben Versluis](https://github.com/benversluis) made the XDJ-700 install
  work on a real deck (#2): he found its HID shell on the second USB
  controller, relocated the fast loader to its scratch gap, found staging RAM
  stock leaves alone, and added the installer's diagnostic modes and its
  simulated-deck test suite (`make test-web`). See
  [The WebHID loader](docs/web-loader.md).
