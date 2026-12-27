# Lab 10: Seven-segment counter with adjustable speed

This lab makes the seven-segment display count from 0 to 9 over and over.
A kernel work item shows the next digit at a fixed interval, and a sysfs
file lets you change the speed while the counter runs. Because two pieces
of code, the counter and the sysfs file, share the same settings, the lab
also shows how a *mutex* keeps them consistent. When you unload the lab,
it restores the display's original pattern.

## 1. Build and load Lab 10

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 lab7 lab8 lab9 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab10.ko
sudo dmesg | grep osrfx2_lab10
```

The log shows the saved display pattern and the default speed:

```text
osrfx2_lab10 1-1:1.0: saved display 0x77; counting every 1000 ms
```

The display now counts 0, 1, 2, ... 9, then starts again at 0.

## 2. Watch the digit and its segment pattern

Lab 10 has three files:

| File | Access | Meaning |
|---|---|---|
| `interval_ms` | read; root can write | Time between digits, 100 to 2000 ms |
| `digit` | read-only | The digit on the display (`No data available` until the first one appears) |
| `segments` | read-only | The segment mask read back from the board |

```sh
dir=$(echo /sys/bus/usb/drivers/osrfx2_lab10/*:*)
watch -n 0.5 cat "$dir/digit" "$dir/segments"
```

Press Ctrl+C to stop `watch`. Each digit has its own mask. On the OSR FX2
board, the bits are wired to the segments in this order:

| Bit | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| Segment | top | upper right | lower right | decimal point | lower left | middle | upper left | bottom |

So `1` is `0x06` (bits 1 and 2: the two right segments), and `8` is `0xf7`
(every bit except the decimal point). The board's original pattern `0x77`
shows the letter A. The lab's `digits[]` table holds all ten masks.

## 3. Change the speed

```sh
echo 200 | sudo tee "$dir/interval_ms"
echo 2000 | sudo tee "$dir/interval_ms"
echo 50 | sudo tee "$dir/interval_ms"
```

The first command makes the counter run five digits per second, and the
second slows it to one digit every two seconds. The new speed takes effect
at once. The third command fails with `Invalid argument`, because 50 is
outside the allowed 100 to 2000 ms. Writing without `sudo` fails with
`Permission denied`.

## 4. Unload the lab

```sh
sudo rmmod lab10
sudo dmesg | grep osrfx2_lab10 | tail -n 1
```

The counter stops and the last line reports `restored display 0x77` (your
saved pattern). If the board is unplugged or detached while Lab 10 is
loaded, the log says `board gone; display not restored`, and the display
keeps its last digit. Use [Lab 3](lab3.md) to set the pattern you want.

To return to the main driver and its `/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

In [`lab10.c`](lab10.c), `lab10_probe()` saves the current display with
vendor request `0xd4`, creates the three files, and schedules
`lab10_tick()`. Each tick writes `digits[digit]` with request `0xdb`,
advances the digit, and schedules itself again after `interval_ms`.

The tick and `interval_ms_store()` can run at the same time on different
CPUs. Both read or change `digit` and `interval_ms`, so each takes
`lab->lock` (a mutex) while it touches them. Without the lock, the counter
could read a half-updated value. A mutex can sleep while it waits, which is
allowed here because work items and sysfs callbacks run in process context.
The USB transfer happens outside the lock, so a slow board never blocks a
reader of `interval_ms`.

After storing a new interval, `interval_ms_store()` calls
`mod_delayed_work()` to run the next tick right away instead of waiting out
the old interval. `lab10_disconnect()` first removes the sysfs files, which
waits for any write in progress, so nothing can queue the work again. Then
`cancel_delayed_work_sync()` stops the counter, the lab restores the saved
pattern, and it frees its memory.
