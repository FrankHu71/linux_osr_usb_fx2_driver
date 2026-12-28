# Development log

## Initial driver and hardware bring-up

- Implemented the Ubuntu USB module and `fx2-test` for bulk loopback and
  switch/display controls. Initial build and non-hardware checks did not
  establish that physical USB transfers worked.
- Connected the board to the Ubuntu VM via USB/IP. The guest enumerated
  `0547:1002` at 480 Mbps. On Ubuntu kernel `6.8.0-155-generic`,
  all 100 physical 64-byte loopbacks matched, and switch, bar graph, and
  seven-segment reads succeeded.

## Standalone repository layout

- Separated the module build from the hardware test utility and moved
  build and test instructions to the root README.
- Recorded the Windows-hosted VM setup in
  [ADR 0001](decisions/0001-vm-selection.md) and documented
  [common debugging steps](debugging.md).

## Driver labs

- Added Labs 1-13 in [`src/labs/`](../src/labs/), one pull request each
  (#15-#18, #28-#34, #36, #37) plus a Lab 10 locking fix (#35). Each lab is a
  standalone module or script with a guide. The lab modules bind to the same
  interface as the main driver, so load only one FX2 module at a time. Each
  pull request records its test on the physical board over USB/IP.

## Software simulator

- Added [`src/simulator/fx2sim.py`](../src/simulator/README.md) (#39), a
  standard-library USB/IP server that presents the board to Linux through
  `vhci-hcd`. The unmodified driver, labs, `fx2-test`, and PyUSB run against it
  when no board is available. Simulator results do not replace a test on the
  physical board.
- Added the Tkinter front panel `fx2simgui.py` (#41). It is a view over the
  simulator engine's public API and shows the bar graph, the seven-segment
  display, and clickable DIP switches.
