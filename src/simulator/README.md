# OSR USB-FX2 simulator

`fx2sim.py` is a pure-software stand-in for the OSR USB-FX2 Learning Kit.
Use it to build and test the driver, the labs, and `fx2-test` when you do not
have a board. It needs Python 3.8 or later and only the standard library.

The simulator is a small [USB/IP](https://docs.kernel.org/usb/usbip_protocol.html)
server. Linux attaches it with the in-kernel `vhci-hcd` driver, so the kernel
sees an ordinary high-speed USB device with ID `0547:1002`. The same
unmodified `osrfx2` driver, labs, and PyUSB script that run on the real board
also run on the simulator.

It reproduces the parts of the board that the code in this repository uses:

- The device, configuration, interface, endpoint, and string descriptors,
  copied byte for byte from a real board (including its `bcdUSB` value of
  `0x0002`).
- Vendor requests `0xd4` (read seven-segment), `0xd6` (read switches),
  `0xd7` (read bar graph), `0xd8` (write bar graph), `0xd9` (is high speed),
  and `0xdb` (write seven-segment). Other requests stall, as on the board.
- Interrupt endpoint `0x81`. It sends the current switch mask twice when a
  driver starts polling, then one report for each change. While nobody reads
  reports, changes coalesce into the newest one.
- Bulk loopback from OUT `0x06` to IN `0x88` through a FIFO of four 512-byte
  packets. When the FIFO is full, writes wait (the host sees NAKs and the
  driver times out) until a read frees space. A read waits for data and ends
  on a short packet or a full buffer.
- Endpoint halt (`SET_FEATURE`/`CLEAR_FEATURE`), `SET_CONFIGURATION`,
  `SET_INTERFACE`, URB unlinking, and unplug and replug.

## Set up

On Ubuntu, install the USB/IP tools and load the virtual host controller:

```sh
sudo apt install linux-tools-generic
sudo modprobe vhci-hcd
```

## Start and attach the simulated board

In one terminal, start the simulator from the repository root:

```sh
python3 src/simulator/fx2sim.py
```

It listens for USB/IP on `127.0.0.1:3240` and exports the board as bus ID
`1-1`. In a second terminal, attach it:

```sh
sudo usbip attach -r 127.0.0.1 -b 1-1
lsusb -d 0547:1002
```

From this point on, follow the [README](../../README.md#load-and-test) and the
lab guides as if a board were connected. For example:

```sh
sudo insmod src/osrfx2.ko
sudo tests/fx2-test /dev/osrfx20 switches
sudo tests/fx2-test /dev/osrfx20 loopback 100
```

If a `usbipd` server already uses port 3240, start the simulator with
`--port 3250` and attach with `sudo usbip --tcp-port 3250 attach -r 127.0.0.1 -b 1-1`.
Alternatively, start it with `sudo python3 src/simulator/fx2sim.py --attach`
to have it run `usbip attach` itself.

## Flip switches and watch the LEDs

The simulator prints every LED change. It decodes the seven-segment mask with
the board's wiring and shows bar graph LED 1 (bit 0) first:

```text
fx2sim: bar graph 0x55 [#.#.#.#.]
fx2sim: seven-segment 0x06 (1)
```

The simulated switches start at `0x9a`, the seven-segment display at `0x77`
(an `A`), and the bar graph at `0xff`, matching the values in the guides.
Use `--switches`, `--seven-segment`, and `--bargraph` to start with other
values.

To control the board, type commands in the simulator's terminal or send them
from another terminal with `ctl`:

```sh
python3 src/simulator/fx2sim.py ctl flip 0     # toggle switch bit 0
python3 src/simulator/fx2sim.py ctl switches 0x5a
python3 src/simulator/fx2sim.py ctl state
```

| Command | Effect |
| --- | --- |
| `state` | Show the switches, both displays, attach state, and loopback FIFO fill |
| `switches MASK` | Set all eight switches at once (one interrupt report) |
| `flip BIT [BIT...]` | Toggle switch bits 0-7 together (one interrupt report) |
| `unplug` | Disconnect the board, like pulling the cable |
| `stall EP` | Stall endpoint `0x81`, `0x06`, or `0x88` from the device side. Queued transfers on it fail with `EPIPE` until the host clears the halt |
| `plug` | Attach again with `usbip attach` (needs root or passwordless `sudo`) |
| `quit` | Unplug and stop the simulator |

The control port is `127.0.0.1:3241`. Change it with `--control-port` on
both the simulator and `ctl`. `ctl` exits with status 1 if the command fails.

## Use the front panel (GUI)

`fx2simgui.py` runs the same simulator in a window that looks like the board.
It needs Tkinter, which is part of the Python standard library but packaged
separately on Ubuntu:

```sh
sudo apt install python3-tk
python3 src/simulator/fx2simgui.py
```

Then attach it exactly as above (`sudo usbip attach -r 127.0.0.1 -b 1-1`).
The window shows:

- **Seven-segment display**: drawn from the raw mask with the board's segment
  wiring, including the decimal point, with the hex value and decoded digit.
- **Bar graph**: LEDs 1-8 (bits 0-7) and the hex mask.
- **DIP switches**: click a switch, or press keys `1`-`8`, to flip SW1-SW8
  (bits 0-7). A switch drawn up reads as 1. Each click sends one interrupt
  report, like `ctl flip`.
- **Attach state**, **Unplug** and **Plug in** buttons (Plug in runs
  `usbip attach` and needs root or passwordless `sudo`), and the simulator log.

`fx2simgui.py` accepts the same options as `fx2sim.py`, and `fx2sim.py ctl ...`
still works while the window is open. Close the window, press Ctrl+C in its
terminal, or send `ctl quit` to unplug the board and stop.

`fx2sim.py` is the engine and `fx2simgui.py` is only a view. The view
subscribes to the engine's `BoardState` snapshots and log lines and calls its
public actions (`flip`, `set_switches`, `unplug`, `plug`). It never touches the
engine's internal state. A different front end, such as a web page, can use
the same API:

```python
sim = fx2sim.Simulator(args)
sim.subscribe(on_state=print, on_log=print)  # callbacks run on engine threads
sim.start(console=False)
sim.flip(0)                                   # toggle SW1 (bit 0)
print(sim.snapshot().bargraph)
```

A short demo with the window open and the board attached:

```sh
make -C src/labs
sudo rmmod osrfx2 2>/dev/null
sudo insmod src/labs/lab7.ko     # click switches: the bar graph follows them
sudo rmmod lab7
sudo insmod src/labs/lab10.ko    # the display counts 0-9
sudo rmmod lab10
```

## Test disconnect and reconnect

`unplug` closes the USB/IP connection, which the kernel treats as a physical
disconnect. For example, to run the reconnect test:

```sh
sudo tests/fx2-test /dev/osrfx20 reconnect 30 &
python3 src/simulator/fx2sim.py ctl unplug
python3 src/simulator/fx2sim.py ctl plug      # or: sudo usbip attach -r 127.0.0.1 -b 1-1
wait
```

The LED and switch state survive the replug, as they do on a board that keeps
power. The loopback FIFO is cleared.

To stop, detach with `sudo usbip detach -p PORT` (see `sudo usbip port`) or
just enter `quit` or press Ctrl+C in the simulator, which unplugs the board.

## Differences from the real board

- There is no switch bounce. Each `flip` or `switches` command produces
  exactly one clean change, so Lab 8's bounce examples and `fx2-test
  watch-switches` transients do not appear.
- Bulk traffic does not change the bar graph. On the real board's firmware it
  does (see [Lab 13](../labs/lab13.md)).
- Timing differs. Transfers go through TCP on the same machine, so loopback
  latency and [Lab 13](../labs/lab13.md) throughput reflect your CPU rather
  than USB 2.0. Do not use the simulator for performance measurements.
- Only the requests listed above are implemented. Firmware download,
  re-enumeration (`0xda`), and isochronous transfers are not.
- Lab 6's `usbmon` capture shows the same control transfers, but on the
  `vhci-hcd` bus rather than a physical one.

## Options

Run `python3 src/simulator/fx2sim.py --help` for the full list:
`--host`, `--port`, `--control-port`, `--busid`, `--switches`, `--bargraph`,
`--seven-segment`, `--fifo-packets`, `--attach`, and `--attach-host`.

Keep the default `--host 127.0.0.1` unless you want another machine to attach
the simulated board. USB/IP has no authentication. To stay responsive, the
simulator accepts at most 32 USB/IP connections and 32 control connections at
once. It disconnects a USB/IP client
that does not finish its handshake within 10 seconds, stops reading replies, or
queues more than 1024 transfers (16 MiB).
