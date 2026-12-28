# Lab 13: Measure bulk throughput and URB pipelining

[Lab 9](lab9.md) sent data through the board's bulk loopback one transfer at
a time: send a packet, wait, read it back, wait. In this lab, a driver
loops a fixed amount of data through the board and measures how fast it
goes. It does this first with one packet in flight and then with several
*queued URBs*. Queuing work for the hardware ahead of time is called
*pipelining*. It is the main reason USB drivers submit URBs asynchronously
instead of calling `usb_bulk_msg()`.

## 1. Build and load Lab 13

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 lab7 lab8 lab9 lab10 lab11 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab13.ko
sudo dmesg | grep osrfx2_lab13
```

The log names the bulk endpoints and how much data each run sends:

```text
osrfx2_lab13 1-1:1.0: bulk OUT 0x06, bulk IN 0x88, 512-byte packets; 1024 KiB per run
```

Bulk traffic can change the bar-graph LEDs on this board (see section 5),
so if you care about them, read the mask with [Lab 1](lab1.md) before
loading this lab.

## 2. Run with one packet in flight

The lab adds two files to the USB interface's sysfs directory. Writing a
*queue depth* (1-16) to `run` starts a run, and `result` shows the outcome:

```sh
cd /sys/bus/usb/drivers/osrfx2_lab13/*:1.0
echo 1 | sudo tee run > /dev/null
cat result
```

The `tee` command waits until the run is done, a few seconds. Then
`result` shows something like:

```text
depth 1: 1048576 bytes in 3.821 s = 0.27 MB/s; round trip avg 1865 us, max 2745 us
```

The driver sent 1 MiB as 2048 packets of 512 bytes. It sent packet 0 to
endpoint `0x06`, waited for it to arrive, and asked endpoint `0x88` for it
back. Only then did it send packet 1. The *round trip* is the time from
sending a packet to getting it back; here it averaged about 1.9 ms. The
driver checks every byte that comes back, so the result also proves the
data was intact.

## 3. Queue more URBs

Now let the driver keep several packets in flight:

```sh
for depth in 2 4 8 16; do
    echo $depth | sudo tee run > /dev/null
    cat result
done
```

Our results over USB/IP (yours will differ):

| Depth | Time for 1 MiB | Throughput | Average round trip |
| --- | --- | --- | --- |
| 1 | 3.8 s | 0.27 MB/s | 1.9 ms |
| 2 | 2.3 s | 0.44 MB/s | 2.3 ms |
| 4 | 2.3 s | 0.45 MB/s | 4.5 ms |
| 8 | 2.3 s | 0.45 MB/s | 9.0 ms |
| 16 | 2.3 s | 0.45 MB/s | 17.9 ms |

What the table shows:

- **Depth 1 wastes time.** Between packets, the hardware sits idle while
  the completion travels back to the driver and the next URB travels down.
  With depth 2, the next packet is already queued while the previous one
  completes, so throughput jumps by about 65%.
- **More depth stops helping once the link is busy.** Here the limit is
  about 0.45 MB/s, set by the USB/IP connection between the VM and the host.
  With the board plugged straight into Linux, every number is much higher,
  and it takes more depth to reach the limit.
- **Extra depth only adds waiting.** Once the link is full, each extra
  queued packet just waits its turn, so the round trip grows with depth:
  16 packets at about 880 packets per second take about 18 ms to get
  through. A real driver picks a depth that is just large enough to keep
  the hardware busy.

### Why 512 bytes?

At *high speed* (480 Mbit/s), a bulk endpoint's packets are at most 512
bytes. The driver reads this size from the endpoint descriptors, as
[Lab 5](lab5.md) did. Each URB in this lab carries exactly one packet,
which makes the per-transfer overhead easy to see. A driver that wants
speed usually also puts many packets in each URB.

## 4. Change the amount of data and the time limit

Two module parameters control a run:

- `total_kb`: data per run, in KiB (64-16384, default 1024).
- `timeout_s`: the longest a run may take, in seconds (1-60, default 20).
  A run that takes longer is cancelled.

```sh
cd -
sudo rmmod lab13
sudo insmod src/labs/lab13.ko total_kb=2048 timeout_s=6
cd /sys/bus/usb/drivers/osrfx2_lab13/*:1.0
echo 1 | sudo tee run > /dev/null
cat result
echo 4 | sudo tee run > /dev/null
cat result
```

At depth 1, 2 MiB takes longer than 6 seconds, so the run is cancelled.
The depth-4 run then finishes in time:

```text
tee: run: Connection timed out
depth 1: stopped after 3287 of 4096 packets (timed out)
depth 4: 2097152 bytes in 4.595 s = 0.45 MB/s; round trip avg 4485 us, max 6392 us
```

You can also stop a run with Ctrl+C. The driver cancels the run right
away, `tee` exits, and `result` says `interrupted`. Unplugging the board
(or detaching it over USB/IP) during a run makes the write fail with
`No such device`. Unloading the module during a run also stops it the same
way. In both cases the `result` file disappears along with the driver's
interface, so read the outcome from the kernel log instead:

```sh
sudo dmesg | grep osrfx2_lab13 | tail -n 1
```

It ends with `(board gone)` after an unplug, or `(driver unbound)` after
`rmmod`.

A cancelled run can leave packets in the board's small loopback buffer.
While that buffer is full, the board refuses new data. So the next run
starts by reading away leftover packets, and the log says
`discarded N stale packet(s) before the run`.

## 5. Bulk traffic and the bar graph

On this board, bulk traffic can change the bar-graph LEDs. In our tests,
the mask changed from `0xff` to values such as `0xe1`, `0x60`, and `0x00`.
This is a side effect of the board's firmware, not of the driver. To put
the LEDs back, set the mask you saved with [Lab 2](lab2.md) after unloading
this lab.

## 6. Unload the lab

```sh
cd -
sudo rmmod lab13
```

To return to the main driver and its `/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

In [`lab13.c`](lab13.c), a run uses `depth` *slots*. Each slot owns one
OUT URB and one IN URB, each with a 512-byte buffer. A slot works like
this:

1. `lab13_send()` fills the OUT buffer with the packet's number and a
   pattern made from it, then submits the OUT URB.
2. When the board has the packet, `lab13_out_done()` runs and submits the
   slot's IN URB to read it back.
3. `lab13_in_done()` compares the bytes with what was sent and records the
   round-trip time. If more packets remain, it sends the next one from the
   same slot.

Completion handlers run in interrupt context, so they use `GFP_ATOMIC` and
a spinlock and never sleep. Packets on one endpoint complete in the order
they were submitted, so the board always returns them in the expected
order.

Every URB is added to a `usb_anchor` before it is submitted. The writer
waits with `wait_event_interruptible_timeout()` until the last slot stops
or a slot reports an error. On Ctrl+C, a timeout, or an error,
`usb_poison_anchored_urbs()` cancels every URB in flight and makes any
further submission fail, so the slots stop. `lab13_disconnect()` does the
same when the board is unplugged or the module unloads. The driver sets
`soft_unbind` so that, on unload, the USB core leaves the cancelling to
`disconnect()`, which can then report why the run stopped. The reads that
drain stale packets are anchored too, and the same deadline covers them
and the run.
