# Copilot instructions

Follow the [repository instructions](../AGENTS.md). This is an out-of-tree
Linux kernel module, not a Windows driver. Build the module against the
running Ubuntu kernel's headers, and build the userspace test independently.
Do not treat a successful build or an emulated run as a physical USB test.

## Project
Linux OSR USB-FX2 driver development.

## Coding Rules
- Preserve existing driver functionality.
- Avoid unrelated code changes.
- Explain changes to USB and PnP handling.

## Documentation Rules
For each meaningful task:

1. Summarize the objective.
2. List files changed.
3. Explain important design decisions.
4. Record build and test results.
5. Identify unresolved issues.
6. Document recommended next steps.

## Validation
- Never claim tests passed unless executed.
- Distinguish proposed changes from completed changes.
- Record the Windows SDK and WDK versions when relevant.
- Identify whether testing used real hardware or a VM.

## Safety
- Do not silently modify driver installation settings.
- Do not disable Windows security features without
  explaining why.
- Do not commit credentials or private information.