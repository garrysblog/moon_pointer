# 🌙 Moon Pointer

A wall-mounted dial with a pointer that always shows where the moon is: above the horizon, below it, rising or setting.

An ESP32 gets the time from the internet, works out the moon's position on the board itself, and turns a 28BYJ-48 stepper motor so the pointer aims along the moon's direction as projected onto your wall. A hall-effect sensor gives the pointer a fixed zero position, and a push button handles re-homing and setup.

A blog post about this project is at [garrysblog.com](https://garrysblog.com/2026/12/15/esp32-moon-pointer-a-clock-hand-that-follows-the-moon/)

![Front view](images/MoonTrackFront2.jpg)

![Back view](images/MoonTrackBack4.jpg)

## Features

- **Points at the moon around the clock**, including when it's below the horizon (the pointer aims down, towards where it is under the ground)
- **On-device moon calculation**: a low-precision lunar theory accurate to about 0.1°, with no astronomy API needed
- **Time from the internet (NTP)**: after the first sync it keeps working through short Wi-Fi drop-outs, and it resyncs every hour
- **Browser setup page**: hold the button at power-up and the ESP32 creates its own Wi-Fi network. Use it to set your Wi-Fi details, location and wall direction, and to calibrate the pointer
- **Homes itself** on a hall-effect sensor at start-up, when you press the button, and once a day
- **Quiet and low power**: the motor is only switched on while it's moving, and it only moves when the pointer is off by more than 0.5°
- **Gear-slop compensation**: the pointer always makes its final approach clockwise
- **Status LED** using the ESP32's onboard LED

## How it works

A pointer on a wall turns in a vertical plane, so it can't aim straight at the moon. Instead it shows the moon's direction **projected onto the wall**:

| Pointer direction | Meaning |
|---|---|
| Up | The moon is high in the sky |
| Right / left | The moon is low, to your right / left as you face the dial |
| Down | The moon is below the horizon |

The firmware:

1. Gets UTC time over NTP.
2. Calculates the moon's azimuth (compass bearing) and altitude from your coordinates, including the correction for where you stand on Earth's surface.
3. Projects that direction onto the wall plane, using the compass bearing the dial faces.
4. Turns the pointer to that angle, measured clockwise from "up".

### Which walls work

**It works best on a wall facing roughly north or south (within about 45°).** There the moon's daily east-to-west movement runs across the dial, so the pointer makes one smooth turn per day: rising on one side, over the top, setting on the other side and round underneath.

On a wall facing east or west, the moon moves mostly straight towards and away from the wall, and a projection loses that movement. The pointer still shows the correct projection, but it rocks back and forth on one side of the dial instead of turning. The setup page warns you if you enter a bearing like this.

Any exact bearing is supported, so a wall that faces only roughly north or south is still shown correctly.

> When the moon rises or sets almost directly in front of or behind the wall, the pointer swings quickly between up and down over a few minutes. That's correct for a projection, not a bug.

## Parts list

| Qty | Part | Notes |
|---|---|---|
| 1 | ESP32 dev board ("ESP32 Dev Module", WROOM-32) | Any ESP32-WROOM DevKit. For WROVER boards, see [Pins](#pin-assignments) |
| 1 | 28BYJ-48 stepper motor, **5V version** | |
| 1 | ULN2003 driver board | The common board sold with the 28BYJ-48 |
| 1 | A3144 hall-effect sensor, bare 3-pin (or DRV5023 / DRV5032) | Non-latching, open-collector output |
| 1 | Small neodymium magnet | Mounted on the pointer hub or a disc on the shaft |
| 1 | Momentary push button (normally open) | |
| 1 | Electrolytic capacitor, 100–470 µF, 10V or higher | Across 5V/GND at the driver |
| 1 | Ceramic capacitor, 0.1 µF (optional) | Next to the electrolytic |
| 1 | 5V power supply, 1A or more | A good USB charger or a 5V adapter |
| – | Dial face, pointer, enclosure, wires | A light pointer is best, because the 28BYJ-48's shaft is small |

## Wiring

### Pin assignments

| ESP32 pin | Connects to | Notes |
|---|---|---|
| GPIO 16 | ULN2003 IN1 | |
| GPIO 17 | ULN2003 IN2 | |
| GPIO 18 | ULN2003 IN3 | |
| GPIO 19 | ULN2003 IN4 | |
| GPIO 32 | Hall sensor OUT | Uses the internal pull-up; LOW when the magnet is present |
| GPIO 33 | Push button, other side to GND | Uses the internal pull-up |
| GPIO 2 | Onboard LED | Status |
| 5V / VIN | 5V supply +, ULN2003 +, hall sensor VCC | |
| GND | Common ground for everything | |

> **WROVER boards:** GPIO 16/17 are used by the PSRAM on these. Use, for example, GPIO 25, 26, 27, 13 instead and change `MOTOR_PINS` at the top of the sketch.
>
> Avoid GPIO 0, 2, 12 and 15 for the motor, sensor or button: they affect how the ESP32 boots. (GPIO 2 is used only for the onboard LED.)

### Connections

```
5V supply +  ──┬── ESP32 5V/VIN
               ├── ULN2003 +
               ├── A3144 VCC (pin 1)
               └── Capacitor + (100–470 µF, at the ULN2003)

5V supply −  ──┬── ESP32 GND
               ├── ULN2003 −
               ├── A3144 GND (pin 2)
               ├── Capacitor −
               └── Button (one side)

ESP32 GPIO16 ── ULN2003 IN1        ESP32 GPIO32 ── A3144 OUT (pin 3)
ESP32 GPIO17 ── ULN2003 IN2        ESP32 GPIO33 ── Button (other side)
ESP32 GPIO18 ── ULN2003 IN3
ESP32 GPIO19 ── ULN2003 IN4        28BYJ-48 plug ── ULN2003 motor socket
```

A3144 pins, flat printed face towards you, legs down: **1 = VCC, 2 = GND, 3 = OUT**.

### Power and safety notes

- **Power the ULN2003 from 5V, not from the ESP32's 3.3V pin.** The motor draws roughly 150–250 mA while stepping, which would overload the board's 3.3V regulator.
- **Fit the capacitor.** Current spikes from the motor and from Wi-Fi transmitting can briefly pull the 5V rail down and reset the ESP32. You'd see `Brownout detector was triggered` in the serial monitor. A 100–470 µF capacitor at the driver, plus a decent supply, prevents this.
- **Leave the ULN2003's COM pin connected to +5V** (the boards have it wired already). That's what lets its built-in diodes absorb the voltage spikes from the motor coils.
- **Hall sensor voltage:** the A3144 is rated 4.5–24V, so power it from **5V**. Its output is open collector (it only ever pulls the line to ground), so the ESP32's pull-up keeps the signal at 3.3V and the pin never sees 5V.
- **Avoid hall sensor *modules* with an on-board pull-up resistor** when powering them from 5V. That resistor pulls the output to 5V, which can damage the ESP32. Remove the resistor, add a voltage divider, or use a bare sensor or a 3.3V-rated one (DRV5023, DRV5032).
- The A3144 responds to only **one pole** of the magnet (the south pole, facing the printed side). If homing fails, flip the magnet over.

## Software installation

1. Install the [Arduino IDE](https://www.arduino.cc/en/software).
2. Add the ESP32 boards: **File → Preferences → Additional boards manager URLs**:
   ```
   https://espressif.github.io/arduino-esp32/package_esp32_index.json
   ```
   then **Tools → Board → Boards Manager**, search **esp32** and install *esp32 by Espressif Systems*.
3. Open `moon_pointer/moon_pointer.ino`.
4. Select **Tools → Board → ESP32 Arduino → ESP32 Dev Module** and the right port.
5. Click **Upload**.

No extra libraries are needed: `WiFi`, `WebServer`, `DNSServer` and `Preferences` all come with the ESP32 core.

## First-time setup

### 1. Mount the hardware

- Fix the motor behind the dial, with its shaft coming through the centre.
- Put the magnet on the pointer hub (or a disc on the shaft), and the hall sensor where the magnet passes within a few millimetres.
- The magnet can be at any angle: calibration sets where "up" is.

### 2. Open the setup page

With no Wi-Fi saved, the ESP32 starts in setup mode by itself (LED solid on). Otherwise, **hold the button while powering on**.

1. On your phone, join the Wi-Fi network **`MoonPointer-Setup`** (it has no password).
2. The setup page should open by itself. If not, browse to **http://192.168.4.1**.

### 3. Calibrate the pointer

1. Press **Home**. The pointer turns until it finds the magnet.
2. Press **+10°**. The pointer should turn **clockwise**. If it turns anticlockwise, tick **Reverse motor direction** and press **Home** again.
3. Use the jog buttons (±10°, ±1°, ±0.2°) to turn the pointer until it points **straight up**. A spirit level or plumb line helps.
4. Press **Set as UP**. This is saved straight away.

### 4. Enter your settings

| Setting | How to fill it in |
|---|---|
| **Network / Password** | Your home Wi-Fi. Leave the password blank to keep the saved one. |
| **Coordinates** | In Google Maps, long-press your home and copy the pair shown, e.g. `-33.8688, 151.2093`. |
| **Dial faces** | The compass bearing **at your back** when you look at the dial (0 = N, 90 = E, 180 = S, 270 = W). Measure it from a map's satellite view (true north). A phone compass reads magnetic north and is affected by metal in walls. Best on a wall facing roughly north or south (see [Which walls work](#which-walls-work)). |
| **Reverse motor direction** | Set during calibration. |

Press **Save & restart**. The pointer homes itself, waits for the time, then turns to the moon.

> How accurate do the coordinates need to be? Not very: being 100 km out shifts the moon's direction by about 1°. The wall bearing matters more.

## Using it

### Button

| Action | Result |
|---|---|
| Short press | Re-home on the sensor, then go back to the moon |
| Hold for 5 seconds | Restart into setup mode |
| Hold while powering on | Start in setup mode |
| Press while in setup mode | Leave setup mode without saving |

### Status LED (onboard, GPIO 2)

| Pattern | Meaning |
|---|---|
| Solid on | Setup mode |
| Slow blink (½ s on, ½ s off) | Waiting for Wi-Fi or for the time |
| Fast blink (about 5 times a second) | Homing failed (magnet not found). Press the button to retry |
| Short flash every 3 s | Working normally; moon below the horizon |
| Off | Working normally; moon above the horizon |

### Serial monitor

At 115200 baud, the gadget prints a line every 30 seconds. Times are in UTC unless you change `LOG_TZ` (see [Configuration constants](#configuration-constants)):

```
2026-12-07 10:14:30  moon az 78.4 alt 12.9  pointer 283.1  (moved)
```

You can compare `az` (compass bearing) and `alt` (height above the horizon) with a sky app or [timeanddate.com](https://www.timeanddate.com/moon/) to check the setup.

## Configuration constants

These are near the top of `moon_pointer.ino`:

| Constant | Default | Purpose |
|---|---|---|
| `MOTOR_PINS` | `{16, 17, 18, 19}` | ULN2003 IN1–IN4 |
| `HALL_PIN` / `BUTTON_PIN` / `LED_PIN` | 32 / 33 / 2 | Inputs and status LED |
| `STEPS_PER_REV` | 4075.77 | Half-steps per output turn (true 28BYJ-48 gear ratio, not 4096) |
| `STEP_DELAY_MS` | 2 | Speed: about 500 half-steps/s. Raise it if the motor stalls |
| `MOVE_THRESHOLD_DEG` | 0.5 | Smallest correction worth moving for |
| `BACKLASH_OVERSHOOT_DEG` | 3.0 | Overshoot used so every final approach is clockwise |
| `UPDATE_INTERVAL_MS` | 30000 | How often the moon's position is recalculated |
| `REHOME_INTERVAL_MS` | 24 h | Automatic re-homing interval |
| `LONG_PRESS_MS` | 5000 | Button hold time to enter setup mode |
| `LOG_TZ` | `"UTC0"` | Time zone for serial-log timestamps only, as a POSIX TZ string, e.g. `"AEST-10AEDT,M10.1.0,M4.1.0/3"` for Sydney. Pointing always uses UTC |

## Troubleshooting

| Symptom | Likely cause / fix |
|---|---|
| LED blinks slowly for a long time | Wrong Wi-Fi details, or no internet. Hold the button for 5 s and re-enter them. |
| LED blinks fast after power-up | Magnet not detected. Check the sensor wiring and power (5V), the magnet's distance, and try flipping the magnet. |
| ESP32 resets when the motor moves | Supply too weak: add the capacitor and use a 1A+ 5V supply. |
| Motor buzzes but doesn't turn | Wiring order of IN1–IN4, or the motor is too slow to start: raise `STEP_DELAY_MS` to 3. |
| Pointer mirrored (moon on the wrong side) | Wrong "Dial faces" bearing (it's the direction **at your back**), or "Reverse motor direction" set wrongly. Recalibrate. |
| Pointer rocks back and forth instead of turning | The wall faces roughly east or west (see [Which walls work](#which-walls-work)), or the "Dial faces" bearing is wrong. |
| Pointer consistently a few degrees out | Recalibrate "Set as UP" with a level. Check the wall bearing against a map. |
| Setup page doesn't open by itself | Browse to `http://192.168.4.1` while joined to `MoonPointer-Setup`. Turn off mobile data if your phone keeps leaving the network. |

## Accuracy

- The moon calculation agrees with a reference ephemeris (PyEphem) to within about 0.1° (tested for Sydney, London and Panama, 2025–2029).
- One half-step of the motor turns the pointer about 0.09°.
- The biggest error sources are the 28BYJ-48's gear slop (reduced by approaching from one direction), how well the "up" calibration was done, and the wall bearing.

## Project structure

```
moon_pointer/
├── moon_pointer.ino   # firmware
├── README.md
└── LICENSE
```

## Credits

- The moon position algorithm is based on Paul Schlyter's [*How to compute planetary positions*](https://stjarnhimlen.se/comp/ppcomp.html).
- Code generated by Claude AI.
- Code tested by garrysblog.com

## License

MIT License

Copyright (c) 2026

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
