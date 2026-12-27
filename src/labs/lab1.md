# Lab 1: Read the FX2 bar graph

In this lab, you build and load a small Linux USB driver, then read the
current LED bar-graph mask with `cat`. The driver is read-only: it does not
change the LEDs or create a `/dev` device node.

## 1. Prepare Ubuntu

Open a terminal in the repository root, the directory containing `README.md`
and `src/`. If you are using a VM, run these commands **inside Ubuntu**,
not in Windows PowerShell. You need the OSR USB-FX2 board and an account
that can use `sudo`.

Install the compiler, build tools, headers for the running kernel, and
`lsusb`:

```sh
sudo apt update
sudo apt install build-essential linux-headers-$(uname -r) usbutils
```

Connect the board to Linux and check that it appears:

```sh
lsusb -d 0547:1002
```

Look for `ID 0547:1002` in the output. In a VM, the board must be attached
to the guest, not just plugged into the host. See
[USB/IP troubleshooting](../../docs/debugging.md#check-windows-hosted-usbip)
if the command prints nothing.

## 2. Build the lab module

```sh
make -C src/labs
ls -l src/labs/lab1.ko
```

`-C src/labs` tells `make` to build in the lab directory. `lab1.ko` is the
compiled kernel module. Building it does not load the driver or access
the board.

## 3. Load the driver and read the mask

Only one driver can own the FX2 interface at a time. If you already have
the main `osrfx2` driver loaded on this test system, stop any `fx2-test`
commands using it before unloading it:

```sh
if lsmod | grep -q '^osrfx2 '; then
    sudo rmmod osrfx2
fi
```

Load the lab module, check which driver owns the USB interface, and read
the attribute:

```sh
sudo insmod src/labs/lab1.ko
lsusb -t
cat /sys/bus/usb/drivers/osrfx2_lab1/*:*/bargraph
```

`lsusb -t` should show `Driver=osrfx2_lab1`. The `*:*` matches the USB
interface name, such as `1-1:1.0`, which depends on where the board is
connected. The `bargraph` file is read-only and does not need `sudo`.

Example output:

```text
0xff
```

`0x` means hexadecimal. Each bit describes one bar-graph LED setting;
`0xff` means all eight bits are set. Your value may differ. This reads the
board's reported setting, not whether the LEDs visibly light up.

## 4. Unload the lab

```sh
sudo rmmod lab1
```

The `bargraph` file disappears. If you unloaded a previously built
`osrfx2` module in step 3, restore it with `sudo insmod src/osrfx2.ko`.

## What happens in the code?

In [`lab1.c`](lab1.c), the driver matches USB device `0547:1002`.
When Linux binds the interface, `lab1_probe()` creates the `bargraph`
attribute in sysfs. Reading that virtual file calls `bargraph_show()`,
which sends USB control request `0xd7` on endpoint zero and formats the
one-byte reply as hex. `lab1_disconnect()` removes the attribute when the
board is disconnected or the module is unloaded.

## Troubleshooting

- **`cat` reports no such file:** Run `lsusb -d 0547:1002` to check that
  the board is visible and `lsusb -t` to check which driver owns it.
- **`insmod` reports `Invalid module format`:** Check `uname -r` and
  rebuild with headers for the running kernel.
