# Lab 12: Control the FX2 from userspace with PyUSB

Labs 1-11 talk to the FX2 from kernel modules. You don't always need kernel
code, though. Linux lets a normal program send USB transfers through
`/dev/bus/usb`, and libraries such as libusb and PyUSB make this easy. In
this lab, a short Python script, [`lab12.py`](lab12.py), reads the DIP
switches and shows them on the bar graph. It uses the same vendor control
requests as [Lab 2](lab2.md) and [Lab 4](lab4.md), with no kernel module.

## 1. Install PyUSB

Open an Ubuntu terminal in the repository root. If needed, follow
[Lab 1's Ubuntu setup](lab1.md#1-prepare-ubuntu). Install PyUSB, which uses
the libusb library underneath:

```sh
sudo apt install python3-usb
```

## 2. Run the script

Connect the FX2 to Linux (attach it to the guest if using a VM). Unload any
FX2 kernel module, so no kernel driver is using the board:

```sh
for module in lab1 lab2 lab3 lab4 lab5 lab7 lab8 lab9 lab10 lab11 osrfx2; do
    if lsmod | grep -q "^$module "; then
        sudo rmmod "$module"
    fi
done
sudo python3 src/labs/lab12.py
```

Expected output (your switch mask may differ):

```text
Switches: 0x9a
Bar graph: 0xff (saved)
Bar graph set to 0x9a for 5 s (Ctrl+C restores it now)
Restored bar graph 0xff
```

For 5 seconds, the bar graph shows the switch mask: each lit LED matches a
bit that is 1 in the mask. Then the script puts back the mask it saved. To
show your own mask for longer, pass `--mask` and `--seconds` (up to 60):

```sh
sudo python3 src/labs/lab12.py --mask 0x0f --seconds 10
```

Press Ctrl+C to end the wait early; the script still restores the saved
mask.

## 3. Share the board with a kernel driver

Only one owner at a time should drive an interface. Load the main driver
and run the script again:

```sh
make -C src
sudo insmod src/osrfx2.ko
sudo python3 src/labs/lab12.py
```

The script refuses, because a kernel driver is bound to interface 0:

```text
osrfx2 is bound to interface 0. Unload it (sudo rmmod osrfx2) or run with --detach.
```

With `--detach`, the script asks the kernel to unbind the driver, does its
work, and then binds the driver again:

```sh
sudo python3 src/labs/lab12.py --detach --seconds 2
lsusb -t | grep osrfx2
```

```text
Detached kernel driver osrfx2 from interface 0
Switches: 0x9a
Bar graph: 0xff (saved)
Bar graph set to 0x9a for 2 s (Ctrl+C restores it now)
Restored bar graph 0xff
Reattached kernel driver to interface 0
```

`lsusb -t` then shows `Driver=osrfx2` again. While the kernel driver was
detached, `/dev/osrfx20` disappeared, so any program using it would have
lost access. Unload the driver before continuing:

```sh
sudo rmmod osrfx2
```

## 4. Run without sudo

By default only root may write to the board's `/dev/bus/usb` node. Try the
script as your own user:

```sh
python3 src/labs/lab12.py
```

```text
Permission denied opening the board. Run with sudo, or add the udev rule from lab12.md.
```

A *udev rule* tells Linux what permissions to give a device node when the
device appears. This rule gives the `plugdev` group read and write access
to the FX2:

```sh
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="0547", ATTR{idProduct}=="1002", MODE="0660", GROUP="plugdev"' |
    sudo tee /etc/udev/rules.d/50-osr-fx2.rules
sudo udevadm control --reload
sudo udevadm trigger --subsystem-match=usb --attr-match=idVendor=0547 --attr-match=idProduct=1002
id -nG "$USER"
```

If `plugdev` isn't in the list, add yourself to it. (`id -nG "$USER"`
reads your account's groups. Plain `id -nG` shows only the groups of the
current login session, which may be out of date.)

```sh
sudo usermod -aG plugdev "$USER"
```

Log out and back in so your new group membership takes effect. Then
`python3 src/labs/lab12.py` works without `sudo`. Anyone in `plugdev` can
now control the board, so add only users you trust.

To undo the change, remove the rule, then unplug and reconnect the board
(or detach and reattach it over USB/IP). Removing a rule doesn't change a
device node that already exists; the node gets the default permissions
again only when the board reconnects.

```sh
sudo rm /etc/udev/rules.d/50-osr-fx2.rules
sudo udevadm control --reload
```

If you added yourself to `plugdev` for this lab, also remove that
membership. Skip this if you were already in the group, because other
devices may rely on it:

```sh
sudo gpasswd -d "$USER" plugdev
```

Kernel drivers don't need this rule. They run inside the kernel, and the
permissions on their own device files, such as `/dev/osrfx20`, decide who
may use them.

## 5. When is a kernel driver still the right choice?

A userspace script is a good fit for tools, tests, prototypes, and firmware
updaters: one program owns the device for a while, and a bug crashes only
that program. Write a kernel driver when:

- The device must appear as a standard Linux device, such as a keyboard
  (input), network interface, serial port, or disk. Ordinary programs then
  work with it unchanged.
- Many programs share the device at once, and one owner must decide who
  gets access, as `/dev/osrfx20` does.
- The device must work at boot, before any user program runs.
- The driver must react quickly to interrupts or keep many transfers queued
  for high throughput.

## 6. Clean up

The script already restored the bar graph. To return to the main driver:

```sh
make -C src
sudo insmod src/osrfx2.ko
```

## What happens in the code?

`usb.core.find()` looks through the USB devices for vendor `0x0547`,
product `0x1002`. `is_kernel_driver_active(0)` checks whether a kernel
driver owns interface 0; `detach_kernel_driver()` and
`attach_kernel_driver()` unbind and rebind it. `claim_interface()` reserves
the interface for this program, so no kernel driver can bind to it while the
script runs.

`dev.ctrl_transfer()` sends one control transfer. Its first argument is
`bmRequestType`, built from the same three parts as in the kernel labs:
direction (`CTRL_IN` or `CTRL_OUT`), type (`CTRL_TYPE_VENDOR`), and recipient
(`CTRL_RECIPIENT_DEVICE`). The second is the request code: `0xd6` reads the
switches, `0xd7` reads the bar graph, and `0xd8` writes it. For an IN request,
the last argument is how many bytes to read; for an OUT request, it is the
data to send. Compare this with `usb_control_msg_recv()` and
`usb_control_msg_send()` in [`lab2.c`](lab2.c): the request is the same, only
the API is different.

Behind PyUSB, libusb opens `/dev/bus/usb/BBB/DDD` and uses `ioctl()` calls
to ask the kernel's *usbfs* driver to send the transfers. So the kernel is
still involved, but you don't write any kernel code.

A kernel driver's cleanup runs even if its user disappears. A script must
protect its own cleanup instead. In `lab12.py`, Ctrl+C runs a small signal
handler that only sets the `stopped` flag. The wait sleeps in steps of at
most 0.1 seconds and ends early once the flag is set. No exception
interrupts the script, so Ctrl+C can't stop it halfway through detaching,
restoring the bar graph, or reattaching the kernel driver. Every transfer
has a 2-second timeout, so the script never hangs. The `finally` blocks run
the cleanup steps even after an error.
