# Lab 2: Write the FX2 bar graph

[Lab 1](lab1.md) reads the current bar-graph mask without changing it.
Lab 2 adds a write operation to the same kind of sysfs file. You will save
the current mask, write and read back two patterns, then restore the
original setting. Reading does not require `sudo`; writing does.

## 1. Build the lab module

In Ubuntu, open a terminal in the repository root, the directory containing
`README.md` and `src/`. If you have not installed the build tools and kernel
headers yet, follow [Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu).

```sh
lsusb -d 0547:1002
make -C src/labs
ls -l src/labs/lab2.ko
```

`lsusb` should show `ID 0547:1002`. If you are using a VM, attach the board
to the guest before proceeding. `make` builds both lab modules but does not
load either one.

## 2. Load Lab 2 and save the current mask

Only one driver can own the FX2 interface. On a test system, stop any FX2
clients and unload `lab1` or `osrfx2` if either is loaded:

```sh
if lsmod | grep -q '^lab1 '; then
    sudo rmmod lab1
fi
if lsmod | grep -q '^osrfx2 '; then
    sudo rmmod osrfx2
fi
sudo insmod src/labs/lab2.ko
lsusb -t
ls /sys/bus/usb/drivers/osrfx2_lab2/*:*/bargraph
```

`lsusb -t` should show `Driver=osrfx2_lab2`. Copy the full `bargraph` path
printed by `ls` into the variable below. The interface name (`1-1:1.0` in
this example) depends on the USB port. If you see more than one path,
choose the board you intend to test.

```sh
bargraph=/sys/bus/usb/drivers/osrfx2_lab2/1-1:1.0/bargraph
original=$(cat "$bargraph")
printf 'Original mask: %s\n' "$original"
```

Keep this terminal open and record the original mask before writing.
If `cat` fails, check the path before proceeding.

## 3. Write and verify two patterns

```sh
printf '%s\n' 0x55 | sudo tee "$bargraph" >/dev/null
cat "$bargraph"  # Expected: 0x55

printf '%s\n' 170 | sudo tee "$bargraph" >/dev/null
cat "$bargraph"  # Expected: 0xaa
```

`sudo tee` opens the sysfs file as root. With `sudo echo ... > file`, the
shell would try to open the file itself, without root permissions.

Each of the eight bits controls one LED setting. `0x55` and `0xaa` (decimal
`170`) set opposite alternating bits. `cat` confirms the board's reported
mask; look at the board to check the visible LEDs. Use decimal `0` to `255`
or hex `0x00` to `0xff`. A leading zero without `0x` means octal. Values
outside the byte range, such as `256`, are rejected without changing the
mask.

## 4. Restore the original mask and unload

```sh
printf '%s\n' "$original" | sudo tee "$bargraph" >/dev/null
cat "$bargraph"  # Should match the original mask saved in step 2
sudo rmmod lab2
```

Unloading removes the sysfs file; it does not restore the LEDs for you.
Restore and verify the mask first. If you unloaded a previously built
`osrfx2` module, you can now reload it with `sudo insmod src/osrfx2.ko`.

## What changed in the driver?

In [`lab2.c`](lab2.c), `DEVICE_ATTR_RW(bargraph)` connects the sysfs file
to two callbacks. `bargraph_show()` reads with USB request `0xd7`, just as
in Lab 1. The new `bargraph_store()` validates the input with `kstrtou8()`
and sends one byte to the board with USB write request `0xd8`. There is no
`/dev` node.

## Troubleshooting

- **No `bargraph` file:** Check `lsusb -d 0547:1002` for the board and
  `lsusb -t` for a different bound driver. If using a VM, see
  [USB/IP troubleshooting](../../docs/debugging.md#check-windows-hosted-usbip).
- **Permission denied:** Use `sudo tee` for writes as shown above. If the
  file is still read-only, check that the path contains `osrfx2_lab2`, not
  `osrfx2_lab1`.
