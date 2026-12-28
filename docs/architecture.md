# Driver architecture

The out-of-tree module in [`src/`](../src/) binds to the vendor-specific
interface of the OSR USB-FX2 Learning Kit (`0547:1002`). Probe requires bulk
OUT endpoint `0x06` and bulk IN endpoint `0x88`, then registers a root-only
miscellaneous character device named `/dev/osrfx2N`. The first board is
normally `/dev/osrfx20`. Optional interrupt IN endpoint `0x81` provides
switch events independently of the bulk endpoints.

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
  dispatches the existing requests as vendor control transfers.
- Endpoint `0x81` sends a one-byte switch mask. On physical hardware the
  captured interrupt masks `0x12`, `0x92`, and `0x93` matched one-shot
  reads after three switch transitions. The driver resubmits one interrupt
  URB while bound, ignores reports of other lengths and consecutive
  duplicate masks, and retains the latest unread mask. An open clears
  already queued data. Several changes before a read may coalesce.
- If the interrupt URB fails with a stall or a transient error such as
  `EPROTO`, the driver retries 100 ms later from a work item. After a stall
  it first clears the halt (`CLEAR_FEATURE(ENDPOINT_HALT)` with the driver's
  2 s timeout, then `usb_reset_endpoint()`). Waiters do not see these
  errors. If ten retries in a row fail without a successful URB completion,
  the driver stops and reports the last error to waiters. Cancellation and
  disconnect statuses are never retried. Disconnect wakes waiters with
  `ENODEV` first, then waits for a running retry, at most one 2 s request.
- `OSRFX2_WAIT_SWITCH_EVENT` waits for a mask without using the bulk stream.
  It returns `EAGAIN` on a nonblocking file with no pending event; `poll()`
  exposes event readiness through `POLLPRI`. Disconnect wakes waiters
  (`ENODEV`) and cancels the URB before releasing the interface. An open
  file pins the module; close clients before unloading it.

The [`fx2-test` exerciser](../tests/fx2-test.c) uses the same header and opens
the character device. Its loopback check compares both transfer sizes and
payload bytes. It is an integration test: run it against the physical board,
connected directly or over USB/IP, or against the
[software simulator](../src/simulator/README.md) when no board is available.
Only a run on the physical board validates real USB hardware behavior.
