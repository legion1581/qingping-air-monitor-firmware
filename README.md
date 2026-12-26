# Custom firmware for the Qingping Air Monitor 2

![Custom firmware on the Qingping Air Monitor 2](docs/images/air-monitor-2.jpg)

<p align="center">
  <a href="https://github.com/legion1581/qingping-air-monitor-2-firmware/releases/latest"><img alt="Latest version" src="https://img.shields.io/github/v/release/legion1581/qingping-air-monitor-2-firmware?label=version&color=2580f5"></a>
  <a href="#custom-firmware-for-the-qingping-air-monitor-2"><img alt="Device: CGS2" src="https://img.shields.io/badge/device-CGS2-2580f5"></a>
  <a href="#custom-firmware-for-the-qingping-air-monitor-2"><img alt="SoC: PX30" src="https://img.shields.io/badge/SoC-Rockchip%20PX30-2580f5"></a>
  <a href="#custom-firmware-for-the-qingping-air-monitor-2"><img alt="Debian 13" src="https://img.shields.io/badge/Debian-13-A81D33?logo=debian&logoColor=white"></a>
  <a href="LICENSE"><img alt="MIT licence" src="https://img.shields.io/badge/licence-MIT-3da639"></a><br>
  <a href="#what-works"><img alt="Home Assistant" src="https://img.shields.io/badge/Home%20Assistant-18BCF2?logo=homeassistant&logoColor=white"></a>
  <a href="#what-works"><img alt="Apple HomeKit" src="https://img.shields.io/badge/Apple%20HomeKit-FF9500?logo=apple&logoColor=white"></a>
  <a href="#what-works"><img alt="MQTT" src="https://img.shields.io/badge/MQTT-660066?logo=mqtt&logoColor=white"></a>
  <a href="#what-works"><img alt="Bluetooth proxy" src="https://img.shields.io/badge/Bluetooth%20proxy-0082FC?logo=bluetooth&logoColor=white"></a>
  <a href="#what-works"><img alt="SIP phone" src="https://img.shields.io/badge/SIP%20phone-22B455"></a>
</p>

A custom firmware for the **Qingping Air Monitor 2** (CGS2), built on Debian 13 with a 6.1 kernel and a
web interface drawn by WPE WebKit on the Mali GPU, at 50–60 fps. It works without Qingping's cloud
and talks to Home Assistant (over MQTT) and Apple HomeKit. Updates arrive over Wi-Fi from this repository's releases.

How it was made, step by step: [the article series on RoboLegion](https://robolegion.com/tag/qingping/).

| | |
|---|---|
| Device | Qingping Air Monitor 2 (CGS2), 720×720 touch screen |
| SoC | Rockchip PX30 (RK3326), 4× Cortex-A35 @ 1.5 GHz, Mali-G31 |
| Memory | 512 MB RAM, 4 GB eMMC |
| Radio | Seekwave EA6621Q Wi-Fi + Bluetooth |
| System | Debian 13 (trixie), Linux 6.1, Cog / WPE WebKit |

> [!WARNING]
> Installing replaces Qingping's firmware and erases the monitor's data. Make a full backup first
> ([docs/INSTALL.md](docs/INSTALL.md)). Only for the **Air Monitor 2 (CGS2)**.

## What works

- **Sensors:** temperature, humidity, CO₂, PM2.5, PM10, eTVOC and noise, with history, level
  colours (China, US or European bands), offsets and CO₂ calibration. Temperature and screen
  brightness follow Qingping's own models (self-heating compensation, light sensor curve).
- **Interface:** the air page with the big tile and the ring of readings, swipe to Settings;
  five screen savers (flip clocks, analog clock, night, air glow); pixel shift against screen
  burn-in. The top button locks the screen: off, with touches ignored, until the next press.
- **Home Assistant (MQTT discovery):** all readings, plus a screen on/off switch, volume, a chime
  button and messages shown on the screen (with a chime, silent in a dark room if you like).
  New firmware shows up as an update in Home Assistant, with its release notes: press
  **Install** there and watch the progress.
- **Apple HomeKit:** the Home app on iPhone, iPad and Mac reads the monitor directly: temperature,
  humidity, CO₂, air quality (PM2.5, PM10, VOC), light and battery. Switch it on in *Settings →
  Connections → Apple HomeKit* and scan the QR code. The accessory is not certified by Apple, so the
  Home app asks you to confirm that once. Off by default.
- **Outdoor readings:** pick an outdoor temperature and humidity sensor from Home Assistant; the
  main tile shows them next to the indoor values, and their history pages split into Indoor and
  Outdoor charts.
- **Pressure:** pick a pressure sensor from Home Assistant to show in place of any tile but
  temperature and humidity, with its own history, level bands and an explanation page.
- **Wi-Fi and Bluetooth:** set up on the screen with an on-screen keyboard; the Wi-Fi and
  Bluetooth addresses come from the monitor's factory data, as on the stock firmware.
- **Bluetooth proxy:** switch it on in *Settings → Bluetooth* and Home Assistant hears the
  Bluetooth LE devices around the monitor and can connect to up to three at a time. Home Assistant
  finds it by itself, as an ESPHome device. It has no password, so it is off by default.
- **Phone (SIP):** a Phone page with Keypad, Recents and Contacts; incoming calls show the caller
  with Answer and Decline; six ringtones; echo cancelling, noise suppression and automatic gain.
- **Weather page:** a week forecast with day and night temperatures, sunrise and sunset, and rain
  or snow effects; the pages can cycle on their own with a choice of transitions.
- **Firmware updates:** *Settings → System → Software update*. The new kernel and system are
  written into the spare A/B partitions and checked; if the new system does not come up, the
  monitor goes back to the old one.
- **Recovery partition:** a separate system with a menu to start system A or B, install the latest
  version over Wi-Fi, reset to factory settings, read the boot log or enter USB flashing mode.
- **Recovery safety net:** press the top button when the logo appears at power-on to reach USB
  flashing (Loader) mode, whatever state the system is in.

<p align="center"><img src="docs/images/tour.gif" width="400" alt="Air page, tapping a reading, swiping to the weather with rain, page cycling in 3D, a message from Home Assistant, indoor and outdoor history, an incoming call, Settings, the Bluetooth proxy and screen savers"></p>

## Make it your own

The interface is a web page and the back end one small C program, and both are in this repository
under the MIT licence: [`ui/`](ui) and [`backend/`](backend). Put your own copy of either on the
monitor and name it in `/data/custom/custom.conf`; your copies survive updates, and five presses
of the top button bring back the built-in ones. See [docs/CUSTOMIZE.md](docs/CUSTOMIZE.md).

It is also a normal Debian underneath: with SSH or adb you can `apt install` packages, add services
and edit `/etc`. Set `PERSIST=1` in the same file to keep those changes across restarts.

## Install and update

- **First install** (from Qingping's firmware, or to recover): flash `qpam-update-<version>.img`
  over USB. See [docs/INSTALL.md](docs/INSTALL.md).
- **Updates:** *Settings → System → Software update*, with settings and history kept. Releases that
  change the partition table say so and need the USB image.

## Release assets

| File | Use |
|---|---|
| `qpam-update-<version>.img` | full image for USB (`upgrade_tool uf`), erases the data partition |
| `qpam-rootfs-<version>.sqfs` | the system image the monitor downloads by itself |
| `qpam-boot-<version>.img` | kernel and initramfs, downloaded with the system image |
| `qpam-ota.txt` | what the updater reads: versions, sizes, checksums, short notes |
| `SHA256SUMS` | checksums of the above |

## Licence

The code in [`ui/`](ui) and [`backend/`](backend) is under the [MIT licence](LICENSE), except
[`backend/common/third_party/sensirion_gas_index`](backend/common/third_party/sensirion_gas_index),
Sensirion's gas index algorithm (BSD 3-Clause),
[`backend/common/third_party/monocypher`](backend/common/third_party/monocypher), the Monocypher
crypto library (BSD 2-Clause or CC0), and [`ui/fonts`](ui/fonts), Google's Material Icons
(Apache 2.0). The release images also contain Debian, the Linux
kernel, WPE WebKit and other software under their own licences.
