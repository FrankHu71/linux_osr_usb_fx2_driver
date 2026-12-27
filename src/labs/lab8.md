# Lab 8: Receive switch events from the interrupt endpoint

[Lab 4](lab4.md) asks the board for the switch state every time you read
it, and [Lab 7](lab7.md) asks every 100 ms. Both are *polling*. The FX2
can also tell the host when its switches change: it sends a one-byte
report on its interrupt endpoint `0x81` (see [Lab 5](lab5.md)). In this
lab, you submit a USB Request Block (URB) to that endpoint, receive
reports in a callback, and stop the URB safely when the driver goes away.

## 1. Build and load Lab 8

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 lab7 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab8.ko
sudo dmesg | grep osrfx2_lab8
```

The log shows the endpoint that the lab found in the descriptors and the
first reports:

```text
osrfx2_lab8 1-1:1.0: listening on interrupt endpoint 0x81 (64 bytes, interval 1)
osrfx2_lab8 1-1:1.0: switch report 0x9a
osrfx2_lab8 1-1:1.0: switch report 0x9a
```

On our board, the firmware sent the current mask right after the URB was
submitted, so the first report or two can arrive before you touch a
switch.

## 2. Watch reports arrive

Lab 8 has two read-only files. `last_report` is the most recent mask the
board sent (or `none`), and `reports` counts the reports. Reading them
sends nothing to the board; they show what the callback last stored.

```sh
dir=$(echo /sys/bus/usb/drivers/osrfx2_lab8/*:*)
watch -n 0.5 cat "$dir/reports" "$dir/last_report"
```

Flip one DIP switch, hold it for about two seconds, then return it.
`reports` increases only when a switch moves. While nothing changes, it
stays the same, because the host is not asking for the switch state. Press
Ctrl+C to stop `watch`, then look at the log:

```sh
sudo dmesg | grep 'osrfx2_lab8.*switch report' | tail
```

A single flip and return can produce more than two reports:

```text
osrfx2_lab8 1-1:1.0: switch report 0x1a
osrfx2_lab8 1-1:1.0: switch report 0x9a
osrfx2_lab8 1-1:1.0: switch report 0x1a
osrfx2_lab8 1-1:1.0: switch report 0x9a
```

The first three arrived within a few tens of milliseconds. A mechanical
switch *bounces*: its
contacts open and close several times before settling, and the board
reports each change. The main driver's `watch-switches` command filters
bounces by requiring a stable value. Lab 8 shows the raw reports. Reports
can also *coalesce*: if the switches change twice before the host collects
a report, you see only the latest mask.

## 3. Disconnect and unload

Unplug and reconnect the board (or detach and reattach it over USB/IP).
The log shows

```text
osrfx2_lab8 1-1:1.0: report URB stopped: -108
```

`-108` is `-ESHUTDOWN`: the device went away, so the USB core cancelled
the URB. After reconnecting, Lab 8 binds again and submits a new URB.

Now unload the lab:

```sh
sudo rmmod lab8
sudo dmesg | grep osrfx2_lab8 | tail -n 2
```

This time the URB stops with `-2` (`-ENOENT`), because the driver itself
cancelled it with `usb_poison_urb()`. To return to the main driver and its
`/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

In [`lab8.c`](lab8.c), `lab8_probe()` calls `usb_find_int_in_endpoint()`
to find the interrupt endpoint in the interface descriptor instead of
hard-coding `0x81`. It allocates a URB with `usb_alloc_urb()`, fills it with
`usb_fill_int_urb()` (endpoint, buffer, callback, and polling interval), and
submits it with `usb_submit_urb()`. The host controller then polls the
endpoint for you; the CPU is not involved until a report arrives.

When a report arrives, the USB core calls `lab8_report()` in atomic
context (from an interrupt or softirq), where code must not sleep. The
callback checks `urb->status`:

- `0`: a report arrived. Store it under a spinlock and resubmit the URB with
  `GFP_ATOMIC`, which does not sleep, to wait for the next report.
- `-ENOENT`, `-ECONNRESET`, or `-ESHUTDOWN`: the URB was cancelled. Return
  without resubmitting; resubmitting would race with the shutdown.
- `-EPIPE`: the board *stalled* (halted) the endpoint. It stays halted, so
  resubmitting alone would fail again. Clearing the halt with
  `usb_clear_halt()` sends a control request and must sleep, so the
  callback schedules a work item, `lab8_clear_halt()`, to clear the halt
  and resubmit from process context. The log says
  `interrupt endpoint stalled; clearing the halt`. The board does not
  normally stall this endpoint, so you are unlikely to see this message.
- Anything else: a transfer error. Log it and resubmit.

The sysfs `show` functions take the same spinlock with `spin_lock_irq()`.
That keeps a reader from seeing a mask and count from two different
reports.

`lab8_disconnect()` removes the sysfs files, then calls `usb_poison_urb()`.
Like `usb_kill_urb()`, it cancels the URB and waits for the callback to
finish. It also rejects every later submission, including one from a
pending `lab8_clear_halt()`, which `cancel_work_sync()` then cancels or
waits for. Only after that can the URB and buffer be freed. The driver sets
`soft_unbind`, so on `rmmod` the USB core leaves the URB running and the
driver does the cancelling. Without `soft_unbind`, the core would cancel it
first (with `-ESHUTDOWN`), but the driver should still stop its own URBs.
