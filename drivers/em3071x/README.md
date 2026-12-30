# Experimental combined EM3071X driver

This out-of-tree driver is an experimental single-I2C-client replacement for
the Rockchip ALS driver. It keeps the existing `ls_em3071x` Device-Tree
compatible and provides the Rockchip HAL endpoints `/dev/lightsensor` and
`/dev/psensor`, plus input devices `lightsensor-level` and `proximity`.

Do not install the separate `ps_em3071x.ko` or add a second `@24` I2C node
while the ALS node already exists at bus 3, address 0x24. The I2C core rejects
duplicate client addresses. This driver is not installed by the init script
and is not validated for persistent deployment.

Build against the running device's headers:

```sh
make -C /usr/src/linux-headers-6.1-rockchip \
    M="$PWD/src/em3071x_combined" ARCH=arm64 \
    CROSS_COMPILE=aarch64-linux-gnu- modules
```

For a temporary hardware test, first record the active driver and input state.
Unbind `3-0024` from `gsensor_em3071x` only after the combined module has built
and its rollback command is ready. Load the combined module, verify both input
and misc devices, then unload it and rebind `3-0024` to `gsensor_em3071x` to
restore the original ALS driver. Do not add a boot-time `insmod` until the
hardware measurements and Android HAL behavior have both been validated.

## RK3566 test status

The module built against the device's 6.1.141 headers and was loaded only for
temporary tests. It created both input devices and both misc endpoints, and the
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
calibrated lux or distance, reliable thresholds, or Android HAL behavior.
Covering the sensor also affects proximity. Treat the driver as experimental;
do not install it persistently or enable it at boot.

The device was restored to `gsensor_em3071x`; `lightsensor-level` and
`/dev/lightsensor` were present afterward. Android HAL/SensorService testing
was not performed because the reachable system runs Debian, not Android.
Manual unbind/rebind also logged an `-EEXIST` sensor-class warning, although
the original ALS input and misc endpoints registered. This hot-rebind warning
was not investigated further.

To restore the original binding after a temporary test:

```sh
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/em3071x_combined/unbind
sudo rmmod em3071x_combined
echo 3-0024 | sudo tee /sys/bus/i2c/drivers/gsensor_em3071x/bind
```
