# Combined EM3071X driver

Out-of-tree driver that serves ambient light (ALS) and proximity (PS) of the
EM3071X through one I2C client on the YC-SM41P (RK3566, Debian). It replaces
the light-only `gsensor_em3071x` at runtime and keeps the existing
`ls_em3071x` device-tree node at bus 3, address `0x24`. Do not add a second
node or load a separate `ps_em3071x` module for that address.

Installation: [installation guide](../../INSTALL.md) (German). Origin and
credits: [credits and sources](../../README.md#credits-and-sources).

## Interfaces

| | Light | Proximity |
| --- | --- | --- |
| Input device | none | `proximity` |
| Event | none | `ABS_DISTANCE`, see below |
| Misc device | `/dev/lightsensor` | `/dev/psensor` |
| Get / enable ioctl | `0x80086c01` / `0x40086c02` | `0x80087001` / `0x40087002` |
| Raw value | `als_raw` (12 bit) | `ps_raw` (8 bit) |
| Calibrated value | `als_lux` (lux, two decimals) | none |

Both sensors start disabled and are enabled independently. The sysfs attributes
are in `/sys/bus/i2c/devices/3-0024/` and return `ENODATA` while the sensor is
disabled or suspended, or after a failed read.

Unlike the original `gsensor_em3071x`, this driver has no `lightsensor-level`
input device and sends no `ABS_MISC` events. Programs that expect them fail
visibly; read `als_raw` or `als_lux` instead.

## ALS sampling notifications

After each successful ALS register read, the driver notifies both `als_raw`
and `als_lux`, even when the value is unchanged. Open either attribute, read it
once, then wait using `poll()` for `POLLPRI` (sysfs may also report `POLLERR`).
After a notification, seek to offset zero and read again. ALS must be enabled
using `/dev/lightsensor`. A failed read is logged and produces no notification;
use a timeout and check the attribute for `ENODATA` when monitoring a service.
On resume, ALS notification waits until the enabled PS sensor has also been
restored and read successfully.

The notification means that the driver obtained a sample, not that the chip
completed a distinct new conversion. Notifications can be coalesced if the
consumer is slow; they are not a queue or a conversion counter.

For example, while ALS is enabled by a consumer:

```python
import os
import select

fd = os.open("/sys/bus/i2c/devices/3-0024/als_lux", os.O_RDONLY)
try:
    poller = select.poll()
    poller.register(fd, select.POLLPRI | select.POLLERR)
    print(os.read(fd, 64).decode().strip())
    while True:
        if not poller.poll(5000):
            raise TimeoutError("no ALS sample notification for 5 seconds")
        os.lseek(fd, 0, os.SEEK_SET)
        print(os.read(fd, 64).decode().strip())
finally:
    os.close(fd)
```

The driver defaults to a 100 ms delay between polls, initially from device tree
`poll_delay_ms`, clamped to 5–200 ms. The light sensor's `SET_RATE` ioctl can
change the shared delay (and therefore the subsequent PS poll delay); scheduling
and I2C overhead add latency. ALS is also read immediately on enable and resume.
The EM30718/19 datasheets describe an ALS conversion every 100 ms; the driver
does not synchronize its polling with conversions or check a conversion-ready
flag. Reads can repeat or skip conversions, even at a nominal 100 ms. The two
ALS data bytes are read in separate I2C transactions, so coherence across a
conversion boundary is not established.

## Lux value

`als_lux` is `als_raw / 2.47`, following figure 13 on page 22 of the EM30718 and
EM30719 datasheets (247 counts = 100 lux). One count is about 0.4 lux; full
scale (4095) is about 1658 lux and means "at least that bright".

This is the **nominal datasheet calibration** of the bare sensor. It was not
checked against a lux meter on the panel and does not account for the cover
glass, the light source or part spread.

`ABS_DISTANCE` is derived from the raw count and the two thresholds:

| `ps_raw` | `ABS_DISTANCE` |
| --- | --- |
| `>=` high threshold (72) | 0 (near) |
| `<=` low threshold (64) | 255 (far) |
| in between | `255 - ps_raw` |

A service that needs more than near/far should read `ps_raw` and apply its own
thresholds and hysteresis.

## PS value is not monotonic in distance

**A closer object does not always give a higher PS value.** The EM30718
datasheet (v1.0, page 22, figure 14) plots PS value against distance for
white, grey and black cards. For the grey and black cards the value starts at
zero at zero distance, rises to a peak and then falls again. Height and
position of the curve depend strongly on the reflectivity of the object.

Consequences:

* A high value means that something is close.
* A low value does **not** prove that nothing is there: a very close,
  especially dark, object can read like a distant or absent one, and
  `ABS_DISTANCE` can then report "far".
* One value can correspond to two distances, so it cannot be converted into
  centimetres.

With offset 5 and a white card we measured 200–224 at contact, 190 at 5 cm,
255 at 7 cm and 52–60 at 10 cm. This non-monotonic shape was repeatable and is
in line with the figure, although the figure's white-card curve itself shows no
dip at short range, so the exact cause is not proven. With offset 0, contact,
5 cm and 7 cm all read 255, which would hide such a dip.

The figure labels its distance axis in millimetres; do not rely on its absolute
distances. The variant of the installed chip has not been identified.

## Measurements

All values were taken on the panel with LED field 5, after at least 10 seconds
of settling and over at least 15 seconds per condition. Card positioning and
ambient light were not controlled.

| White matte card | Offset 0 (current) | Offset 5 |
| --- | --- | --- |
| None within 30 cm | 0–1 | 0 |
| Contact | 255 | 200–224 |
| 1–2 cm | not measured | 198 |
| 5 cm | 255 | 190 |
| 7 cm | 255 | 252–255 |
| 10 cm | 157 | 52–60 |
| 20 cm | 9 | 0 |

Offset 0 gave more signal at 10 and 20 cm, at the price of saturation at close
range. A sweep over all offsets without an object read a constant 1 at offset 0
and 0 at offsets 1–15.

ALS raw counts: covered 1–3, dim to normal room light about 10–140, bright
about 220–240. A phone used as a rough reference showed no stable ratio to the
counts and mostly read higher than `als_lux` would.

## Configuration

| Setting | Default | Device-tree property | Register |
| --- | --- | --- | --- |
| PS low threshold | 64 | `ps_threshold_low` | `0x03` |
| PS high threshold | 72 | `ps_threshold_high` | `0x04` |
| PS offset (0–15) | 0 | `ps_offset` | `0x0f`, bits 4:1 |
| LED drive field | 5 | `ps_power` | `0x01`, bits 5:3 |
| Poll interval in ms (5–200) | 100 | `poll_delay_ms` | |

Thresholds and offset follow the EM30718/19 datasheet example. Its threshold
gap of 8 counts is below the 10 counts the datasheet recommends, and the driver
polls and does not use them as interrupt hysteresis. Offset values above 15 are
rejected. According to the datasheet, each offset step removes roughly 32
counts of signal.

Initialization always clears `0x01`, `0x02` and `0x0e` in the datasheet
example's order, then writes thresholds and offset. The former module parameters
`datasheet_init`, `datasheet_ps_example` and `ps_example_led5` were removed.
The LED field defaults to 5; a device-tree `ps_power` override is still supported
for manual use.

**Do not enable LED field 7** until the sensor variant and the LED, supply and
board current limits are verified. The datasheets list it as 200 mA with the
current marked TBD (field 5: 50 mA, also TBD, not measured here). It has never
been used on this hardware.

The deployment script refuses device-tree overrides.

## Build and test

From the repository root, against the running kernel's headers:

```sh
sh drivers/em3071x/tests/init_sequence_test.sh
sh drivers/em3071x/tests/ps_example_test.sh
sh drivers/em3071x/tests/als_lux_test.sh
sh drivers/em3071x/tests/resume_test.sh
make -C /usr/src/linux-headers-6.1-rockchip \
    M="$PWD/drivers/em3071x" ARCH=arm64 \
    CROSS_COMPILE=aarch64-linux-gnu- modules
```

Omit `CROSS_COMPILE` when building on the panel. The shell tests need no
hardware.

`tests/unbind_lifetime.c` checks independent activation and that open handles
return `ENODEV` after unbinding. It **changes live sensor state and unbinds the
driver**, runs only with `--unbind-3-0024` and does not rebind anything:

```sh
cc -std=c11 -O2 -Wall -Wextra -Werror \
    -o /tmp/em3071x-unbind-lifetime \
    drivers/em3071x/tests/unbind_lifetime.c
```

## Debian systemd integration

`deploy/em3071x-combined.service` runs `deploy/switch.sh`, which checks the
device-tree node, the original binding, the disabled ALS state and the module's
vermagic before it switches drivers, and verifies all endpoints afterwards.
Stopping the unit or a failed start restores `gsensor_em3071x`. The original
driver is never removed or overwritten.

Installed files:

* `/etc/systemd/system/em3071x-combined.service`
* `/usr/local/lib/em3071x-combined/switch.sh`
* `/usr/local/lib/em3071x-combined/em3071x_combined.ko`

A kernel update requires a rebuild. Update the script and module together.
This also applies when upgrading from a version that provided the removed
module parameters: the old script expects parameters the new module lacks.

To return to the original driver:

```sh
sudo systemctl disable --now em3071x-combined.service
readlink /sys/bus/i2c/devices/3-0024/driver     # must end in gsensor_em3071x
```

If the module is busy, close the program holding the misc device, then:

```sh
sudo /usr/local/lib/em3071x-combined/switch.sh restore
sudo systemctl reset-failed em3071x-combined.service
```

A reboot after disabling the unit is the fallback. If `input-event-daemon` uses
the sensor, restart it afterwards, but first make sure that no power-key action
is pending: its startup can otherwise suspend the system.

After loading the module manually, restore with:

```sh
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/em3071x_combined/unbind
sudo rmmod em3071x_combined
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/gsensor_em3071x/bind
```

## Test status and limitations

Tested on Debian 12, kernel 6.1.141:

* Independent activation, plausible light and proximity changes, unbinding with
  open handles, and startup through systemd after a reboot.
* One hour of continuous reading with a free field, without read errors.
* Full suspend and RTC wakeup: both sensors stayed enabled and delivered values
  afterwards. A change in the reading after wakeup was not tested.

The soak and suspend runs used the earlier settings (thresholds 24/216,
offset 5).

Not tested: Android HAL/SensorService, lux accuracy against a reference, injected read errors,
concurrent stress, wakeup by the sensor.

Known warnings:

* Rebinding `gsensor_em3071x` logs `-EEXIST` (`cannot create duplicate
  filename`, `lsensor_class`).
* Resume from suspend logs a `naneng-combphy` timeout and xHCI errors, also
  with the original driver.
* The kernel was built with GCC 10.3.1 and the module with GCC 12.2.
