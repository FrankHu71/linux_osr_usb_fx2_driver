#!/usr/bin/env python3
"""Software simulator for the OSR USB-FX2 learning kit.

The simulator is a small USB/IP server.  Linux imports it through the in-kernel
vhci-hcd driver, so the kernel, the osrfx2 driver, the labs, and user-space
tools such as PyUSB see an ordinary USB device with VID:PID 0547:1002.

    python3 src/simulator/fx2sim.py                 # start the simulated board
    sudo modprobe vhci-hcd
    sudo usbip attach -r 127.0.0.1 -b 1-1           # plug it in
    python3 src/simulator/fx2sim.py ctl flip 0      # toggle switch bit 0

See src/simulator/README.md for the full guide.
"""

import argparse
import collections
import errno
import os
import shutil
import signal
import socket
import struct
import subprocess
import sys
import threading
import time

VENDOR_ID = 0x0547
PRODUCT_ID = 0x1002

# Descriptors copied byte for byte from a real board (bcdUSB 0x0002 is the
# firmware quirk; the board still runs at high speed).
DEVICE_DESCRIPTOR = bytes.fromhex(
    "12 01 0200 00 00 00 40 4705 0210 0000 01 02 00 01")
CONFIG_DESCRIPTOR = bytes.fromhex(
    "09 02 2700 01 01 04 80 32"          # configuration, bus powered, 100 mA
    " 09 04 00 00 03 ff 00 00 00"        # interface 0, vendor class
    " 07 05 81 03 4000 01"               # interrupt IN, 64 bytes
    " 07 05 06 02 0002 00"               # bulk OUT, 512 bytes
    " 07 05 88 02 0002 00")              # bulk IN, 512 bytes
STRINGS = {1: "OSR.COM", 2: "OSR USB-FX2 LK"}
LANGIDS = b"\x04\x03\x09\x04"

EP_INTERRUPT_IN = 0x81
EP_BULK_OUT = 0x06
EP_BULK_IN = 0x88
BULK_PACKET = 512

READ_SEVEN_SEG = 0xD4
READ_SWITCHES = 0xD6
READ_BARGRAPH = 0xD7
WRITE_BARGRAPH = 0xD8
IS_HIGH_SPEED = 0xD9
WRITE_SEVEN_SEG = 0xDB

# Segment wiring measured on the board: bit 0 = a, 1 = b, 2 = c, 3 = dp,
# 4 = e, 5 = g, 6 = f, 7 = d.
SEGMENT_BITS = "abc.egfd"
DIGITS = {0xD7: "0", 0x06: "1", 0xB3: "2", 0xA7: "3", 0x66: "4",
          0xE5: "5", 0xF5: "6", 0x07: "7", 0xF7: "8", 0xE7: "9", 0x77: "A"}

USBIP_VERSION = 0x0111
OP_REQ_DEVLIST = 0x8005
OP_REP_DEVLIST = 0x0005
OP_REQ_IMPORT = 0x8003
OP_REP_IMPORT = 0x0003
CMD_SUBMIT = 1
CMD_UNLINK = 2
RET_SUBMIT = 3
RET_UNLINK = 4
USBIP_DIR_IN = 1
USB_SPEED_HIGH = 3
URB_ZERO_PACKET = 0x0040

# Limits that keep a misbehaving USB/IP client from exhausting memory.
MAX_TRANSFER = 1 << 20
MAX_PENDING_URBS = 1024
MAX_PENDING_BYTES = 16 << 20
MAX_CLIENTS = 32
MAX_COMMAND = 1024
HANDSHAKE_TIMEOUT = 10

ESTALL = -errno.EPIPE
EUNLINKED = -errno.ECONNRESET
EOVERFLOW = -errno.EOVERFLOW


def describe_segments(value):
    if value & ~0x08 in DIGITS:
        text = DIGITS[value & ~0x08] + ("." if value & 0x08 else "")
    elif value == 0:
        text = "blank"
    else:
        text = "segments " + "".join(
            SEGMENT_BITS[bit] for bit in range(8) if value & (1 << bit))
    return f"0x{value:02x} ({text})"


def describe_bargraph(value):
    # Print LED 1 (bit 0) first, matching the left-to-right order in the guides.
    return f"0x{value:02x} [" + "".join(
        "#" if value & (1 << bit) else "." for bit in range(8)) + "]"


class Urb:
    def __init__(self, seqnum, ep, direction, length, flags, setup, data):
        self.seqnum = seqnum
        self.ep = ep
        self.direction = direction
        self.length = length
        self.flags = flags
        self.setup = setup
        self.data = data
        self.done = 0
        self.received = bytearray()
        self.packets = collections.deque()


class ReplyWriter:
    """Send USB/IP replies from a thread so a slow peer never blocks the device.

    send() never blocks. If the peer stops reading and more than LIMIT bytes
    of replies pile up, the connection is shut down, which unplugs the board.
    """

    LIMIT = 8 << 20

    def __init__(self, conn, log):
        self.conn = conn
        self.log = log
        self.cond = threading.Condition()
        self.items = collections.deque()
        self.size = 0
        self.closed = False
        threading.Thread(target=self._run, daemon=True).start()

    def send(self, message):
        with self.cond:
            if self.closed:
                return
            if self.size + len(message) > self.LIMIT:
                self.log("client stopped reading replies; disconnecting")
                self._abort()
                return
            self.items.append(message)
            self.size += len(message)
            self.cond.notify()

    def close(self):
        with self.cond:
            self.closed = True
            self.items.clear()
            self.cond.notify()

    def _abort(self):
        self.closed = True
        self.items.clear()
        self.cond.notify()
        try:
            self.conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass

    def _run(self):
        while True:
            with self.cond:
                while not self.items and not self.closed:
                    self.cond.wait()
                if self.closed:
                    return
                message = self.items.popleft()
                self.size -= len(message)
            try:
                self.conn.sendall(message)
            except OSError:
                with self.cond:
                    self._abort()
                return


class BoardState(collections.namedtuple(
        "BoardState", "switches segment bargraph attached configuration fifo_used fifo_size")):
    """Immutable snapshot of what a front panel shows."""

    def describe(self):
        return (f"switches 0x{self.switches:02x}, "
                f"bar graph {describe_bargraph(self.bargraph)}, "
                f"seven-segment {describe_segments(self.segment)}, "
                f"{'attached' if self.attached else 'not attached'}, "
                f"configuration {self.configuration}, "
                f"loopback FIFO {self.fifo_used}/{self.fifo_size} packets")


class Fx2Device:
    """Board state plus the USB/IP connection that is currently importing it."""

    def __init__(self, args, log):
        self.log = log
        self.lock = threading.RLock()
        self.switches = args.switches
        self.segment = args.seven_segment
        self.bargraph = args.bargraph
        self.fifo_packets = args.fifo_packets
        self.conn = None
        self.outq = None
        self.listeners = []
        self.closed = False
        self._reset_usb_state()
        self.published = self.snapshot()

    def _reset_usb_state(self):
        self.configuration = 0
        self.halted = set()
        self.fifo = collections.deque()
        self.reports = collections.deque()
        self.pending = collections.OrderedDict()
        self.report_fresh = True

    # Observers -------------------------------------------------------------

    def subscribe(self, callback):
        """Call callback(BoardState) after every visible change.

        Callbacks run on simulator threads with the device lock held, so they
        must return quickly and must not call back into the simulator.
        """
        with self.lock:
            self.listeners.append(callback)

    def snapshot(self):
        with self.lock:
            return BoardState(self.switches, self.segment, self.bargraph, self.conn is not None,
                              self.configuration, len(self.fifo), self.fifo_packets)

    def _changed(self):
        state = self.snapshot()
        if state == self.published:
            return
        self.published = state
        for callback in self.listeners:
            callback(state)

    # Board controls --------------------------------------------------------

    def set_switches(self, mask):
        with self.lock:
            mask &= 0xFF
            if mask == self.switches:
                return
            self.switches = mask
            self.log(f"switches 0x{mask:02x}")
            if self.conn and self.configuration and not self.report_fresh:
                # The interrupt endpoint holds at most two reports; further
                # changes coalesce into the newest one like on the real board.
                if len(self.reports) >= 2:
                    self.reports.pop()
                self.reports.append(mask)
                self._pump()
            self._changed()

    def flip_switches(self, bits):
        """Toggle the given switch bits together (one interrupt report)."""
        if not all(0 <= bit <= 7 for bit in bits):
            raise ValueError("switch bits are 0-7")
        with self.lock:
            mask = self.switches
            for bit in bits:
                mask ^= 1 << bit
            self.set_switches(mask)

    def state(self):
        return self.snapshot().describe()

    # USB/IP connection -----------------------------------------------------

    def attach(self, conn):
        with self.lock:
            if self.conn or self.closed:
                return False
            self._reset_usb_state()
            self.conn = conn
            self.outq = ReplyWriter(conn, self.log)
            self._changed()
            return True

    def detach(self, conn):
        with self.lock:
            if self.conn is not conn:
                return
            self.conn = None
            self.outq.close()
            self.outq = None
            self._reset_usb_state()
            self._changed()
        try:
            conn.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        conn.close()
        self.log("unplugged")

    def unplug(self):
        with self.lock:
            conn = self.conn
        if not conn:
            return False
        self.detach(conn)
        return True

    def close(self):
        """Refuse new attaches and unplug; used when the simulator shuts down."""
        with self.lock:
            self.closed = True
        self.unplug()

    def _halt(self, ep):
        self.halted.add(ep)
        for urb in [u for u in self.pending.values() if u.endpoint == ep]:
            self._complete(urb, ESTALL, bytes(urb.received))
        if ep == EP_INTERRUPT_IN:
            # Polling stopped; restart with the current mask, not old reports.
            self.reports.clear()
            self.report_fresh = True

    def stall(self, ep):
        """Halt an endpoint from the device side, as firmware would.

        Queued transfers on it fail with EPIPE, and later ones stall until the
        host sends CLEAR_FEATURE(ENDPOINT_HALT). False if not attached.
        """
        with self.lock:
            if not self.conn:
                return False
            self._halt(ep)
            self.log(f"endpoint 0x{ep:02x} stalled")
            return True

    def _send(self, header, payload=b""):
        self.outq.send(header + payload)

    def _fail_pending(self, status):
        for urb in list(self.pending.values()):
            self._complete(urb, status, bytes(urb.received))

    def _complete(self, urb, status, data=b""):
        self.pending.pop(urb.seqnum, None)
        actual = len(data) if urb.direction == USBIP_DIR_IN else urb.done
        header = struct.pack(">IIIIIiiiii8x", RET_SUBMIT, urb.seqnum, 0, 0, 0,
                             status, actual, 0, 0, 0)
        self._send(header, data if urb.direction == USBIP_DIR_IN else b"")

    def submit(self, conn, urb):
        """Queue or complete one URB. Returns False if the client must be dropped."""
        with self.lock:
            if self.conn is not conn:
                return False
            try:
                return self._submit(urb)
            finally:
                # Loopback traffic and control requests change the FIFO fill.
                self._changed()

    def _submit(self, urb):
        ep = urb.ep | (0x80 if urb.direction == USBIP_DIR_IN else 0)
        if urb.ep == 0:
            self._control(urb)
            return True
        if ep not in (EP_INTERRUPT_IN, EP_BULK_OUT, EP_BULK_IN) or not self.configuration:
            self._complete(urb, -errno.ENODEV if not self.configuration else ESTALL)
            return True
        if ep in self.halted:
            self._complete(urb, ESTALL)
            return True
        if (len(self.pending) >= MAX_PENDING_URBS or
                sum(u.length for u in self.pending.values()) + urb.length > MAX_PENDING_BYTES):
            self.log("client queued too many transfers; disconnecting")
            return False
        urb.endpoint = ep
        if ep == EP_BULK_OUT:
            data = urb.data
            urb.packets.extend(data[i:i + BULK_PACKET]
                               for i in range(0, len(data), BULK_PACKET))
            if not data or (urb.flags & URB_ZERO_PACKET and len(data) % BULK_PACKET == 0):
                urb.packets.append(b"")
        self.pending[urb.seqnum] = urb
        if ep == EP_INTERRUPT_IN and self.report_fresh:
            # The firmware reports the current mask as soon as a host
            # starts polling; Lab 8 usually saw two copies.
            self.report_fresh = False
            self.reports.clear()
            self.reports.extend([self.switches, self.switches])
        self._pump()
        return True

    def unlink(self, conn, seqnum, target):
        with self.lock:
            if self.conn is not conn:
                return
            urb = self.pending.pop(target, None)
            if (urb is not None and urb.endpoint == EP_INTERRUPT_IN
                    and self._first_pending(EP_INTERRUPT_IN) is None):
                self.report_fresh = True
            status = EUNLINKED if urb is not None else 0
            self._send(struct.pack(">IIIIIi24x", RET_UNLINK, seqnum, 0, 0, 0, status))

    def _first_pending(self, ep):
        for urb in self.pending.values():
            if urb.endpoint == ep:
                return urb
        return None

    def _pump(self):
        """Complete every pending URB that the current state can satisfy."""
        progress = True
        while progress:
            progress = False
            urb = self._first_pending(EP_INTERRUPT_IN)
            if urb and urb.length == 0:
                self._complete(urb, 0)
                progress = True
            elif urb and self.reports:
                report = self.reports.popleft()
                self._complete(urb, 0, bytes([report])[:urb.length])
                progress = True

            urb = self._first_pending(EP_BULK_OUT)
            while urb and len(self.fifo) < self.fifo_packets:
                chunk = urb.packets.popleft()
                self.fifo.append(chunk)
                urb.done += len(chunk)
                if not urb.packets:
                    self._complete(urb, 0)
                    progress = True
                    break

            urb = self._first_pending(EP_BULK_IN)
            while urb and self.fifo:
                packet = self.fifo.popleft()
                room = urb.length - len(urb.received)
                if len(packet) > room:
                    urb.received += packet[:room]
                    self._complete(urb, EOVERFLOW, bytes(urb.received))
                    progress = True
                    break
                urb.received += packet
                if len(packet) < BULK_PACKET or len(urb.received) == urb.length:
                    self._complete(urb, 0, bytes(urb.received))
                    progress = True
                    break
                progress = True

    def _control(self, urb):
        request_type, request, value, index, length = struct.unpack("<BBHHH", urb.setup)
        result = self._handle_control(request_type, request, value, index, urb.data)
        if result is None:
            self._complete(urb, ESTALL)
        elif urb.direction == USBIP_DIR_IN:
            reply = bytes(result[:length])
            if len(reply) > urb.length:
                self._complete(urb, EOVERFLOW, reply[:urb.length])
            else:
                self._complete(urb, 0, reply)
        else:
            urb.done = len(urb.data)
            self._complete(urb, 0)

    def _handle_control(self, request_type, request, value, index, data):
        if request_type == 0x80 and request == 6:
            kind, number = value >> 8, value & 0xFF
            if kind == 1:
                return DEVICE_DESCRIPTOR
            if kind == 2 and number == 0:
                return CONFIG_DESCRIPTOR
            if kind == 3 and number == 0:
                return LANGIDS
            if kind == 3 and number in STRINGS:
                text = STRINGS[number].encode("utf-16-le")
                return bytes([len(text) + 2, 3]) + text
            return None
        if request_type == 0x00 and request == 9:
            if value not in (0, 1):
                return None
            self.configuration = value
            self.halted.clear()
            self.fifo.clear()
            self.reports.clear()
            self.report_fresh = True
            self._fail_pending(-errno.ESHUTDOWN)
            self._changed()
            return b""
        if request_type == 0x80 and request == 8:
            return bytes([self.configuration])
        if request_type in (0x80, 0x81) and request == 0:
            return b"\x00\x00"
        if request_type == 0x82 and request == 0:
            return b"\x01\x00" if index in self.halted else b"\x00\x00"
        if request_type == 0x81 and request == 10:
            return b"\x00"
        if request_type == 0x01 and request == 11:
            if index != 0 or value != 0:
                return None
            self.halted.clear()
            self.fifo.clear()
            self.reports.clear()
            self.report_fresh = True
            self._fail_pending(-errno.ESHUTDOWN)
            return b""
        if request_type == 0x02 and request in (1, 3) and value == 0:
            if index not in (EP_INTERRUPT_IN, EP_BULK_OUT, EP_BULK_IN):
                return None
            if request == 1:
                self.halted.discard(index)
            else:
                self._halt(index)
            return b""
        if request_type == 0x00 and request in (1, 3):
            return b""
        if request_type == 0x23 and request == 3 and value == 4:
            # usbip forwards a hub port reset as this request.
            self._fail_pending(-errno.ESHUTDOWN)
            self._reset_usb_state()
            self.log("port reset")
            self._changed()
            return b""
        if request_type == 0xC0:
            if request == READ_SEVEN_SEG:
                return bytes([self.segment])
            if request == READ_SWITCHES:
                return bytes([self.switches])
            if request == READ_BARGRAPH:
                return bytes([self.bargraph])
            if request == IS_HIGH_SPEED:
                return b"\x01"
        if request_type == 0x40 and len(data) >= 1:
            if request == WRITE_SEVEN_SEG:
                if data[0] != self.segment:
                    self.segment = data[0]
                    self.log(f"seven-segment {describe_segments(self.segment)}")
                    self._changed()
                return b""
            if request == WRITE_BARGRAPH:
                if data[0] != self.bargraph:
                    self.bargraph = data[0]
                    self.log(f"bar graph {describe_bargraph(self.bargraph)}")
                    self._changed()
                return b""
        return None


def recv_exact(conn, size, deadline=None):
    """Read exactly size bytes, optionally by an absolute time.monotonic() deadline."""
    data = bytearray()
    while len(data) < size:
        if deadline is not None:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise socket.timeout("handshake deadline passed")
            conn.settimeout(remaining)
        chunk = conn.recv(size - len(data))
        if not chunk:
            raise ConnectionError("peer closed the connection")
        data += chunk
    return bytes(data)


class Simulator:
    """The simulated board, its USB/IP and control servers, and the public API.

    Front ends (the terminal console, 'ctl', fx2simgui.py) use only:
    subscribe(), snapshot(), set_switches(), flip(), unplug(), plug(), stall(),
    attach_command(), start(), stop(), stopped, shutdown(), and busid.
    """

    def __init__(self, args):
        self.args = args
        self.device = Fx2Device(args, self.log)
        self.busid = args.busid
        self.stopping = threading.Event()
        self.print_lock = threading.Lock()
        self.log_listeners = []
        # Separate pools so USB/IP clients cannot lock out control commands.
        self.usbip_slots = threading.BoundedSemaphore(MAX_CLIENTS)
        self.control_slots = threading.BoundedSemaphore(MAX_CLIENTS)
        self.control_conns = set()
        self.control_lock = threading.Lock()

    def log(self, message):
        with self.print_lock:
            print(f"fx2sim: {message}", flush=True)
            for callback in self.log_listeners:
                callback(message)

    # Public API for front ends ------------------------------------------------

    def subscribe(self, on_state=None, on_log=None):
        """Register callbacks for BoardState changes and log lines.

        Callbacks run on simulator threads and must only hand the value off
        (for example, put it on a queue); they must not block or call back
        into the simulator.
        """
        if on_state:
            self.device.subscribe(on_state)
        if on_log:
            with self.print_lock:
                self.log_listeners.append(on_log)

    def snapshot(self):
        return self.device.snapshot()

    def set_switches(self, mask):
        if not 0 <= mask <= 0xFF:
            raise ValueError("switch mask must be 0x00-0xff")
        self.device.set_switches(mask)

    def flip(self, *bits):
        self.device.flip_switches(bits)

    def unplug(self):
        """Disconnect the board like pulling the cable. False if not attached."""
        return self.device.unplug()

    def stall(self, ep):
        """Stall endpoint 0x81, 0x06, or 0x88 from the device side. False if not attached."""
        if ep not in (EP_INTERRUPT_IN, EP_BULK_OUT, EP_BULK_IN):
            raise ValueError("endpoint must be 0x81, 0x06, or 0x88")
        return self.device.stall(ep)

    def stop(self):
        self.stopping.set()

    @property
    def stopped(self):
        return self.stopping.is_set()

    def usb_device_record(self):
        busnum, devnum = (int(part) for part in self.busid.split("-")[:2])
        path = f"/sys/devices/fx2sim/usb{busnum}/{self.busid}".encode()
        return struct.pack(">256s32sIIIHHHBBBBBB", path, self.busid.encode(),
                           busnum, devnum, USB_SPEED_HIGH, VENDOR_ID, PRODUCT_ID,
                           0x0000, 0, 0, 0, self.device.configuration, 1, 1)

    def handle_client(self, conn, peer):
        attached = False
        # The whole handshake must finish within HANDSHAKE_TIMEOUT; after
        # import, URB traffic may legitimately be idle for a long time.
        deadline = time.monotonic() + HANDSHAKE_TIMEOUT
        conn.settimeout(HANDSHAKE_TIMEOUT)
        conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            version, code, _ = struct.unpack(">HHI", recv_exact(conn, 8, deadline))
            if code == OP_REQ_DEVLIST:
                reply = struct.pack(">HHII", version, OP_REP_DEVLIST, 0, 1)
                conn.sendall(reply + self.usb_device_record() + b"\xff\x00\x00\x00")
                conn.close()
                return
            if code != OP_REQ_IMPORT:
                conn.close()
                return
            busid = recv_exact(conn, 32, deadline).split(b"\0", 1)[0].decode(errors="replace")
            if busid != self.busid or not self.device.attach(conn):
                conn.sendall(struct.pack(">HHI", version, OP_REP_IMPORT, 1))
                conn.close()
                return
            attached = True
            conn.sendall(struct.pack(">HHI", version, OP_REP_IMPORT, 0)
                         + self.usb_device_record())
            self.log(f"attached by {peer[0]} as busid {self.busid}")
            conn.settimeout(None)
        except (OSError, ConnectionError, struct.error):
            if attached:
                self.device.detach(conn)
            else:
                conn.close()
            return
        self.urb_loop(conn)

    def urb_loop(self, conn):
        try:
            while True:
                header = recv_exact(conn, 48)
                command, seqnum, _devid, direction, ep = struct.unpack(">IIIII", header[:20])
                if command == CMD_SUBMIT:
                    flags, length, _start, packets, _interval = struct.unpack(
                        ">Iiiii", header[20:40])
                    setup = header[40:48]
                    if not 0 <= length <= MAX_TRANSFER or packets not in (0, -1):
                        # The FX2 has no isochronous endpoints, and no driver
                        # here sends transfers anywhere near this size.
                        self.log(f"rejecting URB (length {length}, {packets} iso packets); "
                                 "disconnecting")
                        break
                    data = b""
                    if direction != USBIP_DIR_IN and length > 0:
                        data = recv_exact(conn, length)
                    urb = Urb(seqnum, ep, direction, length, flags, setup, data)
                    if not self.device.submit(conn, urb):
                        break
                elif command == CMD_UNLINK:
                    target, = struct.unpack(">I", header[20:24])
                    self.device.unlink(conn, seqnum, target)
                else:
                    break
        except (OSError, ConnectionError):
            pass
        self.device.detach(conn)

    def serve(self, server, handler, slots):
        """Accept connections, running each in a thread, up to MAX_CLIENTS at once."""
        while not self.stopping.is_set():
            try:
                conn, peer = server.accept()
            except OSError:
                break
            if not slots.acquire(blocking=False):
                conn.close()
                continue
            threading.Thread(target=self._run_client, args=(handler, conn, peer, slots),
                             daemon=True).start()

    @staticmethod
    def _run_client(handler, conn, peer, slots):
        try:
            handler(conn, peer)
        finally:
            slots.release()

    def serve_usbip(self, server):
        self.serve(server, self.handle_client, self.usbip_slots)

    # Control commands -------------------------------------------------------

    def command(self, line):
        words = line.split()
        if not words:
            return ""
        name, rest = words[0].lower(), words[1:]
        try:
            if name in ("help", "?"):
                return HELP
            if name == "state":
                return self.snapshot().describe()
            if self.stopped:
                return "error: simulator stopped"
            if name == "switches" and len(rest) == 1:
                mask = int(rest[0], 0)
                if not 0 <= mask <= 0xFF:
                    return "error: switch mask must be 0x00-0xff"
                self.set_switches(mask)
                return self.snapshot().describe()
            if name == "flip" and rest:
                bits = [int(bit, 0) for bit in rest]
                if not all(0 <= bit <= 7 for bit in bits):
                    return "error: switch bits are 0-7"
                self.flip(*bits)
                return self.snapshot().describe()
            if name == "unplug":
                return "unplugged" if self.unplug() else "error: not attached"
            if name == "stall" and len(rest) == 1:
                ep = int(rest[0], 0)
                if ep not in (EP_INTERRUPT_IN, EP_BULK_OUT, EP_BULK_IN):
                    return "error: endpoint must be 0x81, 0x06, or 0x88"
                return f"endpoint 0x{ep:02x} stalled" if self.stall(ep) else "error: not attached"
            if name == "plug":
                return self.plug()
            if name == "quit":
                self.stop()
                return "stopping"
        except ValueError:
            return "error: expected a number such as 0x9a or 3"
        return f"error: unknown command {line.strip()!r} (try 'help')"

    def plug(self):
        """Attach with 'usbip attach' (blocks until it finishes); logs and returns the result."""
        reply = self._plug()
        self.log(reply)
        return reply

    def _plug(self):
        if self.stopped:
            return "error: simulator stopped"
        if self.snapshot().attached:
            return "error: already attached"
        usbip = shutil.which("usbip")
        if not usbip:
            return "error: usbip not found; install linux-tools-generic"
        cmd = [usbip, "--tcp-port", str(self.args.port), "attach",
               "-r", self.args.attach_host or self.args.host, "-b", self.busid]
        if os.geteuid() != 0:
            cmd.insert(0, "sudo")
            cmd.insert(1, "-n")
        result = subprocess.run(cmd, capture_output=True, text=True)
        if result.returncode != 0:
            return "error: " + (result.stderr.strip() or "usbip attach failed")
        return "plugged in"

    def serve_control(self, server):
        self.serve(server, self.control_client, self.control_slots)

    def control_client(self, conn, _peer):
        with self.control_lock:
            if self.stopped:
                conn.close()
                return
            self.control_conns.add(conn)
        try:
            self._control_session(conn)
        finally:
            with self.control_lock:
                self.control_conns.discard(conn)

    def _control_session(self, conn):
        with conn, conn.makefile("rw", encoding="utf-8", errors="replace",
                                 newline="\n") as stream:
            try:
                while True:
                    line = stream.readline(MAX_COMMAND + 1)
                    if not line:
                        break
                    if len(line) > MAX_COMMAND:
                        stream.write("error: command too long\n.\n")
                        stream.flush()
                        break
                    reply = self.command(line)
                    stream.write(reply + "\n.\n")
                    stream.flush()
            except OSError:
                pass

    def console(self):
        for line in sys.stdin:
            reply = self.command(line)
            if reply:
                with self.print_lock:
                    print(reply, flush=True)
            if self.stopping.is_set():
                return

    def console_allowed(self):
        """Read commands from stdin unless it is a terminal we do not own.

        A background job (`fx2sim.py &`) that reads its terminal would be
        stopped by SIGTTIN, so it relies on the control port instead.
        """
        try:
            if not sys.stdin.isatty():
                return True
            return os.tcgetpgrp(sys.stdin.fileno()) == os.getpgrp()
        except (OSError, ValueError, AttributeError):
            return False

    def start(self, console=True, auto_attach=True):
        """Open the listeners and start serving in background threads."""
        self.servers = []
        try:
            usbip = socket.create_server((self.args.host, self.args.port), reuse_port=False)
            self.servers.append(usbip)
            control = socket.create_server(("127.0.0.1", self.args.control_port))
            self.servers.append(control)
        except OSError as err:
            for server in self.servers:
                server.close()
            sys.exit(f"fx2sim: cannot listen: {err}")
        threading.Thread(target=self.serve_usbip, args=(usbip,), daemon=True).start()
        threading.Thread(target=self.serve_control, args=(control,), daemon=True).start()
        self.log(f"OSR USB-FX2 (0547:1002) exported as busid {self.busid} on "
                 f"{self.args.host}:{self.args.port}; control on 127.0.0.1:{self.args.control_port}")
        self.log(self.device.state())
        self.log(f"plug it in with: {self.attach_command()}")
        if auto_attach and self.args.attach:
            self.plug()
        if console and self.console_allowed():
            if sys.stdin.isatty():
                self.log("type 'help' for commands")
            # A closed stdin (for example under nohup) just ends the console;
            # the simulator keeps serving until 'quit', Ctrl+C, or SIGTERM.
            threading.Thread(target=self.console, daemon=True).start()

    def attach_command(self):
        port_option = "" if self.args.port == 3240 else f" --tcp-port {self.args.port}"
        return (f"sudo usbip{port_option} attach -r "
                f"{self.args.attach_host or self.args.host} -b {self.busid}")

    def shutdown(self):
        self.stopping.set()
        # Closing the device first means a handshake still in flight on another
        # thread cannot attach after shutdown.
        self.device.close()
        for server in self.servers:
            # On Linux, close() alone does not wake a thread blocked in
            # accept(), which keeps the port bound; shutdown() does.
            try:
                server.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            server.close()
        # Open 'ctl' sessions would otherwise keep driving a stopped simulator.
        with self.control_lock:
            conns = list(self.control_conns)
        for conn in conns:
            try:
                conn.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def run(self):
        self.start()
        signal.signal(signal.SIGTERM, lambda *_: self.stopping.set())
        try:
            while not self.stopping.wait(0.5):
                pass
        except KeyboardInterrupt:
            pass
        finally:
            self.shutdown()


HELP = """commands:
  state                 show switches, LEDs, attach state, and loopback FIFO
  switches MASK         set all eight switches, for example: switches 0x9a
  flip BIT [BIT...]     toggle switch bits 0-7 (one interrupt report)
  unplug                disconnect the board (like pulling the cable)
  stall EP              stall endpoint 0x81, 0x06, or 0x88 from the device side
  plug                  attach again with 'usbip attach' (needs root or sudo -n)
  quit                  unplug and stop the simulator"""


def control_main(args):
    line = " ".join(args.words) or "state"
    try:
        with socket.create_connection(("127.0.0.1", args.control_port), timeout=10) as conn:
            stream = conn.makefile("rw", encoding="utf-8", newline="\n")
            stream.write(line + "\n")
            stream.flush()
            reply = []
            complete = False
            for text in stream:
                if text == ".\n":
                    complete = True
                    break
                reply.append(text)
    except OSError as err:
        sys.exit(f"fx2sim ctl: cannot reach the simulator on port {args.control_port}: {err}")
    output = "".join(reply)
    sys.stdout.write(output)
    if not complete:
        sys.exit("fx2sim ctl: the simulator closed the connection without replying "
                 "(too many open connections?)")
    return 1 if output.startswith("error:") else 0


def byte(text):
    value = int(text, 0)
    if not 0 <= value <= 0xFF:
        raise argparse.ArgumentTypeError("expected a byte such as 0x9a")
    return value


def tcp_port(text):
    value = int(text, 10)
    if not 1 <= value <= 65535:
        raise argparse.ArgumentTypeError("expected a TCP port from 1 to 65535")
    return value


def busid(text):
    parts = text.split("-")
    if len(parts) != 2 or not all(part.isdigit() for part in parts):
        raise argparse.ArgumentTypeError("expected a busid such as 1-1")
    return text


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Simulate an OSR USB-FX2 board as a USB/IP device.",
        epilog="Use 'fx2sim.py ctl COMMAND' from another terminal to flip switches, "
               "show the LEDs, or unplug the board.")
    parser.add_argument("--host", default="127.0.0.1",
                        help="address for the USB/IP server (default 127.0.0.1)")
    parser.add_argument("--port", type=tcp_port, default=3240,
                        help="USB/IP TCP port (default 3240, the usbip default)")
    parser.add_argument("--control-port", type=tcp_port, default=3241,
                        help="local control port for 'ctl' commands (default 3241)")
    parser.add_argument("--busid", type=busid, default="1-1",
                        help="busid to export (default 1-1)")
    parser.add_argument("--switches", type=byte, default=0x9A,
                        help="initial switch mask (default 0x9a)")
    parser.add_argument("--bargraph", type=byte, default=0xFF,
                        help="initial bar graph mask (default 0xff)")
    parser.add_argument("--seven-segment", type=byte, default=0x77,
                        help="initial seven-segment mask (default 0x77, an 'A')")
    parser.add_argument("--fifo-packets", type=int, default=4,
                        help="bulk loopback FIFO depth in 512-byte packets (default 4)")
    parser.add_argument("--attach", action="store_true",
                        help="run 'usbip attach' after starting (needs root or sudo -n)")
    parser.add_argument("--attach-host",
                        help="address 'usbip attach' should connect to (default --host)")
    if argv and argv[0] == "ctl":
        ctl = argparse.ArgumentParser(prog="fx2sim.py ctl",
                                      description="Send one command to a running simulator.",
                                      epilog=HELP, formatter_class=argparse.RawDescriptionHelpFormatter)
        ctl.add_argument("--control-port", type=tcp_port, default=3241)
        ctl.add_argument("words", nargs="*", help="command, for example: flip 0")
        return ctl.parse_args(argv[1:]), True
    args = parser.parse_args(argv)
    if args.fifo_packets < 1:
        parser.error("--fifo-packets must be at least 1")
    return args, False


def main(argv=None):
    args, is_control = parse_args(sys.argv[1:] if argv is None else argv)
    if is_control:
        return control_main(args)
    Simulator(args).run()
    return 0


if __name__ == "__main__":
    sys.exit(main())
