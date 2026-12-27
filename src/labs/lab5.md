# Lab 5: Explore the FX2 USB descriptors

Every USB device describes itself with *descriptors*: small records that
the host reads when the device is plugged in. They tell Linux the device's
vendor and product IDs, its power needs, and which *endpoints* (data
channels) it offers. In this lab, you load a driver that prints those
descriptors to the kernel log, then compare them with `lsusb -v`. The
driver sends no requests to the board and does not change the LEDs.

## 1. Build the lab module

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu) for build dependencies.
Connect the FX2 to Linux (attach it to the guest if using a VM), then run:

```sh
lsusb -d 0547:1002
make -C src/labs
ls -l src/labs/lab5.ko
```

## 2. Load Lab 5 and read the kernel log

Only one driver can own the FX2 interface. Unload any other FX2 module
first, then load Lab 5:

```sh
for module in lab1 lab2 lab3 lab4 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab5.ko
sudo dmesg | grep osrfx2_lab5
```

On the OSR FX2 board, the output looks like this (timestamps removed):

```text
osrfx2_lab5 1-1:1.0: device: USB 0.02, high-speed, vendor 0x0547, product 0x1002, endpoint 0 max packet 64, 1 configuration(s)
osrfx2_lab5 1-1:1.0: configuration 1: 1 interface(s), bus-powered, up to 100 mA
osrfx2_lab5 1-1:1.0: interface 0, alternate setting 0: class 0xff, 3 endpoint(s)
osrfx2_lab5 1-1:1.0: endpoint 0x81: interrupt IN, max packet 64 bytes, interval 1
osrfx2_lab5 1-1:1.0: endpoint 0x06: bulk OUT, max packet 512 bytes, interval 0
osrfx2_lab5 1-1:1.0: endpoint 0x88: bulk IN, max packet 512 bytes, interval 0
```

`1-1:1.0` is bus 1, port 1, configuration 1, interface 0; yours may differ.

## 3. Read the descriptors line by line

- **Device descriptor**: identifies the board (`0547:1002`) and the maximum
  packet size of endpoint 0, the *control* endpoint every USB device has.
  The board runs at high speed (480 Mbit/s). Its firmware reports a USB
  version (`bcdUSB`) of `0.02` rather than the usual `2.00`. That quirk
  comes from the board's firmware, and Linux uses the device anyway.
- **Configuration descriptor**: the board draws its power from the USB
  bus and asks for at most 100 mA.
- **Interface descriptor**: class `0xff` means *vendor-specific*. No
  standard Linux class driver claims it, which is why these labs and the
  main driver match it by vendor and product ID.
- **Endpoint descriptors**: the high bit of the address gives the direction
  (`0x80` set means IN, device to host). The low bits are the endpoint
  number. Each endpoint has one transfer type:

| Endpoint | Type | Used by |
|---|---|---|
| 0 (not listed; always present) | control | Labs 1-4: vendor requests such as `0xd6` (read switches) and `0xd8` (write bar graph) |
| `0x81` | interrupt IN | Main driver's `watch-switch-events`: the board reports switch changes |
| `0x06` | bulk OUT | Main driver's loopback: data sent to the board |
| `0x88` | bulk IN | Main driver's loopback: the same data read back |

*Interrupt* endpoints carry small, time-sensitive reports; `interval 1`
asks the host to check every high-speed microframe (125 µs). *Bulk*
endpoints carry larger data with no timing guarantee; at high speed their
packets are up to 512 bytes.

## 4. Compare with lsusb

`lsusb` reads the same descriptors from user space:

```sh
lsusb -v -d 0547:1002 | grep -E 'bcdUSB|MaxPower|bInterfaceClass|bEndpointAddress|Transfer Type|wMaxPacketSize|bInterval'
```

Each endpoint in the kernel log should match an `Endpoint Descriptor`
block, for example `bEndpointAddress 0x81 EP 1 IN` with
`Transfer Type Interrupt` and `wMaxPacketSize 0x0040 1x 64 bytes`.
Some fields may show as unreadable without `sudo`; the endpoint lines
do not need it.

## 5. Reconnect and unload

Unplug and reconnect the board (or detach and reattach it over USB/IP).
`sudo dmesg | grep osrfx2_lab5` shows `disconnected`, followed by a fresh
set of descriptor lines when the board returns. Then unload the lab:

```sh
sudo rmmod lab5
```

If step 2 unloaded a previously built `osrfx2` module, restore it now with
`sudo insmod src/osrfx2.ko`. If you were using another FX2 module, reload
that module instead.

## What happens in the code?

In [`lab5.c`](lab5.c), `lab5_probe()` runs when Linux matches the board.
The USB core has already read the descriptors, so the driver only formats
them: `usb->descriptor` holds the device descriptor, `usb->actconfig`
the active configuration, and `interface->cur_altsetting` the interface
and its endpoints. Helpers such as `usb_endpoint_type()`,
`usb_endpoint_dir_in()`, and `usb_endpoint_maxp()` decode the endpoint
fields. Lab 6 shows the packets that travel over these endpoints.
