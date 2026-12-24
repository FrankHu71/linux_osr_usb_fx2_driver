# Repository instructions

- Put the kernel module, Kbuild files, and shared ioctl header in `src/`.
  Put the userspace hardware exerciser in `tests/`.
- Keep `src/osrfx2_ioctl.h` as the single definition of the ABI. Preserve
  ioctl numbers, payload sizes, and device names unless a change explicitly
  calls for a compatibility break.
- Validate on Linux with `make -C src` and `make -C tests`. For driver or
  test changes, run the [hardware checks](README.md#load-and-test) when the
  board is available. Report build-only results separately from hardware results.
- Keep routine hardware checks read-only for switches and displays. If an
  explicit LED write test is needed, record and restore the prior value.
- Do not commit generated binaries, VM images, SSH keys, or machine-specific
  configuration. Keep build and test commands in the README current.
