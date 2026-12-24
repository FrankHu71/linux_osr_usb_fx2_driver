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
