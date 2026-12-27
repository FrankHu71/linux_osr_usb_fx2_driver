# Lab 9: Bulk loopback through a character device

[Lab 5](lab5.md) showed that the FX2 has two *bulk* endpoints: `0x06`
(OUT, host to board) and `0x88` (IN, board to host). The board's firmware
sends any data written to `0x06` back on `0x88`. In this lab, you load a
driver that creates `/dev/fx2lab0`. Writing to that file sends a bulk OUT
transfer, and reading it returns the bytes the board sent back.

## 1. Build and load Lab 9

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Connect the FX2 to Linux
(attach it to the guest if using a VM). Unload any other FX2 module first:

```sh
make -C src/labs
for module in lab1 lab2 lab3 lab4 lab5 lab7 lab8 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo insmod src/labs/lab9.ko
sudo dmesg | grep osrfx2_lab9
ls -l /dev/fx2lab0
```

The log names the endpoints the driver found in the descriptors:

```text
osrfx2_lab9 1-1:1.0: bulk OUT 0x06, bulk IN 0x88, 512-byte packets; /dev/fx2lab0
```

`ls` shows a character device owned by root (`crw------- ... 180, 0`).
`180` is the USB major number; the minor number picks the board.

## 2. Send data and read it back

The device is root-only, so use `sudo`. First read once to discard any
data left over from earlier traffic, then send a line and read it back:

```sh
sudo cat /dev/fx2lab0 > /dev/null
echo hello | sudo tee /dev/fx2lab0 > /dev/null
sudo cat /dev/fx2lab0
```

The last command prints `hello`. Here is what happened:

1. `tee` wrote 6 bytes (`hello` and a newline). The driver sent them to
   endpoint `0x06` in one bulk OUT transfer.
2. The board copied the bytes to its IN endpoint, `0x88`.
3. `cat` read the file. The driver asked endpoint `0x88` for a packet and
   received the same 6 bytes.
4. `cat` read again. Nothing came back within 500 ms, so the driver
   returned 0, which means end of file, and `cat` exited.

Write first, then read. The board holds only a small amount of
looped-back data. If you keep writing without reading, a write can time
out with `Connection timed out`.

## 3. Packet sizes and partial reads and writes

A high-speed bulk packet carries at most 512 bytes. Each `write()` sends
one packet. If you write more than 512 bytes, the driver sends the first
512 and returns 512; the program must write the rest itself. Tools such as
`tee` do that automatically.

Each `read()` receives one packet from the board. If your buffer is smaller
than the data that arrived, the driver keeps the rest for your next
`read()`. For example, after writing `0123456789`, reading 4 bytes returns
`0123` and the next read returns `456789`.

## 4. Bulk traffic and the bar graph

On this board, bulk traffic can change the bar-graph LEDs; in our test,
the mask changed from `0xff` to `0xef`. This is a side effect of the
board's firmware, not of the driver. If you care about the bar graph,
read it with [Lab 1](lab1.md) before this lab and set it back with
[Lab 2](lab2.md) afterward.

## 5. Unplug while the device is open

Open the device in a shell, unplug the board (or detach it over USB/IP),
and try to use it:

```sh
sudo bash -c 'exec 3<>/dev/fx2lab0; read -p "Unplug the board, then press Enter. "; echo test >&3; exec 3>&-'
```

After you unplug the board and press Enter, the write fails with
`No such device`. `/dev/fx2lab0` disappears when the board is removed and
returns when it is reconnected.

## 6. Unload the lab

```sh
sudo rmmod lab9
```

To return to the main driver and its `/dev/osrfx2*` node:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

In [`lab9.c`](lab9.c), `lab9_probe()` calls `usb_find_common_endpoints()`
to find the first bulk IN and bulk OUT endpoints instead of hard-coding
their addresses. It converts them to *pipes* with `usb_sndbulkpipe()` and
`usb_rcvbulkpipe()`, then calls `usb_register_dev()`. That function asks the
USB core for a minor number and creates `/dev/fx2lab0` with the
`file_operations` in `lab9_fops`.

`lab9_write()` copies the user's bytes into kernel memory with
`memdup_user()`, since USB transfers cannot use user-space or stack
buffers. It then calls `usb_bulk_msg()`, which submits a bulk transfer and
sleeps until it completes or times out. `lab9_read()` does the same on the
IN pipe. It always asks for a full packet, so the board can never send more
than the buffer holds. A mutex makes reads and writes from different
processes take turns. Because both functions can wait for the board, a
program that opens the device with `O_NONBLOCK` gets `-EOPNOTSUPP`
(`Operation not supported`) instead of a read or write that blocks.

`lab9_disconnect()` can run while a program still has the file open. It
removes the device node, so nobody new can open it, and sets
`disconnected`, so later reads and writes return `-ENODEV` without touching
the vanished board. The driver's memory is reference counted with a
`kref`: probe holds one reference and each open file holds another. The
memory is freed only when the last of them is dropped, whether that is
disconnect or the final `close()`.
