#!/bin/bash
set -euo pipefail

device=/sys/bus/i2c/devices/3-0024
original=/sys/bus/i2c/drivers/gsensor_em3071x
module=/usr/local/lib/em3071x-combined/em3071x_combined.ko
marker=/run/em3071x-combined/transition-started

fail() {
    echo "em3071x-combined: $*" >&2
    exit 1
}

driver_name() {
    if [ -L "$device/driver" ]; then
        basename "$(readlink "$device/driver")"
    else
        echo unbound
    fi
}

input_exists() {
    local path

    for path in "$device"/input/input*/name; do
        if [ -r "$path" ] && [ "$(cat "$path")" = "$1" ]; then
            return 0
        fi
    done
    return 1
}

start() {
    local compatible vermagic property parameter attempt parent

    [ -d "$device" ] || fail "I2C client 3-0024 is missing"
    [ "$(driver_name)" = gsensor_em3071x ] ||
        fail "expected original driver; found $(driver_name)"
    [ ! -d /sys/module/em3071x_combined ] ||
        fail "combined module is already loaded"
    [ ! -e /sys/class/misc/psensor ] || fail "psensor already exists"
    [ -c /dev/lightsensor ] || fail "original lightsensor device is missing"
    /usr/bin/python3 -c 'import array,fcntl,os,sys; fd=os.open("/dev/lightsensor",os.O_RDONLY); value=array.array("i",[0]); fcntl.ioctl(fd,0x80086c01,value,True); os.close(fd); sys.exit(value[0] != 0)' ||
        fail "original ALS is enabled or its state cannot be read"
    [ -r "$module" ] || fail "module is missing: $module"
    compatible=$(tr -d '\000' < "$device/of_node/compatible")
    [ "$compatible" = ls_em3071x ] || fail "unexpected device-tree compatible"
    vermagic=$(/usr/sbin/modinfo -F vermagic "$module") ||
        fail "cannot read module vermagic"
    [ "${vermagic%% *}" = "$(uname -r)" ] ||
        fail "module vermagic does not match running kernel"
    for property in ps_threshold_low ps_threshold_high ps_offset ps_power; do
        [ ! -e "$device/of_node/$property" ] ||
            fail "unexpected device-tree override: $property"
    done

    : > "$marker"
    printf '3-0024' > "$original/unbind"
    /usr/sbin/insmod "$module"
    [ "$(driver_name)" = em3071x_combined ] ||
        fail "combined driver did not bind"
    [ "$(cat /sys/module/em3071x_combined/parameters/datasheet_init)" = Y ] ||
        fail "datasheet initialization is not enabled"
    for parameter in datasheet_ps_example ps_example_led5; do
        [ "$(cat "/sys/module/em3071x_combined/parameters/$parameter")" = N ] ||
            fail "unexpected enabled parameter: $parameter"
    done

    parent=$(readlink -f "$device")
    for attempt in {1..50}; do
        if [ -c /dev/lightsensor ] && [ -c /dev/psensor ] &&
           [ -r "$device/als_raw" ] && [ -r "$device/ps_raw" ] &&
           [ -r "$device/als_lux" ] &&
           [ "$(readlink -f /sys/class/misc/lightsensor/device)" = "$parent" ] &&
           [ "$(readlink -f /sys/class/misc/psensor/device)" = "$parent" ] &&
           input_exists proximity; then
            echo "em3071x-combined: both sensor endpoints registered"
            return 0
        fi
        sleep 0.1
    done
    fail "combined sensor endpoints did not appear"
}

restore() {
    local current

    [ -e "$marker" ] || return 0
    current=$(driver_name)
    case "$current" in
        gsensor_em3071x|em3071x_combined|unbound) ;;
        *) fail "refusing to alter unexpected driver: $current" ;;
    esac

    if [ -d /sys/module/em3071x_combined ]; then
        /usr/sbin/rmmod em3071x_combined ||
            fail "failed to unload combined module"
    fi
    current=$(driver_name)
    if [ "$current" = unbound ]; then
        printf '3-0024' > "$original/bind" ||
            fail "failed to rebind original driver"
    fi
    [ "$(driver_name)" = gsensor_em3071x ] ||
        fail "original driver was not restored"
    rm -f -- "$marker"
    echo "em3071x-combined: original driver restored"
}

case "${1:-}" in
    start) start ;;
    restore) restore ;;
    *) fail "usage: $0 start|restore" ;;
esac
