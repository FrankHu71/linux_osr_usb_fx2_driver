# Lab 7: Mirror the DIP switches onto the bar graph

This lab combines Lab 4's switch read with Lab 2's bar-graph write. A small
kernel *work item* runs every 100 ms. It reads the eight DIP switches and
copies their mask to the bar-graph LEDs, so flipping a switch changes the
matching LED. When you unload the lab, it puts the bar graph back the way
it found it.

## 1. Build and load Lab 7

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Only one driver can own the FX2
interface, so unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab7.ko
sudo dmesg | grep osrfx2_lab7
```

The kernel log shows the saved bar-graph mask and the first copy, for
example:

```text
osrfx2_lab7 1-1:1.0: saved bar graph 0xff; polling every 100 ms
osrfx2_lab7 1-1:1.0: switches 0x9a -> bar graph
```

The bar-graph LEDs now show the switch pattern.

## 2. Flip a switch

Flip one DIP switch and hold it for about two seconds. Within about
100 ms, one bar-graph LED changes. Return the switch to its original
position, and the LED changes back. Each change adds a line to the log:

```text
osrfx2_lab7 1-1:1.0: switches 0x1a -> bar graph
osrfx2_lab7 1-1:1.0: switches 0x9a -> bar graph
```

Bit N of the switch mask is copied to bit N of the bar graph. Lab 7 also
has a read-only `bargraph` file that reads the LEDs back from the board,
so you can check the copy without looking at the board:

```sh
watch -n 0.5 cat /sys/bus/usb/drivers/osrfx2_lab7/*:*/bargraph
```

Press Ctrl+C to stop `watch`.

## 3. Try a slower poll

The interval is a module parameter, `poll_ms`, from 20 to 1000
milliseconds. Values outside that range make `insmod` fail with
`Invalid parameters`. Reload the lab with a one-second interval:

```sh
sudo rmmod lab7
sudo insmod src/labs/lab7.ko poll_ms=1000
cat /sys/module/lab7/parameters/poll_ms
```

Now the LEDs lag behind the switches by up to a second. Flip a switch and
put it back quickly, in less than a second: the LED may not change at all.
Polling only sees the state at each sample, so changes between samples are
missed. The main driver's `watch-switch-events` command avoids this by
letting the board report changes on its interrupt endpoint.

## 4. Unload the lab

```sh
sudo rmmod lab7
sudo dmesg | grep osrfx2_lab7 | tail -n 1
```

The last line reports `restored bar graph 0xff` (your saved mask).
If the board is unplugged or detached while Lab 7 is loaded, the lab
cannot write to it. The log says `board gone; bar graph not restored`,
and the LEDs keep the last copied mask. If the board is still connected
but the restoring write fails, for example because it times out, the log
says `failed to restore bar graph 0xff: ` followed by the negative error
code instead. In both cases, reload Lab 7 to resume mirroring, or use
[Lab 2](lab2.md) to set the bar graph you want.

To return to the main driver and its `/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

In [`lab7.c`](lab7.c), `lab7_probe()` saves the current bar-graph mask,
creates the `bargraph` file, and calls `schedule_delayed_work()` to run
`lab7_poll()` right away. `lab7_poll()` reads the switches with vendor
request `0xd6` and writes the mask with `0xd8` only when it changed. It
then schedules itself again after `poll_ms`. Work items run in process
context, where USB control transfers are allowed to sleep while they wait
for the board.

`lab7_disconnect()` must stop the polling before freeing its data.
`cancel_delayed_work_sync()` cancels a pending run and waits for one that
is already executing, even when the work reschedules itself. Only then
does the lab restore the saved mask and free its memory, so no USB request
is sent after the driver lets go of the board.
