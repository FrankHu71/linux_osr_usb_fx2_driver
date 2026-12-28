# Changelog

## Unreleased

- Added `src/simulator/fx2simgui.py`, a Tkinter front panel for the simulator that
  shows the bar graph and seven-segment display and has clickable DIP switches.
- Added `src/simulator/fx2sim.py`, a Python USB/IP simulator of the FX2 board
  with switch, LED, bulk loopback, and unplug support, so the driver, labs, and
  `fx2-test` can run without hardware.
- Added `watch-switch-events` and an opt-in ioctl for interrupts on the FX2
  switch endpoint, without changing the bulk or polling APIs.
- Added `fx2-test reconnect` to verify that a stale device handle fails and
  run a short loopback after the FX2 reconnects.
- Added `fx2-test loopback-endurance` for timed USB soak tests with throughput,
  latency, and error reporting.
- Added `fx2-test doctor` for read-only USB, driver, and device access diagnostics.
- Added `fx2-test led-walk` for guided, individual LED checks with separate
  visual and hardware failures and restoration of the original masks.
- Added `fx2-test watch-switches` to report timestamped switch changes and
  sampled transients with per-switch debounce.
- Added an opt-in `fx2-test led-test` command to exercise both LED displays,
  verify mask readback, and restore their original settings.
- Split the kernel module and hardware test utility into `src/` and `tests/`, with independent build targets.
- Documented the driver architecture, hardware troubleshooting, VM selection, and contribution workflow.
- Preserved the device name, ioctl ABI, and test utility commands.
