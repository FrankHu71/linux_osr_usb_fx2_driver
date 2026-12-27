# Lab 4: Read the FX2 DIP switches

The FX2's eight small DIP switches let you set eight input bits by hand.
Lab 4 exposes their current state through a read-only sysfs file called
`switches`. It does not write to the board or change either LED display.

## 1. Build the lab module

Open an Ubuntu terminal in the repository root, the directory containing
`README.md` and `src/`. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu) for build dependencies.
Connect the FX2 to Linux (attach it to the guest if using a VM), then run:

```sh
lsusb -d 0547:1002
make -C src/labs
ls -l src/labs/lab4.ko
```

Look for `ID 0547:1002` in the `lsusb` output. The build creates
`lab4.ko` without loading it or accessing the board.

## 2. Load Lab 4 and locate the switches file

Only one driver can own the FX2 interface. On a test system, stop any FX2
clients and unload any of the other FX2 modules that are loaded:

```sh
for module in lab1 lab2 lab3 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab4.ko
lsusb -t
ls /sys/bus/usb/drivers/osrfx2_lab4/*:*/switches
```

`lsusb -t` should show `Driver=osrfx2_lab4`. Copy the full `switches` path
printed by `ls` into the variable below. The interface name (`1-1:1.0` in
this example) depends on the USB port. If you see more than one path,
choose the board you intend to test.

```sh
switches=/sys/bus/usb/drivers/osrfx2_lab4/1-1:1.0/switches
cat "$switches"
```

Reading does not require `sudo`. The output is one hexadecimal byte,
such as `0x92`; your board may show a different value.

## 3. Flip a switch and compare readings

Note the original position of one switch. Flip only that switch, then
run `cat "$switches"` again. One bit should change once the switch
settles. For example, a change from `0x92` to `0x93` flips bit 0 (the
rightmost bit); the other seven bits stay the same.

To refresh the display automatically, run:

```sh
watch -n 0.5 cat "$switches"
```

`watch` repeats the read every half second, so it can miss quick changes.
It does not enable interrupt events or debounce the switches. Return the
switch to its original position, verify the original mask, and press
Ctrl+C to stop `watch`.

## 4. Unload the lab

```sh
sudo rmmod lab4
```

Unloading removes the sysfs file without moving or resetting any switches.
Reload the previous FX2 module if needed.

## What happens in the code?

In [`lab4.c`](lab4.c), `DEVICE_ATTR_RO(switches)` connects the file to
`switches_show()`. Each read asks the board for a fresh one-byte snapshot
using USB control request `0xd6` and formats it as hex. Like the earlier
labs, Lab 4 creates no `/dev` node. Use the
[main driver's switch monitor](../../README.md#read-and-monitor-switches)
for debounced polling or interrupt-driven events.

If the `switches` file is missing, check `lsusb -t` for a different bound
driver. In a VM, see
[USB/IP troubleshooting](../../docs/debugging.md#check-windows-hosted-usbip)
if `lsusb -d 0547:1002` shows no board.
