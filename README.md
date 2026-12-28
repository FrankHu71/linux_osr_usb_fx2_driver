# usb-fx2-driver

`osrfx2` is an out-of-tree Linux USB driver for the OSR USB-FX2 Learning Kit
(`0547:1002`). It exposes bulk loopback (OUT `0x06`, IN `0x88`), switch and
LED controls, and interrupt-driven switch events (IN `0x81`) through
`/dev/osrfx2N`. It does not install firmware. The `fx2-test` utility provides
connection diagnostics, endurance and reconnect tests, switch monitoring, and
LED checks.

## Build

On Ubuntu, run from the repository root:

```sh
sudo apt install build-essential linux-headers-$(uname -r) usbutils
make -C src
make -C tests
make -C tests check
```

`src/` builds `osrfx2.ko`. `tests/` builds `fx2-test` independently of the
kernel headers. Neither build requires a connected board.
The `check` target runs hardware-independent switch debounce tests.

## Load and test

Connect the physical board to Linux directly or
[attach it to the guest over USB/IP](docs/debugging.md#check-windows-hosted-usbip).
Without a board, attach the [software simulator](src/simulator/README.md)
instead. Every command below and every lab also runs against it:

```sh
python3 src/simulator/fx2sim.py &
sudo modprobe vhci-hcd
sudo usbip attach -r 127.0.0.1 -b 1-1
```

For a clickable front panel with the bar graph, seven-segment display, and
DIP switches, start `python3 src/simulator/fx2simgui.py` instead of `fx2sim.py`
(see [Use the front panel](src/simulator/README.md#use-the-front-panel-gui)).

Then load the driver and check the device node:

```sh
lsusb -d 0547:1002
sudo insmod src/osrfx2.ko
ls -l /dev/osrfx2*
```

Set `dev` to the node shown above. The first board is normally
`/dev/osrfx20`. The node is root-only by default and allows only one open
client at a time. Stop any running watcher before trying another command.

```sh
dev=/dev/osrfx20
```

### Diagnose a connection

Run `doctor` as the user having trouble, without `sudo`:

```sh
tests/fx2-test doctor
```

It reports whether Linux sees the board, which driver owns the interface,
the node it found, and whether USB/IP is detected. It distinguishes a
missing node, permission denial, and an already-open device. It returns
zero if at least one FX2 node can be opened, without sending requests to
the board or changing its attachment or driver binding.

### Verify bulk transfers

Bulk traffic can change the bar-graph mask. Read the original mask with
`sudo tests/fx2-test "$dev" bargraph` before testing if you need to restore it.

```sh
sudo tests/fx2-test "$dev" loopback 100
sudo tests/fx2-test "$dev" loopback-endurance 30
```

Both commands verify the size and contents of each 64-byte round trip.
`loopback` runs a fixed packet count. `loopback-endurance` runs for 1 to
3600 seconds and reports completed round trips, bytes and throughput per
direction, round-trip latency, and errors. It exits 0 when the run passes,
1 on the first failure, or 130 after Ctrl+C with partial results. An
in-flight round trip can finish after the deadline or interrupt.

### Read and monitor switches

```sh
sudo tests/fx2-test "$dev" switches
sudo tests/fx2-test "$dev" watch-switch-events
sudo tests/fx2-test "$dev" watch-switches 20
```

`switches` reads a snapshot. `watch-switch-events` waits for endpoint
`0x81` to report a change, without polling or reading from the bulk
stream. It prints switch masks, not an initial snapshot. Rapid changes
can coalesce into the latest unread mask.

`watch-switches` is the debounced polling alternative. It prints an initial
mask and timestamps subsequent changes. It confirms each bit after two
consecutive samples and marks changes that revert before confirmation as
`transient`. The polling interval defaults to 20 ms and accepts 1 to
1000 ms. Use Ctrl+C to stop either watcher.

### Check the LED displays

```sh
sudo tests/fx2-test "$dev" bargraph
sudo tests/fx2-test "$dev" seven-segment
sudo tests/fx2-test "$dev" led-test
sudo tests/fx2-test "$dev" led-walk
```

The first two commands read masks without changing the displays. `led-test`
checks readback for four patterns on both displays, holding each for half a
second. A matching mask does not prove the lights are visible.

For a visual check, `led-walk` steps through all 16 positions. Answer `y`
if only the expected light is on, `n` to record a visual failure and
continue, or `q` to stop. Ctrl+C also stops the test. Visual failures and
hardware readback failures are reported separately. Both LED tests attempt
to restore and verify the original masks, including after cancellation.

### Verify recovery after disconnect

```sh
sudo tests/fx2-test "$dev" reconnect 30
```

Follow the prompts to unplug and reconnect to the same port (or detach and
reattach through USB/IP to the same virtual port). The tool checks for
`ENODEV` on the old handle and closes it, finds the matching board even if
its node number changed, then runs five verified loopbacks. The timeout
applies to each wait separately (1 to 300 seconds, default 30). The tool
does not attach, detach, or change USB/IP sharing itself.

Close all clients before unloading with `sudo rmmod osrfx2`.

## Driver labs

[Lab 1](src/labs/lab1.md) is a standalone USB driver that exposes one
read-only sysfs attribute, `bargraph`. Reading it sends a vendor control
request on endpoint zero and prints the board's current eight-bit mask,
such as `0x55`. There is no `/dev` node, LED write, or bulk transfer.

Lab 1 binds to the same interface as the main driver. On a test system,
close any FX2 clients and unload `osrfx2` if it is loaded before trying
the lab. With the board connected:

```sh
make -C src/labs
sudo insmod src/labs/lab1.ko
cat /sys/bus/usb/drivers/osrfx2_lab1/*:*/bargraph
sudo rmmod lab1
```

[Lab 2](src/labs/lab2.md) extends Lab 1 with a writable `bargraph` attribute.
An ordinary user can read the mask; writing requires root. Use a decimal
value from `0` to `255` or a hex value from `0x00` to `0xff`. A leading
zero without `0x` is interpreted as octal.

With one board attached and no other FX2 module loaded:

```sh
make -C src/labs
sudo insmod src/labs/lab2.ko
set -- /sys/bus/usb/drivers/osrfx2_lab2/*:*/bargraph
bargraph=$1
original=$(cat "$bargraph")
printf '%s\n' 0x55 | sudo tee "$bargraph" >/dev/null
cat "$bargraph"  # Expected: 0x55
printf '%s\n' "$original" | sudo tee "$bargraph" >/dev/null
sudo rmmod lab2
```

[Lab 3](src/labs/lab3.md) applies the same read/write pattern to the
seven-segment display. It exposes a `seven_segment` sysfs attribute for
the raw segment mask and leaves the bar graph unchanged.

[Lab 4](src/labs/lab4.md) reads the eight DIP switches through a
read-only `switches` sysfs attribute. The guide shows how to compare masks
before and after flipping a switch without changing either LED display.

[Lab 5](src/labs/lab5.md) logs the board's device, configuration,
interface, and endpoint descriptors to the kernel log and compares them with
`lsusb -v`. It explains which endpoint each lab and the main driver use and
sends no requests to the board.

[Lab 6](src/labs/lab6.md) uses `usbmon` and the
[`lab6.py`](src/labs/lab6.py) decoder to show the USB control transfers
behind Lab 4's switch read and Lab 2's bar-graph write, including each
setup packet's fields and the data stage.

[Lab 7](src/labs/lab7.md) polls the DIP switches from a kernel work item
and copies the mask to the bar graph, so flipping a switch lights the
matching LED. The `poll_ms` module parameter sets the interval, and
unloading the lab restores the saved bar-graph mask.

[Lab 8](src/labs/lab8.md) submits an interrupt URB on endpoint `0x81` and
logs each switch report from its completion callback. It contrasts
event-driven reports with polling, shows raw switch bounces, recovers from
an endpoint stall, and stops the URB with `usb_poison_urb()` on unload.

[Lab 9](src/labs/lab9.md) creates `/dev/fx2lab0` with `usb_register_dev()`.
Data written to it is sent to the bulk OUT endpoint, and reads return what
the board loops back on the bulk IN endpoint. The guide covers packet
sizes, partial reads and writes, and unplugging while the device is open.

[Lab 10](src/labs/lab10.md) counts 0-9 on the seven-segment display from a
kernel work item. A root-writable `interval_ms` attribute changes the speed
while a mutex protects the shared counter state. The guide documents the
board's segment wiring, and unloading the lab restores the saved display.

[Lab 11](src/labs/lab11.md) shows what happens when the board disappears
while a program holds a file open. Reads of `/dev/fx2sw0` return the
switch mask, and the log follows each probe's reference-counted state
through disconnect, reconnect, and the last `close()`. A stale handle gets
`ENODEV` and never touches the vanished board.

[Lab 12](src/labs/lab12.md) controls the board from userspace with a short
PyUSB script, with no kernel module. It reads the switches, shows them on
the bar graph, and restores the saved mask. The guide covers detaching a
kernel driver, a udev rule for running without `sudo`, and when a kernel
driver is still the right choice.

[Lab 13](src/labs/lab13.md) loops a fixed amount of verified data through the
bulk endpoints with 1 to 16 URBs in flight and reports throughput and
round-trip latency for each queue depth. The guide explains high-speed
bulk packet size, why queuing URBs helps until the link is busy, how runs
are cancelled, and the bar-graph side effect.

The regular `make -C src` build does not build the labs. Reload
`src/osrfx2.ko` after unloading the lab module to use the normal test
commands.

## Project documentation

- [Architecture](docs/architecture.md): USB endpoints, device lifetime, and the userspace API
- [Debugging](docs/debugging.md): USB/IP, driver binding, and hardware checks
- [Simulator](src/simulator/README.md): a Python USB/IP stand-in for the board, with switch and unplug controls and a GUI front panel
- [Development log](docs/development-log.md): project and test milestones
- [VM selection](docs/decisions/0001-vm-selection.md): Ubuntu on QEMU/WHPX for Windows-hosted hardware tests
- [Changelog](CHANGELOG.md): changes by release
