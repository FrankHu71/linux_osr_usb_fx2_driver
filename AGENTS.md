# Repository instructions

- Put the kernel module, Kbuild files, and shared ioctl header in `src/`.
  Put the userspace hardware exerciser in `tests/`. Put the Python USB/IP
  board simulator and its Tkinter front panel (`fx2simgui.py`) in
  `src/simulator/` (standard library only). Keep `fx2sim.py` as the engine and
  `fx2simgui.py` as a view that uses only the engine's public API
  (`subscribe`, `snapshot`, `flip`, `set_switches`, `unplug`, `plug`, `stall`,
  `attach_command`, `start`, `stop`, `stopped`, `shutdown`, and `busid`).
- Keep `src/osrfx2_ioctl.h` as the single definition of the ABI. Preserve
  ioctl numbers, payload sizes, and device names unless a change explicitly
  calls for a compatibility break.
- Validate on Linux with `make -C src` and `make -C tests`. For driver or
  test changes, run the [hardware checks](README.md#load-and-test) when the
  board is available, or against `src/simulator/fx2sim.py` when it is not.
  Report build-only, simulator, and hardware results separately.
- When the driver starts relying on new board behavior (requests, endpoints,
  or timing), update the simulator and its README to match.
- Keep routine hardware checks read-only for switches and displays. If an
  explicit LED write test is needed, record and restore the prior value.
- Do not commit generated binaries, VM images, SSH keys, or machine-specific
  configuration. Keep build and test commands in the README current.
