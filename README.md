# usb-fx2-driver

`osrfx2` is an out-of-tree Linux USB driver for the OSR USB-FX2 Learning Kit
(`0547:1002`). It exposes bulk loopback (OUT `0x06`, IN `0x88`) and synchronous
switch and LED controls through `/dev/osrfx2N`. It does not install firmware
or depend on the Windows DMF driver.

## Build

On Ubuntu, run from the repository root:

```sh
sudo apt install build-essential linux-headers-$(uname -r) usbutils
make -C src
make -C tests
```

`src/` builds `osrfx2.ko`. `tests/` builds `fx2-test` independently of the
kernel headers. Neither build requires a connected board.
Run `make -C tests check` for hardware-independent switch debounce tests.

## Load and test

With the board connected (or attached to the guest with USB/IP):

```sh
lsusb -d 0547:1002
sudo insmod src/osrfx2.ko
ls -l /dev/osrfx2*
```

Use the node shown above; the first board is normally `/dev/osrfx20`:

```sh
sudo tests/fx2-test /dev/osrfx20 loopback 100
sudo tests/fx2-test /dev/osrfx20 switches
sudo tests/fx2-test /dev/osrfx20 bargraph
sudo tests/fx2-test /dev/osrfx20 seven-segment
```

Loopback compares each 64-byte write with its readback and fails on a
mismatch or short transfer. The three state reads do not change the board
settings.

If the board or device node is not usable, run `tests/fx2-test doctor` as
your usual user. It reports USB detection, driver binding, the registered
node, and USB/IP when detectable. Its read-only open distinguishes a busy
node from a permissions problem without sending requests to the board.

To watch switch changes in real time, run:

```sh
sudo tests/fx2-test /dev/osrfx20 watch-switches
```

The monitor prints the initial mask, then timestamps changes as elapsed
seconds. `changed`, `set`, and `cleared` are bit masks. Each bit is confirmed
after two consecutive samples; `transient` marks bits that returned to their
previous value before confirmation. Brief transitions between polls may be
missed. The default polling delay is 20 ms; pass a delay from 1 to 1000 ms
after `watch-switches` to change it. Press Ctrl+C to stop and release the
device for other commands.

To exercise both LED displays, run:

```sh
sudo tests/fx2-test /dev/osrfx20 led-test
```

The test holds each of four patterns for half a second, verifies the masks
reported by the board, and restores the original masks. For a guided visual
check instead, run:

```sh
sudo tests/fx2-test /dev/osrfx20 led-walk
```

The walk selects one position at a time on the bar graph and seven-segment
display. Each prompt shows the position (1-8) and its mask. Enter `y` if
only the expected light is on or `n` to record a visual failure and
continue. Enter `q` or press Ctrl+C to stop. Hardware readback failures are
reported separately, and the tool verifies restoration of the original
masks. See [Debugging](docs/debugging.md) for individual LED controls.

Unload with `sudo rmmod osrfx2` after closing the device.

## Project documentation

- [Architecture](docs/architecture.md): USB endpoints, device lifetime, and the userspace API
- [Debugging](docs/debugging.md): USB/IP, driver binding, and hardware checks
- [Development log](docs/development-log.md): project and test milestones
- [VM selection](docs/decisions/0001-vm-selection.md): Ubuntu on QEMU/WHPX for Windows-hosted hardware tests
- [Changelog](CHANGELOG.md): changes by release
