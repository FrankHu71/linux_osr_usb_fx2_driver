# Lab 6: Watch FX2 USB traffic with usbmon

Labs 1-4 read and write the board with a single `cat` or `tee`. In this
lab, you watch the USB packets those commands produce. Linux's `usbmon`
module records each USB transfer on a bus. The [`lab6.py`](lab6.py) script
keeps only the FX2's transfers and explains each one in plain words.

## 1. Prepare

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to
Linux (attach it to the guest if using a VM), build the lab modules, and
load `usbmon`:

```sh
lsusb -d 0547:1002
make -C src/labs
sudo modprobe usbmon
```

`lsusb` prints a line such as `Bus 001 Device 036: ID 0547:1002`. The
script finds that bus and device number for you. The device number can
change each time you reconnect the board, so start the script after
connecting.

## 2. Capture a switch read

Load [Lab 4](lab4.md) so a `cat` reads the DIP switches. Unload any other
FX2 module first:

```sh
for module in lab1 lab2 lab3 lab4 lab5 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab4.ko
```

Open a **second terminal** in the repository root and start the capture:

```sh
sudo python3 src/labs/lab6.py
```

Back in the first terminal, read the switches once:

```sh
cat /sys/bus/usb/drivers/osrfx2_lab4/*:*/switches
```

The capture terminal shows two events: the request and its answer. On
our board, `cat` printed `0x9a`:

```text
SETUP  vendor IN to device: request 0xd6 (read switches), wValue 0x0000, wIndex 0x0000, wLength 1
       raw: S Ci:1:036:0 s c0 d6 0000 0000 0001 1 <
DONE   control IN: status 0, 1 byte(s) received: 9a
       raw: C Ci:1:036:0 0 1 = 9a
```

The `raw` lines are what `usbmon` actually printed:

- `S` means *submitted* and `C` means *completed*. `Ci:1:036:0` is a
  **c**ontrol transfer, direction **i**n, bus 1, device 36, endpoint 0.
- `s c0 d6 0000 0000 0001` is the 8-byte **setup packet** every control
  transfer starts with:
  - `c0` (`bmRequestType`) is binary `1100 0000`. Bit 7 set means IN
    (device to host). Bits 6-5 = `10` mean *vendor* request. Bits 4-0 = 0
    mean the recipient is the device.
  - `d6` (`bRequest`) is the FX2 firmware's "read switches" command.
  - `0000 0000` are `wValue` and `wIndex`, unused here.
  - `0001` (`wLength`) asks for 1 byte.
- `1 <` means the host is waiting to receive 1 byte. In the completion,
  status `0` means success, and `= 9a` is the byte the board returned:
  the same mask `cat` printed.

Press Ctrl+C in the capture terminal to stop it.

## 3. Capture a bar-graph write

Switch to [Lab 2](lab2.md), which can write the bar graph:

```sh
sudo rmmod lab4
sudo insmod src/labs/lab2.ko
bargraph=$(echo /sys/bus/usb/drivers/osrfx2_lab2/*:*/bargraph)
original=$(cat "$bargraph")
```

Start `sudo python3 src/labs/lab6.py` again in the second terminal, then
write a pattern and restore the original value. The `if` skips both writes
when the earlier read failed, so the LEDs are never left without a saved
mask to restore:

```sh
if [ -n "$original" ]; then
    printf '%s\n' 0x55 | sudo tee "$bargraph" >/dev/null
    printf '%s\n' "$original" | sudo tee "$bargraph" >/dev/null
else
    echo 'Could not read the bar graph; skipping the writes.'
fi
```

The write of `0x55` looks like this:

```text
SETUP  vendor OUT to device: request 0xd8 (write bar graph), wValue 0x0000, wIndex 0x0000, wLength 1, data: 55
       raw: S Co:1:036:0 s 40 d8 0000 0000 0001 1 = 55
DONE   control OUT: status 0, 1 byte(s) sent
       raw: C Co:1:036:0 0 1 >
```

This time `Co` means control **o**ut. `bmRequestType` is `40` (binary
`0100 0000`): bit 7 is clear, so the data flows from host to device. The
setup packet is followed by a **data stage** (`= 55`) carrying the new
mask. The completion has no data; it confirms that 1 byte was sent. The
second write restores your original mask the same way.

If you also run `cat "$bargraph"` while the capture is running, you see
request `0xd7` as a vendor IN transfer, just like the switch read.

## 4. Optional: use Wireshark

Wireshark can capture from the same source. Install it with
`sudo apt install wireshark`, run it with `sudo wireshark`, and choose the
`usbmon1` interface (use your bus number). The display filter
`usb.device_address == 36` (use your device number) hides other devices.
Wireshark decodes the same setup packet fields shown above.

## 5. Clean up

Stop the capture with Ctrl+C, then unload the lab and `usbmon`, and reload
the main driver if you use it:

```sh
sudo rmmod lab2
sudo modprobe -r usbmon
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the script?

`lab6.py` looks up the FX2's bus and device numbers in
`/sys/bus/usb/devices`, then reads `/sys/kernel/debug/usb/usbmon/<bus>u`.
That file is the `usbmon` text interface for one bus. It is readable only
by root, which is why the script needs `sudo`. The script ignores lines for
other devices and decodes the rest: `decode()` splits each line into fields
and names the setup packet's bits. `usbmon` only observes traffic; it does
not change what is sent to the board.
