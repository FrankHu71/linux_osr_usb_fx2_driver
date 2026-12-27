#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only OR MIT
"""Lab 6: decode the FX2's USB traffic from the usbmon text interface."""
import argparse
import glob
import os
import sys

REQUESTS = {
    0xd4: 'read seven-segment',
    0xd6: 'read switches',
    0xd7: 'read bar graph',
    0xd8: 'write bar graph',
    0xdb: 'write seven-segment',
}
TRANSFER_TYPES = {'C': 'control', 'I': 'interrupt', 'B': 'bulk', 'Z': 'isochronous'}
REQUEST_KINDS = ('standard', 'class', 'vendor', 'reserved')
RECIPIENTS = ('device', 'interface', 'endpoint', 'other')


def find_board():
    for vendor in sorted(glob.glob('/sys/bus/usb/devices/*/idVendor')):
        device = os.path.dirname(vendor)
        try:
            with open(vendor) as v, open(os.path.join(device, 'idProduct')) as p:
                if v.read().strip() != '0547' or p.read().strip() != '1002':
                    continue
            with open(os.path.join(device, 'busnum')) as b, open(os.path.join(device, 'devnum')) as d:
                return int(b.read()), int(d.read())
        except OSError:
            continue
    sys.exit('No FX2 board (0547:1002) found. Check: lsusb -d 0547:1002')


def data_bytes(words):
    """Join usbmon's data words ('9a' or '01020304') into spaced bytes."""
    text = ''.join(words)
    return ' '.join(text[i:i + 2] for i in range(0, len(text), 2))


def decode(fields, pending):
    tag, event, address = fields[0], fields[2], fields[3]
    kind, bus, dev, endpoint = address.split(':')
    transfer = TRANSFER_TYPES.get(kind[0], kind[0])
    direction = 'IN' if kind[1] == 'i' else 'OUT'
    rest = fields[4:]

    if event == 'S':
        if transfer == 'control' and rest and rest[0] == 's':
            request_type, request = int(rest[1], 16), int(rest[2], 16)
            value, index, length = rest[3], rest[4], int(rest[5], 16)
            direction = 'IN' if request_type & 0x80 else 'OUT'
            kind_name = REQUEST_KINDS[(request_type >> 5) & 3]
            recipient = RECIPIENTS[request_type & 0x1f] if (request_type & 0x1f) < 4 else 'other'
            name = REQUESTS.get(request, 'unknown') if kind_name == 'vendor' else f'{kind_name} request'
            line = (f'SETUP  {kind_name} {direction} to {recipient}: request 0x{request:02x} ({name}), '
                    f'wValue 0x{value}, wIndex 0x{index}, wLength {length}')
            if '=' in rest:
                line += f', data: {data_bytes(rest[rest.index("=") + 1:])}'
        else:
            line = f'SUBMIT {transfer} {direction} on endpoint {endpoint}, {rest[1] if len(rest) > 1 else "?"} byte(s) requested'
            if '=' in rest:
                line += f', data: {data_bytes(rest[rest.index("=") + 1:])}'
        pending[tag] = direction
        return line

    direction = pending.pop(tag, direction)
    status, length = rest[0], rest[1] if len(rest) > 1 else '0'
    verb = 'received' if direction == 'IN' else 'sent'
    line = f'{"DONE" if event == "C" else "ERROR"}   {transfer} {direction}: status {status}, {length} byte(s) {verb}'
    if '=' in rest:
        line += f': {data_bytes(rest[rest.index("=") + 1:])}'
    return line


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--count', type=int, default=0,
                        help='stop after this many completed transfers (default: run until Ctrl+C)')
    args = parser.parse_args()

    bus, dev = find_board()
    path = f'/sys/kernel/debug/usb/usbmon/{bus}u'
    try:
        fd = os.open(path, os.O_RDONLY)
    except FileNotFoundError:
        sys.exit(f'{path} not found. Run: sudo modprobe usbmon')
    except PermissionError:
        sys.exit(f'Permission denied opening {path}. Run this script with sudo.')

    print(f'Capturing FX2 traffic on bus {bus}, device {dev} ({path}). Press Ctrl+C to stop.', flush=True)
    wanted = f':{bus}:{dev:03d}:'
    pending, done, buffer = {}, 0, b''
    try:
        while not args.count or done < args.count:
            chunk = os.read(fd, 4096)
            if not chunk:
                break
            buffer += chunk
            *lines, buffer = buffer.split(b'\n')
            for raw in lines:
                text = raw.decode('ascii', 'replace')
                fields = text.split()
                if len(fields) < 5 or wanted not in fields[3]:
                    continue
                print(decode(fields, pending))
                print(f'       raw: {" ".join(fields[2:])}', flush=True)
                if fields[2] in 'CE':
                    done += 1
                    if args.count and done >= args.count:
                        break
    except KeyboardInterrupt:
        pass
    finally:
        os.close(fd)


if __name__ == '__main__':
    main()
