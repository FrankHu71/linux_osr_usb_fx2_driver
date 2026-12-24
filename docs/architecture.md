# Driver architecture

The out-of-tree module in [`src/`](../src/) binds to the vendor-specific
interface of the OSR USB-FX2 Learning Kit (`0547:1002`). Probe requires bulk
OUT endpoint `0x06` and bulk IN endpoint `0x88`, then registers a root-only
miscellaneous character device named `/dev/osrfx2N`. The first board is
normally `/dev/osrfx20`. The driver does not consume interrupt endpoint `0x81`.

## I/O and lifetime

- The device permits one open file at a time. A mutex serializes I/O and
  protects the connection state; a reference keeps the instance alive while
  a file remains open. On unplug, the driver deregisters the node and further
  I/O on open handles fails with `ENODEV`.
- Bulk reads and writes are synchronous, limited to the smaller of the two
  endpoint packet sizes, and time out after two seconds per USB request.
  Pair each loopback write with a read of the same size.
- The [shared ioctl header](../src/osrfx2_ioctl.h) defines one-byte requests
  for switches, the LED bar graph, and the seven-segment display. The module
  dispatches them as vendor control transfers. Switch reads are polled on
  demand, not delivered as interrupt events.

The [`fx2-test` exerciser](../tests/fx2-test.c) uses the same header and opens
the character device. Its loopback check compares both transfer sizes and
payload bytes. It is an integration test that requires the physical board;
USB/IP is only a way to connect that board to a Linux guest.
