# 0001: Use QEMU/WHPX with Ubuntu for Windows-hosted testing

**Status:** Accepted

## Context

Development is possible on Windows, but the kernel module must be built and
loaded in Linux. A build or simulated loopback alone cannot validate USB
transfers on the physical FX2 board.

## Decision

Use a persistent Ubuntu Server 24.04 LTS guest under QEMU, accelerated by
Windows Hypervisor Platform (WHPX). Use SSH forwarded only to host loopback
for guest access. Connect the physical board with `usbipd-win` on the host
and Linux USB/IP (`vhci_hcd`) in the guest. Keep the USB/IP listener
restricted to trusted connections.

## Consequences

The same Linux guest can compile the module against its running kernel and
test the real board without installing the Windows FX2 driver or changing
Windows boot settings. Kernel updates may require matching headers and a
module rebuild. USB/IP attachment and loading the locally built driver are
separate steps after a reboot. None of the VM tooling is required for a
native Linux system with the board attached directly.
