# Make it your own

The monitor's screen is a web page, and everything behind it is one small program. Both are in this
repository, and the firmware can run your changed copies of them:

| Folder | What it is | To change it |
|---|---|---|
| [`ui/`](../ui) | The interface: HTML, CSS and JavaScript, no build step | a text editor |
| [`backend/`](../backend) | `airsvc`, the local back end: sensors, settings, Wi-Fi, Bluetooth, Home Assistant, phone, updates | C, built with Docker |

## Two ways to change things

- **Packages, services and small edits:** turn on *Settings → System → Developer → Keep system
  changes* and edit the system directly. A firmware update sets these changes aside.
- **Your own interface or back end:** put it in `/data/custom` and name it in `custom.conf`. It
  stays through updates.

| | Edit the system directly | Your copy in `/data/custom` |
|---|---|---|
| Survives a restart | with *Keep system changes* on | always |
| Survives a firmware update | no, moved to `/data/root/old` | yes |
| Gets the new interface from an update | yes | no, you stay on your copy |
| Top button pressed 5 times | restarts without all your system changes | back to the built-in interface |

You can use both at once. Details of the first way are under
[Keeping changes to the system](#keeping-changes-to-the-system).

## Your own interface or back end

You choose where each part runs from in one file on the monitor, `/data/custom/custom.conf`.
Without it, both come from the firmware itself:

```sh
# /data/custom/custom.conf: delete a line (or the file) to use the built-in one
UI=/data/custom/ui            # a complete interface folder (built-in: /opt/qpam/web)
BACKEND=/data/custom/airsvc   # your build of the back end (built-in: /opt/qpam/airsvc)
PERSIST=1                     # keep changes to the system across restarts (see below)
```

Each part is independent: your own interface on the built-in back end, or the other way round.
Everything for a part comes from your path; nothing is mixed with the built-in files. `/data`
survives restarts and firmware updates, so your copies stay until you remove them.

On the monitor, `qpam-custom` does the rest:

| Command | What it does |
|---|---|
| `qpam-custom status` | what runs from where, and why if your copy was skipped |
| `qpam-custom apply` | restart the back end and the interface to pick up your changes |
| `qpam-custom off` | back to the built-in ones (keeps your file as `custom.conf.off`) |
| `qpam-custom on` | use your file again |
| `qpam-custom reset-root` | throw away the kept system changes at the next start |

*Settings → System → Developer → Your own interface* shows the same status, with *Back to
built-in* and *Use mine again*.

## Getting onto the monitor

Turn on one of these in *Settings → System → Developer*:

- **SSH:** add your public keys with *Add keys from GitHub*, then `ssh root@<monitor IP>`.
- **Wi-Fi debugging:** `adb connect <monitor IP>:5555`, then `adb shell`. It gives anyone on your
  network a root shell, so turn it off when you are done.

## Changing the interface

1. Start from a complete copy. Either copy the built-in interface on the monitor:

   ```sh
   mkdir -p /data/custom && cp -a /opt/qpam/web /data/custom/ui
   ```

   or copy this repository's `ui/` folder, from the tag that matches your firmware version
   (*Settings → System → About*):

   ```sh
   ssh root@<monitor IP> mkdir -p /data/custom
   scp -O -r ui root@<monitor IP>:/data/custom/ui      # or: adb push ui /data/custom/ui
   ```

2. Point the firmware at it and restart:

   ```sh
   echo 'UI=/data/custom/ui' >> /data/custom/custom.conf
   qpam-custom apply
   ```

3. Edit, copy the changed files over, and run `qpam-custom apply` again.

How the interface is built:

- `index.html` loads the styles and scripts. `app.js` builds the header, the air page and the
  swipeable pages, and `settings.js`, `weather.js` and `phone.js` add their pages. `fonts/` holds
  the icon font.
- Everything is laid out for the 720×720 screen. To keep swipes at 50–60 fps on this GPU, the
  pages avoid giving elements their own layers: few positioned elements, no `opacity` on
  elements that don't animate (use `rgba` colours), and `overflow: hidden` only where text can be
  too long. Expect slower swipes if you add many of these.
- Data comes from the back end at the same address, `http://127.0.0.1:8090/api/...` (see below).
- If your folder has no `index.html`, the built-in interface is used and `qpam-custom status`
  says why.

## Changing the back end

```sh
cd backend
./build.sh                       # Docker: Debian 13 with an aarch64 cross compiler
ssh root@<monitor IP> mkdir -p /data/custom
scp -O airsvc root@<monitor IP>:/data/custom/airsvc
```

Then, on the monitor:

```sh
echo 'BACKEND=/data/custom/airsvc' >> /data/custom/custom.conf
qpam-custom apply
journalctl -u qpam-air -f        # its output
```

A back end that stops within 30 s of starting is not tried again until the next restart (or
the next `qpam-custom apply`), and the built-in one runs instead.

Without Docker, on Debian 13: `dpkg --add-architecture arm64`, `apt install make
gcc-aarch64-linux-gnu libc6-dev:arm64 libsqlite3-dev:arm64`, then `make`.

## Keeping changes to the system

The system itself is a read-only image with a writable layer on top. By default that layer is in
RAM: you can `apt install` a package or edit a file in `/etc`, and it works right away, but the
next restart undoes it. That keeps the monitor exactly as released, whatever you try.

To keep your changes, switch on *Settings → System → Developer → Keep system changes*, or run:

```sh
qpam-custom persist on    # or off; the same as PERSIST=1 in custom.conf
reboot
```

The layer then lives in `/data/root`, and everything you change in the system is kept. A shell
over SSH or adb says when it opens which mode is running. Some things to know:

- **It belongs to one firmware version.** After an update, the monitor starts with the new version's
  plain system: packages you installed, edits in `/etc` and your own services are not in it, because
  old files on top of a new system can break it. They aren't deleted but moved to `/data/root/old`
  (only the latest set), to copy back what you still need. New changes are then kept again, and if
  the update rolls back, the old ones return by themselves. Keep your own files, and a script that repeats your
  setup, in `/data` (outside `/data/root`), which updates never touch.
- **Don't edit `/data/root` directly** while it is in use: change the files through `/` as usual.
- **It can't lock you out.** A start counts as healthy once the interface has been up for 90 s.
  If the interface isn't up after 5 minutes, the monitor restarts, and after two such starts in a
  row it turns `PERSIST` off by itself and starts with the plain image (`qpam-custom status` says
  why). Five presses of the top button turn it off as well, and restart. The recovery boot never
  uses the kept changes. Turned off, the changes are still there: undo the bad one in
  `/data/root/upper`, or run `qpam-custom reset-root`, then switch it on again.
- `/tmp` and `/run` are still in RAM, and the system log too.

## After a firmware update

Your copies don't change when the firmware updates. The built-in back end may get new
endpoints that an older copy of the interface doesn't use, which is harmless. When an update
changes or removes an endpoint, its release notes say so. To pick up the new built-in interface,
copy it again (or merge your changes into the repository's `ui/` at the new tag).

## Getting back

Any of these returns to the built-in interface and back end:

- *Settings → System → Developer → Back to built-in*, or `qpam-custom off`.
- Press the **top button 5 times quickly**: for when your interface no longer responds to touch.
  With `PERSIST=1`, the monitor also restarts, without the kept system changes.
- *Settings → System → Reset → Erase settings and data* also erases `/data/custom`.

## The local API

All `GET`, answering JSON. The source of each part lists the parameters in its header comment.

| Endpoints | What they do | Source |
|---|---|---|
| `/api/now` | latest readings and status (battery, Wi-Fi, screen, alerts); the UI polls it every 2 s | `airsvc.c` |
| `/api/wait?ev=N` | held open until something happens that must show at once (charger, top button) | `airsvc.c` |
| `/api/meta` | sensor names, units and level bands | `airsvc.c` |
| `/api/history?s=N&d=0\|1` | 24-hour or 30-day history of one reading | `airsvc.c` |
| `/api/brightness`, `/api/screen`, `/api/ui/home`, `/api/ui/saver` | backlight, screen on/off, back to the air page, screen saver state | `airsvc.c` |
| `/api/settings`, `/api/settings/set?k=&v=` | all settings, and changing one | `settings.inc.c` |
| `/api/timezones`, `/api/sound/test`, `/api/co2/frc?ppm=` | time zones, test chime, CO₂ calibration | `settings.inc.c` |
| `/api/system?do=restart\|recovery\|loader\|reset` | restart, recovery menu, USB flashing mode, erase data | `settings.inc.c` |
| `/api/factory/…`, `/api/recovery/…` | factory reset and the recovery menu's actions | `settings.inc.c` |
| `/api/bt/…` | Bluetooth power, scan, pair, forget, and the state of the Bluetooth proxy | `settings.inc.c` |
| `/api/ssh/…` | SSH status and keys | `airsvc.c` |
| `/api/wifi/…` | Wi-Fi status, scan, connect, forget | `wifi.inc.c` |
| `/api/ha/…` | Home Assistant sign-in and its sensors (outdoor, pressure) | `ha.inc.c` |
| `/api/mqtt/publish` | send the readings to MQTT now | `mqtt.inc.c` |
| `/api/weather…` | forecast, place search, location from Home Assistant | `weather.inc.c` |
| `/api/phone/…` | SIP phone: state, dial, answer, hang up, mute, DTMF, recents, contacts | `phone.inc.c` |
| `/api/ota/…` | firmware update check, install and progress | `ota.inc.c` |
| `/api/about` | hardware and software details for the About page | `about.inc.c` |
| `/api/custom/…` | which interface and back end run, and switching them (`qpam-custom`) | `custom.inc.c` |

The back end listens on 127.0.0.1 only: other devices can't reach it. To use the monitor from
elsewhere, use Home Assistant over MQTT.
