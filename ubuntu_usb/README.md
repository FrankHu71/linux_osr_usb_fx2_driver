# OSR USB-FX2 on Ubuntu

`osrfx2` is an out-of-tree Linux USB driver for the OSR USB-FX2 Learning Kit
(`0547:1002`). It exposes bulk loopback (OUT `0x06`, IN `0x88`) and synchronous
switch and LED controls through `/dev/osrfx2N`. The module is independent of
the Windows DMF driver; no firmware is installed or modified.

## Build and load

On Ubuntu, with headers for the kernel you are running:

```sh
sudo apt install build-essential linux-headers-$(uname -r) usbutils
cd ubuntu_usb
make
lsusb -d 0547:1002
sudo insmod ./osrfx2.ko
ls -l /dev/osrfx2*
```

If Ubuntu enforces module signatures, use a module signed by a key the running
kernel already trusts. No Windows boot settings or Windows drivers are needed.
If another Linux driver already owns the interface, the sample will not take
it over. Check `lsusb -t` when diagnosing a missing device node.

## Test

```sh
sudo ./fx2-test /dev/osrfx20 loopback 100
sudo ./fx2-test /dev/osrfx20 switches
sudo ./fx2-test /dev/osrfx20 bargraph
sudo ./fx2-test /dev/osrfx20 seven-segment
```

Loopback compares 100 distinct 64-byte writes with their readbacks and fails
on a mismatch or short transfer. To verify the switches, toggle one and read
the mask again. To test the displays, supply a byte mask (for example
`bargraph 0x55` or `seven-segment 0x3f`), observe the LEDs, and restore the
previous mask afterward. Only `0547:1002` is supported.

The node is root-only by default and allows one open file at a time. Bulk
reads and writes block for up to two seconds per USB request and each transfers
at most one USB packet. When using `read` and `write` directly, serialize each
write/read pair and request the same number of bytes in both calls. The ioctl
definitions are in `osrfx2_ioctl.h`; switch state is polled on demand rather
than delivered as an interrupt event.

Remove the module with `sudo rmmod osrfx2` after closing the device.
