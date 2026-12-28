#!/usr/bin/env python3
"""Front panel (view) for the OSR USB-FX2 simulator.

fx2sim.py is the engine: it owns the board state and the USB/IP and control
servers. This file is only a view. It subscribes to the engine's BoardState
snapshots and log lines, draws them, and turns clicks into engine actions
(flip, unplug, plug). It never reads or changes engine internals.

    python3 src/simulator/fx2simgui.py
    sudo modprobe vhci-hcd
    sudo usbip attach -r 127.0.0.1 -b 1-1

It accepts the same options as fx2sim.py, and 'fx2sim.py ctl ...' still works
while the window is open. Needs Tkinter (on Ubuntu: sudo apt install python3-tk).
"""

import collections
import os
import signal
import sys
import threading

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fx2sim  # noqa: E402

try:
    import tkinter as tk
    from tkinter import scrolledtext
except ImportError:
    sys.exit("fx2simgui: Tkinter is not installed (on Ubuntu: sudo apt install python3-tk)")

BOARD = "#1f3b2d"
PANEL = "#16291f"
TEXT = "#e8efe9"
MUTED = "#9db5a6"
SEG_ON, SEG_OFF = "#ff3b30", "#3a1d1b"
BAR_ON, BAR_OFF = "#4cff6a", "#1c3522"
DIP_BODY, DIP_SLOT, DIP_KNOB = "#c62828", "#f5f5f5", "#424242"
POLL_MS = 40
LOG_LINES = 1000


# Widgets: each draws one part of the board from plain values. ---------------

class SevenSegment(tk.Canvas):
    """One digit drawn from the raw mask, using the board's segment wiring."""

    L, T, X, Y = 84, 16, 34, 22

    def __init__(self, parent):
        super().__init__(parent, width=170, height=230, bg=PANEL, highlightthickness=0)
        L, T, X, Y = self.L, self.T, self.X, self.Y
        origins = {
            "a": ("h", X, Y), "g": ("h", X, Y + L), "d": ("h", X, Y + 2 * L),
            "f": ("v", X, Y), "b": ("v", X + L, Y),
            "e": ("v", X, Y + L), "c": ("v", X + L, Y + L),
        }
        self.items = {}
        for name, (kind, x, y) in origins.items():
            self.items[name] = self.create_polygon(self._segment(kind, x, y), fill=SEG_OFF,
                                                   outline=PANEL, width=2)
        r = T * 0.55
        dx, dy = X + L + T + 6, Y + 2 * L
        self.items["."] = self.create_oval(dx - r, dy - r, dx + r, dy + r, fill=SEG_OFF, outline="")

    def _segment(self, kind, x, y):
        L, h = self.L, self.T / 2
        if kind == "h":
            return [x, y, x + h, y - h, x + L - h, y - h, x + L, y, x + L - h, y + h, x + h, y + h]
        return [x, y, x + h, y + h, x + h, y + L - h, x, y + L, x - h, y + L - h, x - h, y + h]

    def show(self, mask):
        for bit, name in enumerate(fx2sim.SEGMENT_BITS):
            self.itemconfigure(self.items[name], fill=SEG_ON if mask & (1 << bit) else SEG_OFF)


class BarGraph(tk.Canvas):
    W, H, GAP, X, Y = 26, 90, 10, 14, 14

    def __init__(self, parent):
        width = 2 * self.X + 8 * self.W + 7 * self.GAP
        super().__init__(parent, width=width, height=self.H + 50, bg=PANEL, highlightthickness=0)
        self.leds = []
        for bit in range(8):
            x = self.X + bit * (self.W + self.GAP)
            self.leds.append(self.create_rectangle(x, self.Y, x + self.W, self.Y + self.H,
                                                   fill=BAR_OFF, outline=""))
            self.create_text(x + self.W / 2, self.Y + self.H + 12, text=str(bit + 1),
                             fill=TEXT, font=("TkDefaultFont", 10, "bold"))
            self.create_text(x + self.W / 2, self.Y + self.H + 28, text=f"b{bit}",
                             fill=MUTED, font=("TkDefaultFont", 8))

    def show(self, mask):
        for bit, led in enumerate(self.leds):
            self.itemconfigure(led, fill=BAR_ON if mask & (1 << bit) else BAR_OFF)


class DipSwitches(tk.Canvas):
    W, H, GAP, X, Y = 26, 64, 10, 20, 22

    def __init__(self, parent, on_toggle):
        width = 2 * self.X + 8 * self.W + 7 * self.GAP
        super().__init__(parent, width=width, height=self.H + 70, bg=PANEL,
                         highlightthickness=0, cursor="hand2")
        self.create_rectangle(self.X - 10, self.Y - 12, width - self.X + 10, self.Y + self.H + 12,
                              fill=DIP_BODY, outline="")
        self.knobs = []
        self.values = []
        for bit in range(8):
            x = self.X + bit * (self.W + self.GAP)
            tag = f"sw{bit}"
            self.create_rectangle(x, self.Y, x + self.W, self.Y + self.H, fill=DIP_SLOT,
                                  outline="", tags=tag)
            self.knobs.append(self.create_rectangle(0, 0, 0, 0, fill=DIP_KNOB, outline="", tags=tag))
            self.values.append(self.create_text(x + self.W / 2, self.Y + self.H + 24, text="",
                                                fill=TEXT, font=("TkDefaultFont", 10, "bold")))
            self.create_text(x + self.W / 2, self.Y + self.H + 42, text=f"SW{bit + 1}",
                             fill=MUTED, font=("TkDefaultFont", 8))
            self.tag_bind(tag, "<Button-1>", lambda _e, b=bit: on_toggle(b))

    def show(self, mask):
        for bit, knob in enumerate(self.knobs):
            x = self.X + bit * (self.W + self.GAP)
            on = bool(mask & (1 << bit))
            top = self.Y + 4 if on else self.Y + self.H / 2
            self.coords(knob, x + 4, top, x + self.W - 4, top + self.H / 2 - 4)
            self.itemconfigure(self.values[bit], text="1" if on else "0")


# The panel: wires engine events into widgets and user input into actions. ---

class FrontPanel:
    def __init__(self, root, sim):
        self.root = root
        self.sim = sim
        # Engine callbacks run on simulator threads. They only hand values off:
        # the latest BoardState replaces any older one, and log lines are kept
        # up to LOG_LINES, so a stalled Tk thread cannot make memory grow.
        # poll() on the Tk thread picks them up.
        self.pending_lock = threading.Lock()
        self.pending_state = None
        self.pending_log = collections.deque(maxlen=LOG_LINES)
        sim.subscribe(on_state=self._on_state, on_log=self._on_log)
        self.shown = None

        root.title("OSR USB-FX2 simulator")
        root.configure(bg=BOARD)
        root.protocol("WM_DELETE_WINDOW", self.close)

        header = tk.Frame(root, bg=BOARD)
        header.pack(fill="x", padx=14, pady=(12, 4))
        tk.Label(header, text="OSR USB-FX2  (0547:1002)", bg=BOARD, fg=TEXT,
                 font=("TkDefaultFont", 14, "bold")).pack(side="left")
        tk.Button(header, text="Plug in", command=self.plug).pack(side="right", padx=(6, 0))
        tk.Button(header, text="Unplug", command=self.unplug).pack(side="right")
        self.status = tk.Label(root, bg=BOARD, fg=MUTED, anchor="w", justify="left",
                               font=("TkDefaultFont", 10))
        self.status.pack(fill="x", padx=14)

        body = tk.Frame(root, bg=BOARD)
        body.pack(padx=14, pady=8)
        seg_box = self._box(body, "Seven-segment display")
        seg_box.grid(row=0, column=0, rowspan=2, sticky="ns", padx=(0, 10))
        self.segment = SevenSegment(seg_box)
        self.segment.pack(padx=8)
        self.segment_text = self._value(seg_box)

        bar_box = self._box(body, "Bar graph  (LED 1 = bit 0)")
        bar_box.grid(row=0, column=1, sticky="ew")
        self.bargraph = BarGraph(bar_box)
        self.bargraph.pack(padx=8)
        self.bargraph_text = self._value(bar_box)

        dip_box = self._box(body, "DIP switches  (click to flip; SW1 = bit 0, up = 1)")
        dip_box.grid(row=1, column=1, sticky="ew", pady=(10, 0))
        self.switches = DipSwitches(dip_box, self.flip)
        self.switches.pack(padx=8)
        self.switches_text = self._value(dip_box)

        self.log_view = scrolledtext.ScrolledText(root, height=8, bg="#0d1a12", fg=MUTED,
                                                  insertbackground=TEXT, relief="flat",
                                                  font=("TkFixedFont", 9), state="disabled")
        self.log_view.pack(fill="both", expand=True, padx=14, pady=(0, 12))
        for key in range(1, 9):
            root.bind(str(key), lambda _e, b=key - 1: self.flip(b))

        self.render(sim.snapshot())
        self.poll()

    def _box(self, parent, title):
        return tk.LabelFrame(parent, text=title, bg=PANEL, fg=TEXT, bd=1, relief="solid",
                             labelanchor="n", font=("TkDefaultFont", 10, "bold"), padx=4, pady=6)

    def _value(self, parent):
        label = tk.Label(parent, bg=PANEL, fg=TEXT, font=("TkFixedFont", 11))
        label.pack(pady=(2, 0))
        return label

    # User actions -> engine ---------------------------------------------------

    def flip(self, bit):
        self.sim.flip(bit)

    def unplug(self):
        if not self.sim.unplug():
            self.append_log(["not attached"])

    def plug(self):
        # 'usbip attach' can take a while; never block the Tk thread. The
        # engine logs the result, which arrives here as a log event.
        threading.Thread(target=self.sim.plug, daemon=True).start()

    def close(self):
        self.sim.shutdown()
        self.root.destroy()

    # Engine events -> view ----------------------------------------------------

    def _on_state(self, state):
        with self.pending_lock:
            self.pending_state = state

    def _on_log(self, line):
        with self.pending_lock:
            self.pending_log.append(line)

    def poll(self):
        if self.sim.stopped:
            self.close()
            return
        with self.pending_lock:
            state, self.pending_state = self.pending_state, None
            lines = list(self.pending_log)
            self.pending_log.clear()
        if state is not None:
            self.render(state)
        self.append_log(lines)
        self.root.after(POLL_MS, self.poll)

    def render(self, state):
        if state == self.shown:
            return
        self.shown = state
        self.segment.show(state.segment)
        self.segment_text.configure(text=fx2sim.describe_segments(state.segment))
        self.bargraph.show(state.bargraph)
        self.bargraph_text.configure(text=fx2sim.describe_bargraph(state.bargraph))
        self.switches.show(state.switches)
        self.switches_text.configure(text=f"0x{state.switches:02x}")
        if state.attached:
            self.status.configure(text=f"Attached over USB/IP as bus ID {self.sim.busid} "
                                       f"(configuration {state.configuration})", fg=BAR_ON)
        else:
            self.status.configure(text="Not attached. Plug in with:  "
                                       + self.sim.attach_command(), fg="#ffcc66")

    def append_log(self, lines):
        if not lines:
            return
        self.log_view.configure(state="normal")
        self.log_view.insert("end", "".join(line + "\n" for line in lines))
        # Keep a bounded history; Lab 10 alone logs a line per digit.
        excess = int(self.log_view.index("end-1c").split(".")[0]) - 1 - LOG_LINES
        if excess > 0:
            self.log_view.delete("1.0", f"{excess + 1}.0")
        self.log_view.see("end")
        self.log_view.configure(state="disabled")


def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    if argv and argv[0] == "ctl":
        sys.exit("fx2simgui: use 'fx2sim.py ctl ...' to control a running simulator")
    args, _ = fx2sim.parse_args(argv)
    try:
        root = tk.Tk()
    except tk.TclError as err:
        sys.exit(f"fx2simgui: cannot open a window ({err}); "
                 "run fx2sim.py for a terminal-only simulator")
    sim = fx2sim.Simulator(args)
    panel = FrontPanel(root, sim)  # subscribe before start() so no event is missed
    # Attach after the window exists, from a worker, so a slow 'usbip attach'
    # cannot freeze the GUI.
    sim.start(console=False, auto_attach=False)
    if args.attach:
        root.after(0, panel.plug)
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda *_: sim.stop())
    root.mainloop()
    return 0


if __name__ == "__main__":
    sys.exit(main())
