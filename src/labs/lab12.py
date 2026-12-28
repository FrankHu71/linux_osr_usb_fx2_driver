#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only OR MIT
"""Lab 12: read the FX2 switches and set its bar graph from userspace with PyUSB."""

import argparse
import errno
import os
import signal
import sys
import time

try:
    import usb.core
    import usb.util
except ImportError:
    sys.exit('PyUSB is not installed. On Ubuntu, run: sudo apt install python3-usb')

VENDOR_ID = 0x0547
PRODUCT_ID = 0x1002
INTERFACE = 0
TIMEOUT_MS = 2000

# bmRequestType: vendor request to the device, with data IN (to the host) or OUT.
VENDOR_IN = usb.util.CTRL_IN | usb.util.CTRL_TYPE_VENDOR | usb.util.CTRL_RECIPIENT_DEVICE
VENDOR_OUT = usb.util.CTRL_OUT | usb.util.CTRL_TYPE_VENDOR | usb.util.CTRL_RECIPIENT_DEVICE
READ_SWITCHES = 0xd6
READ_BARGRAPH = 0xd7
WRITE_BARGRAPH = 0xd8


def mask(text):
    value = int(text, 0)
    if not 0 <= value <= 0xff:
        raise argparse.ArgumentTypeError('must be 0x00-0xff')
    return value


def seconds(text):
    value = float(text)
    if not 0 <= value <= 60:
        raise argparse.ArgumentTypeError('must be 0-60')
    return value


def say(text):
    # A closed output pipe (for example, piping into head) must not stop the cleanup.
    try:
        print(text, flush=True)
    except BrokenPipeError:
        # Send further output to /dev/null so exiting doesn't fail on the closed pipe too.
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())


def read_byte(dev, request):
    data = dev.ctrl_transfer(VENDOR_IN, request, 0, 0, 1, timeout=TIMEOUT_MS)
    if len(data) != 1:
        raise usb.core.USBError(f'request 0x{request:02x} returned {len(data)} bytes')
    return data[0]


def write_bargraph(dev, value):
    dev.ctrl_transfer(VENDOR_OUT, WRITE_BARGRAPH, 0, 0, bytes([value]), timeout=TIMEOUT_MS)
    back = read_byte(dev, READ_BARGRAPH)
    if back != value:
        raise usb.core.USBError(f'bar graph reads back 0x{back:02x}, not 0x{value:02x}')


def kernel_driver_name(dev):
    ports = '.'.join(str(p) for p in dev.port_numbers or ())
    link = f'/sys/bus/usb/devices/{dev.bus}-{ports}:1.{INTERFACE}/driver'
    try:
        return os.path.basename(os.readlink(link))
    except OSError:
        return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mask', type=mask,
                        help='bar-graph mask to show (default: the switch mask)')
    parser.add_argument('--seconds', type=seconds, default=5,
                        help='how long to show it before restoring (default: 5)')
    parser.add_argument('--detach', action='store_true',
                        help='detach a bound kernel driver and reattach it afterward')
    args = parser.parse_args()

    dev = usb.core.find(idVendor=VENDOR_ID, idProduct=PRODUCT_ID)
    if dev is None:
        sys.exit('No OSR USB-FX2 (0547:1002) found. Is the board connected (or attached over USB/IP)?')

    try:
        bound = dev.is_kernel_driver_active(INTERFACE)
    except usb.core.USBError as e:
        if e.errno == errno.EACCES:
            sys.exit('Permission denied opening the board. Run with sudo, or add the udev rule from lab12.md.')
        raise
    name = kernel_driver_name(dev) if bound else None
    if bound and not args.detach:
        hint = f'sudo rmmod {name.removeprefix("osrfx2_")}' if name else 'find it with lsusb -t'
        sys.exit(f'{name or "A kernel driver"} is bound to interface {INTERFACE}. '
                 f'Unload it ({hint}) or run with --detach.')

    # Ctrl+C only ends the wait below: the handler sets a flag instead of
    # raising KeyboardInterrupt, so an interrupt can never stop a detach,
    # the restore, or the reattach halfway. Every USB call has a timeout.
    stopped = False

    def on_ctrl_c(signum, frame):
        nonlocal stopped
        stopped = True

    if signal.getsignal(signal.SIGINT) is not signal.SIG_IGN:
        signal.signal(signal.SIGINT, on_ctrl_c)
    detached = False
    saved = None
    try:
        if bound:
            dev.detach_kernel_driver(INTERFACE)
            detached = True
            say(f'Detached kernel driver {name or "(unknown)"} from interface {INTERFACE}')
        # Claiming the interface keeps a kernel driver from binding while we work.
        usb.util.claim_interface(dev, INTERFACE)
        switches = read_byte(dev, READ_SWITCHES)
        saved = read_byte(dev, READ_BARGRAPH)
        say(f'Switches: 0x{switches:02x}')
        say(f'Bar graph: 0x{saved:02x} (saved)')
        shown = switches if args.mask is None else args.mask
        write_bargraph(dev, shown)
        say(f'Bar graph set to 0x{shown:02x} for {args.seconds:g} s (Ctrl+C restores it now)')
        deadline = time.monotonic() + args.seconds
        while not stopped and time.monotonic() < deadline:
            time.sleep(min(0.1, max(0.0, deadline - time.monotonic())))
        if stopped:
            say('')
    finally:
        try:
            if saved is not None:
                write_bargraph(dev, saved)
                say(f'Restored bar graph 0x{saved:02x}')
        finally:
            try:
                usb.util.release_interface(dev, INTERFACE)
            finally:
                try:
                    if detached:
                        dev.attach_kernel_driver(INTERFACE)
                        say(f'Reattached kernel driver to interface {INTERFACE}')
                finally:
                    # Python resets its own handlers to the default while exiting, so a
                    # late Ctrl+C would turn this clean finish into an interrupted exit.
                    signal.signal(signal.SIGINT, signal.SIG_IGN)
                    usb.util.dispose_resources(dev)


if __name__ == '__main__':
    main()
