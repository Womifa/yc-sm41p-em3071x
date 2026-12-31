# yc-sm41p-em3071x

Combined EM3071X ambient light and proximity driver for the YC-SM41P, a 4"
PoE smart control panel based on the RK3566, running Debian.

* [Installationsanleitung (German)](./INSTALL.md)
* [Driver documentation and measurements](./drivers/em3071x/README.md)

## Credits and sources

### Contributions

- [Mark Godwin](https://github.com/MarkGodwin) authored
  [yc-sm41p-tools](https://github.com/MarkGodwin/yc-sm41p-tools), the YC-SM41P
  proximity work that was the starting point for this investigation.
- [Womifa](https://github.com/Womifa) provided the RK3566 hardware and initial
  system information, directed and authorized the experimental work, and
  performed the physical sensor-condition changes during the measurements.
- GitHub Copilot, an AI assistant working under Womifa's direction, investigated
  the RK3566 driver architecture, implemented the experimental combined
  EM3071X driver, built and instrumented its hardware tests, and documented the
  results and agent workflow. The related commits identify Womifa and Copilot
  as author and co-author respectively.

The combined driver and its tests are not part of Mark Godwin's implementation,
and this repository does not contain his files. See the
[driver README](./drivers/em3071x/README.md) for the measurement results,
limitations, and rollback instructions.

### External and project references

- Rockchip's kernel references: the
  [EM3071X light driver](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/input/sensors/lsensor/ls_em3071x.c)
  and [proximity driver](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/input/sensors/psensor/ps_em3071x.c)
  identify Wang Jie and Rockchip as their original author and copyright
  holder; their register definitions informed the investigation. The
  [Rockchip sensor framework](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/input/sensors/sensor-dev.c)
  was consulted for sensor registration and interface behavior. These
  references do not establish that the running `gsensor_em3071x` is built from
  the same source.
- The original [legacy proximity driver](https://github.com/MarkGodwin/yc-sm41p-tools/blob/0bfee68/proximity_sensor/src/ps_em3071x/kernel/drivers/input/sensors/psensor/ps_em3071x.c),
  [device-tree overlay](https://github.com/MarkGodwin/yc-sm41p-tools/blob/0bfee68/proximity_sensor/src/dtbo/dt.0.dts), and
  [Android HAL sources](https://github.com/MarkGodwin/yc-sm41p-tools/tree/0bfee68/proximity_sensor/src/android/hardware/rockchip/sensor/st)
  informed the combined driver's configuration and interface investigation.
  The original proximity README also cites the T-Firefly Android 11 build
  instructions and [AOSP OverlayFS guidance](https://android.googlesource.com/platform/system/core/+/master/fs_mgr/README.overlayfs.md).
- The [Linux I2C core](https://github.com/rockchip-linux/kernel/blob/develop-6.1/drivers/i2c/i2c-core-base.c)
  was consulted for duplicate-address handling.
- Womifa supplied EM30713 (2013-03-18), EM30718 (version 1.0,
  2014-07-08), and EM30719 (version 1.0, 2014-10-08) datasheets for
  the RK3566 sensor investigation. They remain local in `Datasheets/` and
  are excluded from Git; they are not distributed with this repository.
  Their applicability to the particular installed chip remains unconfirmed.

The RK3566 experiment also used observations from the connected device.
Android HAL behavior was not tested on that device. Original source-file
copyright and license notices remain applicable; see also the repository
[license](./LICENSE).
