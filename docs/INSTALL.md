# Installing

You need a PC with Linux, a USB-C data cable and Rockchip's `upgrade_tool` (`tools/upgrade_tool` in
Rockchip's [rkbin](https://github.com/rockchip-linux/rkbin) repository). `rkdeveloptool` can't flash an
`update.img`.

## 1. Turn on adb in the stock firmware

Qingping's firmware has a hidden developer menu with root adb:

1. Open *Settings → About*.
2. Keep tapping the **Device Name** line (Qingping Air Monitor) at the top until **Developer Options**
   opens.
3. Turn on **Enable Wifi Debug Mode** at the bottom (adb over Wi-Fi, port 5555), or **Adbd Debugging**
   for adb over the USB-C cable.
4. Connect from the PC. Over Wi-Fi: `adb connect <monitor-ip>:5555`, then `adb shell` should give a
   root prompt.

A short video of these steps is in
[Qingping Air Monitor 2: A Deeper Dive](https://robolegion.com/qingping-air-monitor-2-a-deeper-dive/#gaining-root-access).

## 2. Back up the stock firmware

Before the first install, save the whole eMMC. Stream it to the PC instead of writing to the monitor's
own storage:

    adb exec-out 'dd if=/dev/mmcblk2 bs=4M 2>/dev/null' > qingping-cgs2-full.img

Keep this file: it is the only way back to Qingping's firmware.

## 3. Enter flashing mode

- **From the stock firmware** (it answers adb on Wi-Fi port 5555): its `reboot` ignores the
  argument, so ask the kernel directly, after a sync:

      adb shell "sync; perl -e 'syscall(142, 0xfee1dead, 672274793, 0xa1b2c3d4, q{loader})'"

- **From this firmware:** press the top button as soon as the logo appears at power-on
  ("Entering Loader mode"), or *Settings → System → Developer → Restart into USB flashing mode*.

The monitor then shows up on USB as a Rockchip device (`2207:330d`).

## 4. Flash

    sudo upgrade_tool uf qpam-update-<version>.img

The monitor restarts into Debian. On the first boot the data partition is grown to fill the eMMC.

## 5. Set up

- Wi-Fi: *Settings → Connections → Wi-Fi*.
- Home Assistant: *Settings → Connections → MQTT* (broker address, user, password, room).
