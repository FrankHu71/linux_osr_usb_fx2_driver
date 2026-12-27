# Lab 11: Survive surprise removal

A user can unplug a USB device at any moment, even while a program has it
open. The USB core then calls the driver's `disconnect()` function right
away. It does not wait for programs to close their files. In this lab, you
load a driver that creates `/dev/fx2sw0`. Reading that file returns the DIP
switch mask. The driver logs every step of its state's life, so you can
watch the state outlive the board until the last file is closed.

[Lab 9](lab9.md) showed that I/O fails after an unplug. This lab focuses on
*why the driver doesn't crash*: who owns the memory, and when it is freed.

## 1. Build and load Lab 11

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 lab7 lab8 lab9 lab10 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab11.ko
sudo dmesg | grep osrfx2_lab11
sudo cat /dev/fx2sw0
```

Expected output (your switch mask may differ):

```text
osrfx2_lab11 1-1:1.0: instance 1: /dev/fx2sw0 ready
0x9a
```

Each time the driver's `probe()` runs, it allocates a new state object
and gives it the next *instance* number. The log uses that number, so you
can tell the objects apart. `cat` printed one line and exited, because
each open file returns one line and then end of file. Flip a switch and run
`sudo cat /dev/fx2sw0` again to see the new mask.

## 2. Unplug while a file is open

The next command opens `/dev/fx2sw0` as file descriptor 3, reads it, and
waits. Then it reads again from the same descriptor after you unplug the
board, and opens the device again after you reconnect it:

```sh
sudo bash -c '
exec 3</dev/fx2sw0
cat <&3
read -p "Unplug the board, then press Enter. "
cat <&3
read -p "Reconnect the board, wait 2 seconds, then press Enter. "
cat /dev/fx2sw0
exec 3<&-'
```

Unplug the board, or detach it over USB/IP. To detach in a VM, run
`sudo usbip port` in a second terminal, then `sudo usbip detach -p PORT`.
Reattach it with `sudo usbip attach -r HOST -b BUSID`. These guest commands
don't change how the host shares the board. See
[USB/IP troubleshooting](../../docs/debugging.md#check-windows-hosted-usbip).

Expected output:

```text
0x9a
Unplug the board, then press Enter.
cat: -: No such device
Reconnect the board, wait 2 seconds, then press Enter.
0x9a
```

Then look at the log:

```sh
sudo dmesg | grep osrfx2_lab11 | tail -n 9
```

```text
osrfx2_lab11: instance 1: opened; 1 file(s) open
osrfx2_lab11: instance 1: board disconnected with 1 file(s) open; keeping state until the last close
osrfx2_lab11: instance 1: read on a stale handle; returning -ENODEV
osrfx2_lab11 1-1:1.0: instance 2: /dev/fx2sw0 ready
osrfx2_lab11: instance 2: opened; 1 file(s) open
osrfx2_lab11: instance 2: closed; 0 file(s) open
osrfx2_lab11: instance 1: closed; 0 file(s) open (board already gone)
osrfx2_lab11: instance 1: last reference dropped; freeing its state
```

Read the log from top to bottom:

1. Descriptor 3 opened instance 1.
2. The board disappeared. `disconnect()` ran while the file was still open,
   so instance 1 was kept.
3. Reading descriptor 3 again returned `-ENODEV`, which `cat` reports as
   `No such device`. The driver did not touch the board.
4. Reconnecting the board ran `probe()` again, which created instance 2 and
   a new `/dev/fx2sw0`. The new `cat` read the board through instance 2.
   Instance 2 is still loaded, with no files open.
5. `exec 3<&-` closed descriptor 3, the last user of instance 1. Only then
   was instance 1 freed.

Descriptor 3 never moves to the new board. A program that wants to keep
going after a reconnect must close its old file and open the device again.

## 3. Unplug with no files open

Unplug and reconnect the board without any program using it. The log
shows instance 2 freed right away and a new instance created:

```text
osrfx2_lab11: instance 2: board disconnected; no files open
osrfx2_lab11: instance 2: last reference dropped; freeing its state
osrfx2_lab11 1-1:1.0: instance 3: /dev/fx2sw0 ready
```

## 4. Unload the lab

While a program has `/dev/fx2sw0` open, `rmmod` fails with
`Module lab11 is in use`, because the kernel will not unload code that an
open file can still call. Close the file first, then run:

```sh
sudo rmmod lab11
```

To return to the main driver and its `/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

[`lab11.c`](lab11.c) keeps its state in `struct lab11`, which contains a
`kref`, a reference counter. The state is freed only when the counter drops
to zero:

- `lab11_probe()` creates the state with one reference, which belongs to
  the connected board.
- `lab11_open()` adds a reference for each open file, and
  `lab11_release()` drops it when the file is closed.
- `lab11_disconnect()` drops the board's reference.

`lab11_delete()` runs when the last reference is dropped, whichever comes
last: the unplug or the final close. The state also holds a reference to
the `usb_device` with `usb_get_dev()`, so even the logging after an unplug
uses memory that is still valid. The driver never keeps a pointer to the
interface after `disconnect()`.

`lab11_disconnect()` first calls `usb_deregister_dev()`. This removes
`/dev/fx2sw0` and waits for any `open()` that is still running, so no new
file can reach the state. Then it sets `disconnected` while holding the
mutex. `lab11_read()` holds the same mutex while it talks to the board, so
a read either finishes before the unplug is recorded or sees
`disconnected` and returns `-ENODEV` without any USB access.
