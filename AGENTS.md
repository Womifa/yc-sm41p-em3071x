# Agent working guide

## Project map

- `drivers/em3071x/` holds the YC-SM41P/RK3566 driver,
  which uses one I2C client for light and proximity; read its README for build
  instructions, measured results, and rollback. The deployment runs Debian.
- `INSTALL.md` is the German installation guide; keep it in step with the
  driver, `deploy/`, and `tests/`.

## Workflow

1. Inspect `git status --short --branch`, relevant sources, documentation,
   and existing tests before editing. Preserve unrelated work.
2. Verify the target model, software version, and actual device state rather
   than assuming that a previous test or a path still describes the device.
   Clearly distinguish observed facts from hypotheses and untested behavior.
3. Keep changes focused. Document changed interfaces, build steps, risks,
   test results, and rollback where relevant.
4. Run the smallest relevant existing build or tests and report the exact
   result. A successful build, registered input device, or ioctl return alone
   does not establish correct physical behavior.
5. Before committing, inspect the diff and status. Commit only task-related
   files when requested; never include credentials, captures, or generated
   binaries without an explicit reason.

## Hardware safety

- Begin with read-only checks. Identify the bound driver, device-tree node,
  active consumers, sensor endpoints, kernel version, and available rollback
  path before changing live state. Back up files before replacing them.
- Obtain explicit authorization before unbinding a working driver, writing
  hardware registers, changing device tree or firmware, installing modules,
  altering boot configuration, or otherwise making persistent changes.
  Do not guess register definitions or force a second I2C client onto an
  occupied address. Stop if the target or rollback path is uncertain.
- For temporary experiments, verify module/kernel compatibility first. Arrange
  cleanup for errors and interruption, restore the original state, and verify
  it afterward. Report failed cleanup or kernel warnings explicitly; the
  RK3566 ALS driver has previously logged an `-EEXIST` class warning on rebind.
- For manual ALS/PS tests, request exactly one physical condition per run.
  After the operator confirms it, allow at least 10 seconds to settle, then
  sample for at least 15 seconds. Record the condition, timing, values, units or
  indices, and errors. Compare repeated conditions, but do not infer calibrated
  distance, lux, wakeup, or Android integration from raw input values alone.
- Do not enable persistent installation until the relevant hardware and
  integration tests pass. Linux tests do not substitute for Android
  SensorService/HAL tests.

## Validation entry points

- For the EM3071X module, use the kernel-header build and rollback guidance in
  `drivers/em3071x/README.md`. Match the running kernel
  and inspect module compatibility before any load.
