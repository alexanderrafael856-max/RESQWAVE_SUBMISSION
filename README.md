# ResQWave

**Wi-Fi Sensing Rescue Rover**

## 1. What your project is and how to use it

ResQWave is an experimental search-and-rescue rover designed to explore technologies that could help first responders during fire emergencies.
The project combines robotics and Wi-Fi sensing in a mobile platform.

## 2. Why you made it

During fire emergencies, smoke, heat, and structural obstacles can make it difficult for rescuers to locate people and assess dangerous environments.
ResQWave explores alternative technologies that could provide additional information in these situations and help save more lives.

## Images of the project

3D render (Blender)

![ResQWave render](media/blender_render.png)

Closed (CAD)

![ResQWave assembly](media/ResQWave_armado.png)

Inside: motors, mounts and gears (CAD)

![ResQWave motors](media/ResQWave_motores.png)

Exploded view (CAD)

![ResQWave exploded view](media/ResQWave_explosion.png)

Electronics and wiring diagram (the KiCad file is in [`kicad`](kicad))

![ResQWave wiring diagram](media/wiring-diagram.png)

## How it works

1. **Mobile robotics.** The rover moves on two tracks. Each track has a 12 V geared motor and a DRV8871 driver. An Arduino Uno controls the two motors.
2. **Wi-Fi human detection.** The project investigates Wi-Fi Channel State Information (CSI) to see how a person moving changes the wireless signal. The goal is to explore whether this could help detect people when you cannot see them.

## How the drivetrain is held together

- **Motor to mount:** 2 M3x6 screws.
- **Mount to chassis:** M3x10 screws from outside, into heat-set inserts in the mount (3 on the left, 4 on the right).
- **Gears:** the holes are D-shaped, like the shafts, and M3 set screws lock them.
- **Drive wheels:** D-shaped hole and 2 M3x16 screws with nuts.
- **Drive shaft:** 8 mm steel, cut to 69 mm, with two flat sides. The other end of the shaft is held by the motor mount.

## How to build it

1. Print the plates in [`stl`](stl). The longest part is 248 mm, so everything fits on a Bambu Lab A1. Turn on supports for plate 3 (wheels).
2. Buy the parts in [`BOM.csv`](BOM.csv).
3. Put the heat-set inserts in the chassis, the motor mounts and the gears.
4. Fix the motors, shafts, gears and drive wheels, then the rollers and the tracks.
5. Do the wiring with the KiCad file.
6. Upload the code in [`Firmware/Motors`](Firmware/Motors) to the Arduino Uno.

The FreeCAD model is in [`cad`](cad) and the STEP files are in [`step`](step).

## Firmware

- [`Firmware/Motors`](Firmware/Motors): motor control for the Arduino Uno.
- [`Firmware/TX`](Firmware/TX) and [`Firmware/RX`](Firmware/RX): Wi-Fi CSI for the ESP32 boards.

## Current state

ResQWave is a prototype. The design is checked in CAD and the motor code compiles, but the rover is not built or tested yet.

## PCB

No custom PCB, we use ESP32 and Arduino Uno because we don't have time.

## Future idea

I would like to research if low-frequency sound can put out small flames. It is not part of this rover, and there are no parts for it.
