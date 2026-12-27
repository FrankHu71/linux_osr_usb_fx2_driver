# Lab 3: Read and write the FX2 seven-segment display

[Lab 2](lab2.md) used a sysfs file to read and write the bar graph.
Lab 3 applies the same idea to the seven-segment display. You will save
its current mask, try two patterns, and restore the original setting.
The lab does not change the bar graph.

## 1. Build the lab module

Open an Ubuntu terminal in the repository root, the directory containing
`README.md` and `src/`. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu) for build dependencies.
Connect the FX2 to Linux (attach it to the guest if using a VM), then run:

```sh
lsusb -d 0547:1002
make -C src/labs
ls -l src/labs/lab3.ko
```

Look for `ID 0547:1002` in the `lsusb` output. The build creates
`lab3.ko` without loading it or accessing the board.

## 2. Load Lab 3 and save the current mask

Only one driver can own the FX2 interface. On a test system, stop any FX2
clients and unload any of the other FX2 modules that are loaded:

```sh
for module in lab1 lab2 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab3.ko
lsusb -t
ls /sys/bus/usb/drivers/osrfx2_lab3/*:*/seven_segment
```

`lsusb -t` should show `Driver=osrfx2_lab3`. Copy the full `seven_segment`
path printed by `ls` into the variable below. The interface name
`1-1:1.0` is an example; yours depends on the USB port. If there is more
than one path, choose the board you intend to test.

```sh
display=/sys/bus/usb/drivers/osrfx2_lab3/1-1:1.0/seven_segment
original=$(cat "$display")
printf 'Original mask: %s\n' "$original"
```

Record the original mask and keep this terminal open for the next steps.
If `cat` fails, check the path before writing anything.

## 3. Write and read back two patterns

```sh
printf '%s\n' 0x3f | sudo tee "$display" >/dev/null
cat "$display"  # Expected: 0x3f

printf '%s\n' 6 | sudo tee "$display" >/dev/null
cat "$display"  # Expected: 0x06
```

An ordinary user can read the mask; writing requires root. `sudo tee`
opens the file with root permissions, unlike `sudo echo ... > file`,
where the shell opens it before running `sudo`.

These values are raw bit masks, not numbers for the display to print.
For example, entering `6` writes `0x06`; it does not ask the board to
display the digit 6. Use decimal `0` to `255` or hex `0x00` to `0xff`.
A leading zero without `0x` means octal. Values such as `256` are
rejected without changing the mask. Readback verifies the setting;
look at the physical display to check which segments are lit.

## 4. Restore the original mask and unload

```sh
printf '%s\n' "$original" | sudo tee "$display" >/dev/null
cat "$display"  # Should match the original mask from step 2
sudo rmmod lab3
```

Unloading removes the sysfs file but does not reset the display. Verify
restoration first, then reload the previous FX2 module if needed.

## What happens in the code?

In [`lab3.c`](lab3.c), `DEVICE_ATTR_RW(seven_segment)` connects two
callbacks to the sysfs file. `seven_segment_show()` reads a byte with USB
control request `0xd4` and prints it in hex. `seven_segment_store()`
validates the input with `kstrtou8()` and sends the byte with USB control
request `0xdb`. Like the earlier labs, Lab 3 creates no `/dev` node.

## Troubleshooting

- **No `seven_segment` file:** Run `lsusb -d 0547:1002` to check that the
  board is visible, and `lsusb -t` to see which driver owns it. For a VM,
  see [USB/IP troubleshooting](../../docs/debugging.md#check-windows-hosted-usbip).
- **Permission denied:** Use `sudo tee` to write as shown above. For an
  out-of-range error, check that the value fits in one byte.
