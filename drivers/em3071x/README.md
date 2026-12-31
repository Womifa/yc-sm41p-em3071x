# Experimental combined EM3071X driver

See the repository [credits and sources](../../README.md#credits-and-sources)
for the original project, contributors, and reference implementations.

This out-of-tree driver is an experimental single-I2C-client replacement for
the Rockchip ALS driver. It keeps the existing `ls_em3071x` Device-Tree
compatible and provides the Rockchip-style endpoints `/dev/lightsensor` and
`/dev/psensor`, plus input devices `lightsensor-level` and `proximity`.
The intended deployment is Debian; Android HAL behavior is not a requirement
for this device.

Installation steps are in the [installation guide](../../INSTALL.md).

Do not install a separate `ps_em3071x.ko` or add a second `@24` I2C node
while the ALS node already exists at bus 3, address 0x24. The I2C core rejects
duplicate client addresses.

Build against the running device's headers:

```sh
make -C /usr/src/linux-headers-6.1-rockchip \
    M="$PWD/drivers/em3071x" ARCH=arm64 \
    CROSS_COMPILE=aarch64-linux-gnu- modules
```

For a temporary hardware test, first record the active driver and input state.
Unbind `3-0024` from `gsensor_em3071x` only after the combined module has built
and its rollback command is ready. Load the combined module, verify both input
and misc devices, then unload it and rebind `3-0024` to `gsensor_em3071x` to
restore the original ALS driver. Do not add a boot-time `insmod` until the
target's Debian hardware behavior, stability, and rollback have been
validated; use the guarded systemd integration below rather than a bare
boot-time `insmod`.

## Debian systemd integration

The opt-in unit in `deploy/em3071x-combined.service` starts
`deploy/switch.sh` before `input-event-daemon.service`. The switch checks
the running kernel, device-tree node, original binding and disabled ALS
state before unbinding `gsensor_em3071x`. It loads the module and requires
both input devices, both misc devices and both raw sysfs attributes. The
unit reports a failure if these checks fail. Its stop/failed-start action
attempts to unload the combined module and restore the original binding;
it does not remove or overwrite the original driver.

The deployed files are `/etc/systemd/system/em3071x-combined.service`,
`/usr/local/lib/em3071x-combined/switch.sh`, and
`/usr/local/lib/em3071x-combined/em3071x_combined.ko`. The module is built
for kernel `6.1.141`; its vermagic is checked before the original driver is
unbound. A kernel update therefore requires a compatible rebuild and
validation. No separate I2C node, device-tree overlay, or `depmod` entry is
used. The deployed module uses thresholds 64/72, offset 0, LED field 5, and
datasheet-order initialization. The switch expects `datasheet_init=Y`, so
update switch and module together. After deployment, registers `0x03`,
`0x04` and `0x0f` read back as `0x40`, `0x48` and `0x00`; no reboot or new
physical range test was performed. The previous module and switch
(thresholds 24/216, offset 5) are kept in
`/var/backups/em3071x-combined-before-offset0/`. To return to them, stop the
unit, copy both files back to `/usr/local/lib/em3071x-combined/`, then start
the unit and its consumers.

The unit only registers the devices: both ALS and PS start disabled. A
separate consumer must enable them using the appropriate misc-device ioctl.
While enabled, `als_raw` and `ps_raw` provide uncalibrated counts; disabled
or failed readings return `ENODATA`. On the tested Debian system
`/dev/psensor` was root-only, so a future non-root service needs an explicit
device-permission policy. No D-Bus service or brightness policy is included.

On the tested RK3566 Debian system, the unit was enabled and the device
rebooted into kernel `6.1.141`. The unit was active, `em3071x_combined` was
bound at `3-0024`, and the input daemon had the new light event open. Both
misc devices, input devices and raw attributes appeared. A post-boot ABI
check independently enabled each sensor and checked raw-data availability;
it then disabled both sensors. This was not a new physical measurement.
The rollback was also tested with an open misc handle: unloading failed,
the marker remained, and retrying after closing the handle restored the
original driver. Android HAL/SensorService integration remains untested.

To disable the unit and return to the original driver:

```sh
sudo systemctl disable em3071x-combined.service
sudo systemctl stop em3071x-combined.service
sudo systemctl restart input-event-daemon
readlink /sys/bus/i2c/devices/3-0024/driver
```

Check that no power-key action is pending before restarting the daemon; its
startup can otherwise request suspend. If the combined module is busy, stop
the application holding its misc device and retry the preserved recovery
marker before restarting the daemon:

```sh
sudo /usr/local/lib/em3071x-combined/switch.sh restore
sudo systemctl reset-failed em3071x-combined.service
```

Check that the result is `gsensor_em3071x` and inspect the kernel log. The
original driver's known `-EEXIST` class warning may recur. A reboot after
disabling the unit is an alternative recovery path if the original driver
cannot be rebound live. Do not force a second client at `3-0024`.

## Datasheet initialization and PS defaults

The source defaults to the EM30718/EM30719 initialization order: write
`0x00` to control `0x01`, interrupt status `0x02`, and `0x0e`, then configure
PS thresholds, PS offset, and ALS thresholds. The read-only module parameter
`datasheet_init=0` selects the previous initialization order instead; it does
not restore the previous PS values. This initial sequence clears both enable
bits and interrupt flags. The installed model is unconfirmed, and writing zero
to `0x0e` is not proof of a reset.

The new PS defaults follow the example: low `0x40` (64), high `0x48` (72),
and offset 0. LED field 5 remains unchanged. The example's 8-count threshold
gap contradicts the datasheet's recommendation of at least 10 counts. These
are uncalibrated values, and the threshold mapping in this polling driver is
not the datasheet's interrupt hysteresis. Compared with 24/216, the new
thresholds also cause more reported PS input values to clamp at 0 or 255;
`ps_raw` retains the raw 8-bit result.

The read-only parameter `datasheet_ps_example=1` additionally selects the
example's LED field 7. The datasheet lists that field as 200 mA but marks the
current TBD.

Do not use the example's LED setting 7 on hardware until the exact sensor
variant and the LED, supply, and board current limits have been verified. In
particular, the shared chip ID does not establish that the installed device
can safely use setting 7. The additional parameter `ps_example_led5=1` uses
the previously tested LED field 5 instead; it requires `datasheet_ps_example=1`
and does not change the example thresholds or offset. The nominal 50 mA for
field 5 is also marked TBD in the datasheets, and has not been measured.
Device-tree properties `ps_threshold_low`, `ps_threshold_high`,
`ps_offset`, and `ps_power`, when present, override the defaults. To recover
the previous PS settings, use 24, 216, 5 and 5 respectively; selecting the
old initialization order additionally requires `datasheet_init=0`. The
provided deployment switch deliberately rejects these overrides and the old
initialization order.

The configuration and register writes can be checked without hardware:

```sh
sh drivers/em3071x/tests/ps_example_test.sh
```

The revised source passed both tests and built against the Debian 6.1.141
headers with vermagic `6.1.141 SMP mod_unload aarch64`. The kernel used GCC
10.3.1 and the module used GCC 12.2.0; `CONFIG_MODVERSIONS` is disabled.
The revised module has not been loaded. The example LED field 7 has not been
loaded or measured on the hardware. Any measurement campaign requires
separate authorization for the temporary unbind, register writes, and
rollback.

The hardware-independent sequence regression can be run on Linux with:

```sh
sh drivers/em3071x/tests/init_sequence_test.sh
```

The test extracts the current initialization function, stubs its register
writes, and checks both profiles and every individual write-failure path.
Run it from the repository root; it does not access the sensor.

## Raw measurements

When the corresponding sensor is enabled, the most recent polled register
values can be read from `als_raw` and `ps_raw` under
`/sys/bus/i2c/devices/3-0024/`. ALS is a 12-bit count and PS is an 8-bit
count; neither is calibrated to lux or distance. A read returns `ENODATA`
when the sensor is disabled or suspended, or when the latest sample failed.
These diagnostic attributes do not replace the existing input-event ABI.
Allow the sensor to settle before comparing it with an external reference.

## Datasheet reference and offset validation

The user supplied EM30713 (2013-03-18), EM30718 v1.0 (2014-07-08) and
EM30719 v1.0 (2014-10-08) datasheets. These files are local-only under
`Datasheets/` and excluded from Git. The installed model has not been
identified beyond the EM3071X family; the shared product ID `0x31` in the
EM30718 and EM30719 datasheets does not distinguish those two variants.
The supplied EM30713 document does not include a register map.

The EM30718 and EM30719 documents (tables 6 and 15, pages 18 and 20)
describe register `0x08` as an 8-bit proximity result, with 255 as the full
scale. Therefore the repeated 255 readings are at the top of the reported
range and cannot distinguish stronger responses. These documents also describe
a 10-bit internal PS ADC (table 4, page 9); the relationship to the 8-bit
result is not established by these observations.

Their table 19 (page 21) describes the PS offset as a four-bit field in bits
4:1; its surrounding register descriptions are not entirely consistent.
The driver now rejects `ps_offset` values above 15 before accessing the chip,
rather than allowing them to set bits outside that field. The default is now
0 as in the datasheet example; it is not a calibrated value. The previously
deployed value was 5. Offset or LED configuration changes require identified
hardware and controlled tests.
The documents do not provide an unambiguous soft-reset command: table 18
(page 20) associates writing zero with normal operation. Do not write a
speculative reset value.

The offset validation was checked with the actual configuration function and
stubbed properties: the then-default 5, 0 and 15 were accepted; 16, 127 and
`UINT32_MAX` were rejected. The prior guard failed the 16 and 127 cases.
The updated module built against the 6.1.141 headers and was subsequently
used for the 7 cm test with the then-default offset 5. Invalid offset properties were
not tested on the sensor. The non-monotonic 7 cm result remains unexplained.

On the Debian device, an operator-authorized initialization write to register
`0x0e` was attempted with the original driver temporarily unbound. The first
attempt stopped without writing: `0x01` was `0x2e`, with the ALS-enable bit
set even though the original driver's enabled ioctl returned 0. After separate
authorization, the ALS bit was temporarily cleared (`0x2e` to `0x2a`), and
PS was confirmed disabled. The `0x0e = 0x00` I2C write was acknowledged;
the register read `0x00` both before and after the write. The original control
value was restored and read back before rebinding the original driver. This
does not establish that the sensor reset or that the original driver's software
state matches its control register. A subsequent 7 cm measurement again
returned 255 throughout; the combined driver's usual initialization was also
performed before that measurement. The input daemon was restarted with consent
and reopened the light input; end-to-end event handling was not tested. Rebind
produced the known `-EEXIST` warning.

## Unbind regression test

`tests/unbind_lifetime.c` checks raw-value availability, independent activation,
and verifies that open misc-device handles return `ENODEV` after the combined
driver is unbound. From the repository root on the target, compile it with:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
    -o /tmp/em3071x-unbind-lifetime \
    drivers/em3071x/tests/unbind_lifetime.c
```

The test changes live sensor state and unbinds `3-0024` when invoked with
`--unbind-3-0024`; without that argument it refuses to run. Use it only with
explicit authorization and an independently prepared cleanup procedure. The
test itself does not reload the original driver.

On Debian kernel 6.1.141, the regression passed with both sensors enabled at
unbind. Disabled raw attributes returned `ENODATA`; enabled values were in the
documented ranges. The kernel was built without KASAN or KUnit. Concurrent
stress, injected read errors, and suspend/resume remain untested. The module
build used GCC 12.2 and warned that the kernel was built with GCC 10.3.1.

## Preliminary light reference measurements

The Galaxy S24 light sensor was read via ADB as an approximate reference.
After a 10-second settling period, the panel raw count was sampled for 15
seconds while the phone was sampled concurrently. These observations are not
an established calibration:

| Condition | Panel ALS raw | Galaxy light reading |
| --- | --- | --- |
| Room light | 137-143 | 201-210 lux |
| Dim room | 3 | Last reported 4 lux |
| Brighter than dim | 10-12 | 91-96 lux |
| Room light repeated | 49-50 | Last reported 161 lux |

The Galaxy sensor reports on change. In the dim run its last event was already
51-65 seconds old during sampling; in the repeated room-light run it was
12-26 seconds old. It remained active, but those values are less certain as
simultaneous observations. Sensor position, optical cover, and spectral
response also affect comparison. Collect more reproducible points before
deriving a lux conversion or changing the light input ABI.

## Preliminary proximity reference measurements

On the Debian device (system date 2026-12-30), a white matte card was held
parallel to the sensor window at the indicated distances. The free-field run
had no object within 30 cm. For each run, only PS was enabled; after a
10-second settling period, `ps_raw` and `ABS_DISTANCE` were sampled once per
second for 15 seconds. The original driver and its disabled ALS state were
restored after each run.

| Condition | PS raw range | ABS_DISTANCE range |
| --- | --- | --- |
| Free field | 0 | 255 |
| Card in contact, 0 cm | 200 | 55 |
| Card, 1 cm | 198 | 57 |
| Card, 2 cm | 198 | 57 |
| Card, 5 cm | 190 | 65 |
| Card, 10 cm | 52-54 | 201-203 |
| Card, 20 cm | 0 | 255 |
| Card, 5 cm repeated | 190 | 65 |
| Card, 7 cm | 255 | 0 |
| Card, 7 cm repeated | 255 | 0 |
| Card, 10 cm repeated | 56 | 199 |
| Card, 7 cm repeated again | 255 | 0 |
| Card, 7 cm after system reboot | 255 | 0 |
| Card, 7 cm after external power cycle | 255 | 0 |
| Card, 7 cm repeated without another power cycle | 255 | 0 |
| Card, 7 cm after `0x0e = 0x00` initialization | 255 | 0 |

These are counts and existing input values, not distances. The 1 cm and 2 cm
results overlap, as do the 20 cm and free-field results; 7 cm also reaches the
maximum count and is higher than 5 cm. The non-monotonic result is repeatable
in these runs, including after a system reboot and an operator-confirmed
external power interruption of at least 30 seconds, but its cause is unknown.
Actual loss of sensor power was not independently verified; an internal supply
could keep it powered. Card positioning, optical reflections, and ambient
light were not independently controlled.
No defensible general centimetre conversion or calibrated switching threshold
follows from these measurements, so neither the driver mapping nor its
thresholds were changed.
Further work needs controlled positioning and lighting, independent repeated
measurements with different targets, and validation of the sensor's register
semantics before proposing a limited calibration.

## Datasheet-order hardware campaign

On Debian kernel 6.1.141, the experimental module was loaded with
`datasheet_init=1` for each run. Its parameter was checked before binding.
The existing PS thresholds, offset and LED setting were retained. After each
test the module was unloaded, the original driver rebound with ALS reporting
disabled, and the input daemon restarted with operator consent. Its new process
opened the restored light input; end-to-end daemon event handling was not
tested. Rebinding continued to produce the known `-EEXIST` warning.

The operator held one condition per run. After 10 seconds settling, 15
one-second samples were recorded:

| Condition | PS raw range | ABS_DISTANCE range |
| --- | --- | --- |
| Free within 30 cm | 0 | 255 |
| White matte card, 0 cm | 224 | 0 |
| Card, 1 cm | 198 | 57 |
| Card, 2 cm | 198 | 57 |
| Card, 5 cm | 190 | 65 |
| Card, 7 cm | 255 | 0 |
| Card, 10 cm | 60 | 195 |
| Card, 20 cm | 0 | 255 |
| Card, 0 cm repeated | 200 | 55 |
| Card, 7 cm repeated | 252-254 | 0 |

| ALS condition | ALS raw range | ABS_MISC index |
| --- | --- | --- |
| Bright | 216-239 | 4 |
| Covered | 1 | 0 |

ALS changed plausibly between the two conditions, and the existing
`unbind_lifetime` test passed under this profile, including independent
activation and open-handle unbind checks. These tests do not establish
calibrated lux, calibrated distance, or long-term stability.

Changing the initialization order alone did not remove the 7 cm maximum-range
response or the non-monotonic distance series. The 1 cm and 2 cm results still
overlap, as do the 20 cm and free-field results. The 0 cm repeats also differ;
position and illumination were not independently controlled. No causal
improvement or accurate centimetre conversion can be inferred from these
measurements.

## Datasheet threshold and offset campaign

The subsequent campaign uses `datasheet_init=1 datasheet_ps_example=1
ps_example_led5=1`: low/high thresholds 64/72, offset 0, and the previously
used LED field 5. This is not the complete datasheet example, which selects
LED field 7. After confirmation of each condition, the test enables only PS,
settles for at least 10 seconds, and samples `ps_raw` and `ABS_DISTANCE` for
at least 15 seconds. The PS raw value is an 8-bit count; `ABS_DISTANCE` is
the driver's mapped index, not a physical distance.

| Condition | PS raw | ABS_DISTANCE | UTC first/last sample |
| --- | --- | --- | --- |
| Free within 30 cm | 0 | 255 | 2026-12-30 12:57:14–12:57:30 |
| White matte card, 7 cm | 255 | 0 | 2026-12-30 12:59:07–12:59:23 |
| White matte card, 5 cm | 255 | 0 | 2026-12-30 13:00:31–13:00:47 |
| White matte card, 10 cm | 157 | 0 | 2026-12-30 13:01:37–13:01:53 |
| White matte card, 20 cm | 9 | 255 | 2026-12-30 13:02:43–13:02:59 |
| White matte card, contact | 255 | 0 | 2026-12-30 13:03:45–13:04:01 |
| White matte card, 7 cm repeated | 255 | 0 | 2026-12-30 13:04:52–13:05:08 |
| Free within 30 cm, repeated | 0 | 255 | 2026-12-30 13:05:56–13:06:12 |

After each run the module was unloaded, `gsensor_em3071x` rebound with ALS
disabled, and the input daemon restarted and confirmed to hold the restored
light event. The existing `-EEXIST`/`lsensor_class` kernel warning recurred
on rebind. Event processing by the daemon was not independently tested.
The sensor distinguishes the sampled free field from 7 cm in both runs, but
its 8-bit PS raw output reached the maximum 255 at contact, 5 cm, and 7 cm.
The 10 cm raw count was 157, but the new high threshold also maps it to
`ABS_DISTANCE=0`. These points do not establish a distance calibration or
resolve the earlier non-monotonic response: saturation hides differences.
Compared with the preceding campaign, both offset and thresholds changed, so
no causal effect can be established from this comparison. ALS was not
retested with this specific profile.

## Free-field PS offset sweep

All 16 offsets (register `0x0f` bits 4:1) were written at runtime with no object
within 30 cm (operator-confirmed). LED code was 5, the backlight stayed at 0.
Each step had 10 seconds settling and 62 `ps_raw` samples over about 15.5
seconds.

| Offset | `ps_raw` free field |
| --- | --- |
| 0 | constant 1 (also on repetition) |
| 1-15 | constant 0 (offset 5 also on repetition) |

The original register value `0x0a` was restored and read back. This establishes
only that offset 0 has a very small, non-clipped baseline with no false signal.
It does **not** rank detection range: that needs the same offsets measured with
a target at a fixed distance.

## Debian integration checks

On 2026-12-30 the combined driver was temporarily tested on Debian 6.1.141
with its existing defaults and neither experimental parameter enabled. For
each condition ALS alone was enabled; after at least 10 seconds settling,
17 samples were taken over 16 seconds:

| Condition | ALS raw counts | ABS_MISC index | UTC first/last sample |
| --- | --- | --- | --- |
| Bright | 56–57 | 1 | 13:13:33–13:13:49 |
| Covered | 1 | 0 | 13:17:20–13:17:36 |

The input-event-daemon was restarted with consent while the combined driver
was active, and was observed holding its light event device. That confirms
an open handle, not end-to-end ALS processing. The inspected daemon
configuration defines key, switch and idle actions but no light-specific
action. No process had `/dev/lightsensor` open when checked afterward; the
intended ALS/PS consumer is to be developed separately and has not been
tested.

With the same default configuration, `tests/unbind_lifetime.c` also passed:
it checked independent ALS/PS activation, raw-value availability, and open
misc handles after unbinding the combined driver. This is a functional
interface test, not a physical calibration or stress test.

On 2026-12-30 a separate, operator-authorized one-hour soak used the default
initialization and PS settings (thresholds 24/216, offset 5, LED field 5).
Both sensors were enabled, and the operator confirmed a free field within
30 cm. Following a 10-second settle, 3,600 one-second raw-value checks ran
for 3,600 seconds, ending at 14:36:06 UTC. ALS ranged from 5 to 92 counts;
PS remained at 0. Both enable states remained asserted, every sampled raw
read was in range, and no combined-driver read errors appeared in the
queried kernel log. This is a liveness check under one condition, not a
proximity calibration or proof of recovery from injected errors.

The test ran as a temporary systemd unit with a time limit and a separate
cleanup hook. The input-event-daemon held the combined driver's light event
during the test. Cleanup unloaded the combined module, restored
`gsensor_em3071x` with ALS disabled, and restarted the daemon, which reopened
the original light event. The existing original-driver `-EEXIST` and
`lsensor_class` warning recurred on rebind.

After each test the combined module was unloaded, `gsensor_em3071x` rebound
with ALS disabled, and the daemon restarted and observed holding the restored
light event. The existing original-driver `-EEXIST` and `lsensor_class`
warning recurred on each rebind. The daemon's configuration also runs
`power-key.sh release` at startup, which can request suspend if a power-key
action is pending. Check for this risk before any future daemon restart.

An operator-authorized `pm_test=devices` test with both sensors enabled
returned after 6.376 seconds; both enabled states and raw-value reads were
available afterward. This exercises the device suspend/resume stage but not
full system sleep or wakeup. The test setting was restored to `none`, the
original driver rebound, and the daemon restarted. During resume the kernel
reported a `naneng-combphy` PHY-ready timeout, an xHCI resume error and
USB root-hub reset/lost-power messages. Afterward SSH and Ethernet were
reachable, the xHCI controller was bound and runtime-active, and only the two
USB root hubs were enumerated. The operator confirmed that display and touch
worked and that no USB peripherals were connected. USB peripheral operation
was not tested. The PHY timeout also appears in the boot log, but its impact
remains unresolved. The original-driver `-EEXIST` warning also recurred during
rollback.

At this point in the test sequence, long-term operation, fault recovery, full
system sleep/wakeup and consumer behavior had not yet been validated. The
later tests and the remaining USB warnings are described below.

On 2026-12-30 a separately authorized full-suspend baseline was prepared
with the original driver. The RTC alarm was set, but `systemctl suspend
--check-inhibitors=yes` refused the operation because the `linaro` desktop
session was logged in. The test did not enter suspend; its own RTC alarm was
cleared, the original driver remained bound, and the input daemon remained
active. With separate consent the operator's graphical session was then
terminated, and the baseline test was retried. The RTC woke the system after
approximately 43.9 seconds of deep sleep; the original driver remained bound,
ALS remained disabled, and the daemon was active. The RTC alarm was no longer
pending afterward.

On that baseline resume, the original driver was active, yet the kernel
reported the PHY timeout and xHCI resume errors and root-hub power loss/reset
on both `xhci-hcd.0.auto` and `xhci-hcd.3.auto`. The externally accessible
USB keyboard on `xhci-hcd.3.auto` was re-enumerated; the operator confirmed
that both the keyboard and display worked afterward. There was no accessible
peripheral on `xhci-hcd.0.auto` to validate its recovery. The warnings
therefore are not specific to the combined driver, but their effects remain
unresolved.

On 2026-12-30 a separately authorized full-suspend comparison used the
combined driver with default settings and both sensors enabled. The operator
confirmed a free field within 30 cm. Before sleep, after 10 seconds settling,
17 samples over 16 seconds yielded ALS 10–24 counts and PS 0. The system
woke after approximately 44.2 seconds of deep sleep; both enabled states
remained set. After another 10-second settle, 17 samples over 16 seconds
yielded ALS 13–23 counts and PS 0. This confirms available readings under
one unchanged condition, not a post-resume change-response or a calibrated
distance. The test-specific RTC alarm was no longer pending.

The kernel again reported the same PHY timeout, xHCI resume errors and
root-hub resets on both controllers observed with the original driver. The
keyboard re-enumerated, and the operator confirmed that both display and
keyboard worked. The cleanup unloaded the combined module, restored
`gsensor_em3071x` with ALS disabled, and restarted the input daemon; the
known original-driver `-EEXIST` warning recurred.

## RK3566 test status

In these earlier temporary tests, the module built against the device's
6.1.141 headers. It created both input devices and both misc endpoints, and the
ALS/PS enable ioctls were independently controllable. An initial test did not
show reliable changes. A later test, with one manually maintained condition
per run, gave the following results after a 10-second settling period and 15
one-second samples:

| Condition | ALS index | PS value |
| --- | --- | --- |
| Free | 2 | 255 |
| Hand near | 1 | 57-60 |
| Free again | 3 | 255 |
| Covered/dark | 1 | 54 |
| Bright | 2 | 255 |
| Hand near again | 1 | 55-56 |
| Object in contact | 1 | 54 |
| Bright again | 7 | 255 |
| Covered/dark again | 1 | 53-54 |

The first run produced all samples, but its test script reported an error
afterward; the other runs completed successfully. These observations show
repeatable near/free and dark/bright changes under these conditions, not
calibrated lux or distance, reliable thresholds, or long-term Debian behavior.
Covering the sensor also affects proximity. These early results alone did not
justify persistent installation; see the later validation and the current
Debian systemd integration above.

The device was restored to `gsensor_em3071x`; `lightsensor-level` and
`/dev/lightsensor` were present afterward. The reachable system runs Debian;
Android HAL/SensorService testing is not part of its deployment target.
Manual unbind/rebind also logged an `-EEXIST` sensor-class warning, although
the original ALS input and misc endpoints registered. This hot-rebind warning
remains unresolved. A subsequent original-driver test briefly enabled ALS,
waited 10 seconds, and read indices 0 and 1 over 15 seconds of room light;
the original disabled state was restored. This single-condition test does not
establish full light/dark behavior. During unbind, the running
`input-event-daemon` logged `No such device` for the light input. The service
remained active, but its input-handle recovery was not established. After the
proximity measurement series and the later 7 cm repeats, the service was
restarted with operator consent. Each new process opened the restored light
input's `/dev/input/event2` node; end-to-end processing of a subsequent
light event was not tested. Rebinding the original driver continued to
produce the class warning.

To restore the original binding after a temporary test:

```sh
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/em3071x_combined/unbind
sudo rmmod em3071x_combined
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/gsensor_em3071x/bind
```
