# Motor control (Arduino Uno)

`resqwave_uno/resqwave_uno.ino` drives the two tracks with an Arduino Uno and two DRV8871 drivers.
It compiles, but it is **not tested on the real rover yet**.

## Upload

1. Open `resqwave_uno.ino` in the Arduino IDE.
2. Choose **Arduino Uno** and the COM port, then click **Upload**.
3. Open the Serial Monitor: **115200 baud**, line ending **Newline**.

## Wiring

| Uno | Goes to |
|---|---|
| D9 / D10 | left DRV8871 IN1 / IN2 |
| D5 / D6 | right DRV8871 IN1 / IN2 |
| D2 / D4 | left encoder A / B |
| D3 / D7 | right encoder A / B |
| D8 | E-stop NO contact (other side to GND) |
| 5V / GND | encoders, and GND of both drivers |
| VIN | +12 V after the E-stop |

## Commands

| Command | What it does |
|---|---|
| `ARM` | lets the motors move |
| `STOP` | stops and disarms |
| `F 50 1000` | forward at 50 % for 1000 ms (`B`, `L`, `R` work the same) |
| `S` | status: speed, encoders, E-stop |

## Safety

- It starts disarmed, and every move stops alone after 3 s maximum.
- It disarms if a motor is blocked or the E-stop is pressed.

## First tests

1. Only USB connected: `ARM`, then `F 50 1000`. It must answer `DISARMED (STALL_LEFT)`, because no encoder turns.
2. Encoders connected: send `Z`, turn one motor shaft 10 turns by hand, send `S`. It must be about 9900 counts.
3. Tracks in the air: `ARM`, then `F 30 1000`. If one track goes backwards, change `INVERT_LEFT` or `INVERT_RIGHT`.
