# Installationsanleitung: EM3071X-Kombitreiber (ALS + Näherung)

Der Treiber ersetzt auf dem YC-SM41P (RK3566) den reinen Lichtsensortreiber
`gsensor_em3071x` zur Laufzeit. Kernel, Device Tree und Originaltreiber
bleiben unverändert. Alle Befehle laufen auf dem Panel.

## Voraussetzungen

Getestet mit Debian 12, Kernel `6.1.141` (aarch64):

- Sensor `ls_em3071x` an I2C `3-0024`, gebunden an `gsensor_em3071x`
- Kernel-Header unter `/usr/src/linux-headers-6.1-rockchip`, passend zum
  laufenden Kernel
- `gcc`, `make`, `kmod`, `python3`; für die Registerprüfung zusätzlich
  `i2c-tools`

Vorab prüfen:

```sh
uname -r
readlink /sys/bus/i2c/devices/3-0024/driver     # endet auf gsensor_em3071x
tr -d '\0' < /sys/bus/i2c/devices/3-0024/of_node/compatible; echo   # ls_em3071x
```

Weicht etwas ab, nicht installieren. Kein `ps_em3071x`-Modul und keinen
zweiten I2C-Knoten an Adresse `0x24` verwenden.

## 1. Quellen auf das Panel kopieren

Zum Beispiel vom PC aus, im Stammverzeichnis des Repositorys:

```sh
scp -r drivers/em3071x linaro@<panel-ip>:~/
```

Die folgenden Schritte laufen in `~/em3071x`.

## 2. Testen und bauen

```sh
cd ~/em3071x
sh tests/init_sequence_test.sh
sh tests/ps_example_test.sh
sh tests/als_lux_test.sh
sh tests/resume_test.sh
make -C /usr/src/linux-headers-6.1-rockchip M="$PWD" ARCH=arm64 modules
/usr/sbin/modinfo -F vermagic em3071x_combined.ko
```

`vermagic` muss mit der Ausgabe von `uname -r` beginnen. Eine Warnung über
einen abweichenden Compiler trat auch beim getesteten Build (GCC 12.2) auf.

## 3. Installieren und aktivieren

Der Lichtsensor darf dabei von keinem Programm aktiviert sein.

```sh
sudo install -d /usr/local/lib/em3071x-combined
sudo install -m 0644 em3071x_combined.ko /usr/local/lib/em3071x-combined/
sudo install -m 0755 deploy/switch.sh /usr/local/lib/em3071x-combined/
sudo install -m 0644 deploy/em3071x-combined.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now em3071x-combined.service
```

Der Dienst prüft Kernel, Device Tree und Sensorzustand. Schlägt der Start
fehl, versucht er den Originaltreiber wiederherzustellen.

## 4. Prüfen

```sh
systemctl status em3071x-combined.service
readlink /sys/bus/i2c/devices/3-0024/driver     # endet auf em3071x_combined
ls -l /dev/lightsensor /dev/psensor
sudo journalctl -k | grep em3071x_combined
sudo i2ctransfer -f -y 3 w1@0x24 0x0f r1        # 0x00 = PS-Offset 0
```

Beim Ablösen des Originaltreibers oder beim Zurückschalten kann der Kernel
eine Warnung `sysfs: cannot create duplicate filename '/class/...'` des
Originaltreibers protokollieren. Das ist bekannt.

## Sensorwerte auslesen

Beide Sensoren starten deaktiviert. Ein Programm aktiviert sie per ioctl;
solange sie aktiv sind, liefern `als_raw` und `ps_raw` Rohwerte und `als_lux`
die Helligkeit in Lux. Deaktiviert melden sie `No data available`.

Der Lux-Wert ist die
[nominelle Datenblattkalibrierung](./drivers/em3071x/README.md#lux-value)
(247 Counts = 100 Lux) und wurde nicht mit einem Luxmeter am Panel geprüft.

Ein Dienst kann auf `als_raw` oder `als_lux` mit `poll()` und `POLLPRI` auf
erfolgreiche ALS-Abtastungen warten, statt laufend zu lesen. Vor dem Warten und
nach jeder Meldung muss er das Attribut ab Offset 0 lesen. Die Meldung beweist
keine neue Sensorwandlung; Details und Einschränkungen stehen in der
[Treiberdokumentation](./drivers/em3071x/README.md#als-sampling-notifications).

Der Näherungswert ist
[nicht monoton zum Abstand](./drivers/em3071x/README.md#ps-value-is-not-monotonic-in-distance):
Ein hoher Wert bedeutet „nah“, ein niedriger Wert beweist aber nicht, dass
nichts da ist. Sehr nahe, besonders dunkle Objekte können wie weit entfernte
erscheinen.

```sh
sudo python3 - <<'EOF'
import array, fcntl, os, time

base = "/sys/bus/i2c/devices/3-0024/"
sensors = [("/dev/lightsensor", 0x80086c01, 0x40086c02),
           ("/dev/psensor", 0x80087001, 0x40087002)]
opened = []
try:
    for path, get, enable in sensors:
        fd = os.open(path, os.O_RDONLY)
        old = array.array("i", [0])
        fcntl.ioctl(fd, get, old, True)
        opened.append((fd, enable, old[0]))
        fcntl.ioctl(fd, enable, array.array("i", [1]))
    time.sleep(0.5)
    while True:
        print("ALS", open(base + "als_raw").read().strip(),
              "Lux", open(base + "als_lux").read().strip(),
              "PS", open(base + "ps_raw").read().strip())
        time.sleep(0.5)
except KeyboardInterrupt:
    pass
finally:
    for fd, enable, old in opened:
        fcntl.ioctl(fd, enable, array.array("i", [old]))
        os.close(fd)
EOF
```

Laufen weitere Programme, die die Sensoren nutzen, kann das Zurücksetzen am
Ende deren Zustand beeinflussen.

Soll ein Dienst ohne root auf `/dev/psensor` zugreifen, braucht er eine
passende udev-Regel, zum Beispiel in
`/etc/udev/rules.d/70-em3071x.rules`:

```text
KERNEL=="psensor", GROUP="input", MODE="0660"
```

Ein solcher Dienst sollte in seiner Unit `Requires=` und `After=` auf
`em3071x-combined.service` setzen.

## Aktualisieren

Nach Änderungen am Treiber oder einem Kernel-Update neu bauen (Schritt 2),
dann:

```sh
sudo systemctl stop em3071x-combined.service    # stoppt auch abhängige Dienste
sudo install -m 0644 em3071x_combined.ko /usr/local/lib/em3071x-combined/
sudo install -m 0755 deploy/switch.sh /usr/local/lib/em3071x-combined/
sudo systemctl start em3071x-combined.service
```

Danach die abhängigen Dienste wieder starten.

## Deinstallieren

```sh
sudo systemctl disable --now em3071x-combined.service
readlink /sys/bus/i2c/devices/3-0024/driver     # endet auf gsensor_em3071x
```

Nur fortfahren, wenn der Originaltreiber wieder gebunden ist. Andernfalls
siehe die Wiederherstellung in der
[Treiberdokumentation](./drivers/em3071x/README.md#debian-systemd-integration).

```sh
sudo rm /etc/systemd/system/em3071x-combined.service
sudo rm -r /usr/local/lib/em3071x-combined
sudo systemctl daemon-reload
```

Liest `input-event-daemon` den Sensor mit, danach
`sudo systemctl restart input-event-daemon` ausführen; vorher sicherstellen,
dass keine Power-Key-Aktion ansteht.
