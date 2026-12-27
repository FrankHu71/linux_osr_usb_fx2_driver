# Debugging the USB-FX2

## Check USB enumeration and driver binding

Run `tests/fx2-test doctor` as the user experiencing the problem. It reads
Linux sysfs and briefly opens the matching node read-only, then closes it.
It does not send I/O to the board, change driver binding, or attach USB/IP
devices. It returns zero if at least one FX2 node can be opened. If USB/IP
is detected, `sudo usbip port` shows the remote endpoint.

On the Linux system that should own the board, run:

```sh
lsusb -d 0547:1002
lsusb -t
sudo journalctl -k -b -n 50
```

If `lsusb` does not show the board in a guest, check the USB/IP attachment
before rebuilding the driver. If it does, `lsusb -t` should show
`Driver=osrfx2` after loading the module. The driver will not take over an
interface that another driver already owns.

## Check Windows-hosted USB/IP

On Windows, `usbipd list` should show `0547:1002` as attached. In the Ubuntu
guest, `sudo usbip port` should show the corresponding import. After a
reboot or moving the board to a different host port, check the bus ID and
reattach it using the host's USB/IP configuration. Keep the USB/IP server
restricted to trusted connections; do not expose it to the LAN.

If the guest reports that the USB/IP virtual host controller is unavailable,
check for `vhci_hcd`. On Ubuntu it may require the running kernel's
`linux-modules-extra` package. Attaching the board does not load a locally
built `osrfx2.ko` after a guest reboot.

## Check the module and hardware

- **Invalid module format:** Compare `uname -r` with
  `modinfo -F vermagic src/osrfx2.ko`. Rebuild against the running kernel's
  headers. If the guest enforces module signatures, use a module signed by
  a key it trusts.
- **Permission denied or device busy:** Run the exerciser with `sudo`, make
  sure you are using the node from `ls -l /dev/osrfx2*`, and close other
  programs holding it open before testing or unloading the module.
- **Bulk timeout or mismatch:** Check attachment and binding again, then
  retry `sudo tests/fx2-test /dev/osrfx20 loopback 100`. A short transfer
  or a payload mismatch is a failed test, even if the device enumerates.
- **Intermittent bulk errors:** Run `sudo tests/fx2-test /dev/osrfx20
  loopback-endurance 30` to measure verified round trips, throughput,
  and latency. Results distinguish timeouts, short reads/writes, and
  payload mismatches. Bulk traffic can change the bar-graph mask.
- **Reconnect:** Run `sudo tests/fx2-test /dev/osrfx20 reconnect 30` and
  follow its prompts. For a VM, run `sudo usbip port` and then detach the
  FX2 from a second terminal with `sudo usbip detach -p PORT`. When
  prompted, reattach using `sudo usbip attach -r HOST -b BUSID`. Use the
  same physical or virtual USB port so the tool does not select another
  board. The report distinguishes disconnect, reopen, and bulk failures.
- **LED test:** Run `sudo tests/fx2-test /dev/osrfx20 led-test` and watch
  for all off, two alternating patterns, then all on. The tool checks the
  reported masks and attempts to restore the originals on failure or
  Ctrl+C. A disconnect can prevent restoration; the tool reports if
  either mask could not be restored.
- **Guided LED walk:** Run `sudo tests/fx2-test /dev/osrfx20 led-walk`.
  A `visual failure` is an operator observation even when the mask matched.
  A `hardware check failed` message means the tool could not set or verify
  the requested mask. The walk waits for an answer at each position.
- **Manual controls:** Toggle a switch and compare successive `switches`
  reads. To test a single display without the sequence, read its current
  mask, set a temporary mask (for example `bargraph 0x55` or
  `seven-segment 0x3f`), observe the display, and restore the saved mask.
