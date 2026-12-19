# The cockpit view

Change view (Select / Back / V) goes: chase, bonnet, **cockpit**, bumper. The eye is where the car's driver has theirs,
in every car, left- or right-hand drive. `GT4_COCKPIT=0` (environment) leaves GT4's own three.

## Where the eye is

GT4 knows, for each car, where its seat is (to sit the driver's figure in it:
`CarGeometry`). The eye is 0.62 m over the hip point and 0.10 m behind it, looking level ahead. That camera goes into
an empty place (21) of the car's own table of cameras as the view is chosen (`src/game/runtime/cockpit.c`), so GT4's
camera code, the high frame rate's in-between pictures, triple screens, the look stick and VR take it as they do the
bonnet view. It has no shake or lean of its own, which in VR would be felt.

### The table

From some seats the road lay behind the dashboard, from others behind the roof's edge or a roll cage: `cockpit_cars.inl` has
how much higher or lower the eye goes in those (170 kinds of seat, -8 to +10 cm), and where every car's windscreen is (below).
`tools/cockpit_table.py` makes it from a picture and a log of each car; its head says how. A car is known by where its seat
and steering wheel are, so those with the same cabin share a line.

GT4 Spec II has such a view as well. Only its idea is used: none of its code, data or camera positions is here.

## Moving the seat

In the cockpit view, pause the race and press Tab / View (Select): the seat's page opens (in the other views that opens the
chase camera's). Height, forward / back, left / right, tilt and field of view, seen at once; kept in `gt4.ini` when the page
shuts. All count from the car's own seat, so one setting fits every car; "This car" adds to it for the car being driven.

| `gt4.ini` | Range | |
|---|---|---|
| `cockpit_height`, `cockpit_forward`, `cockpit_right` | -0.3 to 0.3, -0.25 to 0.4, -0.3 to 0.3 | metres |
| `cockpit_tilt` | -20 to 20 | degrees, up + |
| `cockpit_fov` | -30 to 30 | degrees wider |
| `cockpit_screens` | `seat`, `wheel`, `windscreen` | triple screens, below |
| `cockpit_dash` | `full`, `dials`, `wheel`, `off` | the wheel and dials, below |
| `cockpit_car_<name>` | | one car's own, the five numbers in that order |

In VR the tilt and the field of view are the headset's. On triple screens the field of view is the screens' where their page
(F7) sets it. The race's view is moved as each picture is drawn (`src/hal/cockpit_seat.cpp`), GT4's own camera stays put.

### Where triple screens stand

With the screens' real sizes and distance set (F7, "Screens"), the cockpit is drawn at true scale. "Screens stand at" on the
seat's page (`cockpit_screens`) picks where in the car that puts them, the seat moved for the screens' distance (`triple_dist`):

- **Own seat** (`seat`): the driver's own place; the screens are wherever their distance has them.
- **Wheel** (`wheel`): 8 cm past the car's steering wheel (GT4's data say where that is). Little changes at 55 to 65 cm.
- **Windscreen** (`windscreen`): at the foot of the windscreen, so that they are the car's windows and the dashboard is
  behind you. Where it is comes from the table; for a car that is not in it the renderer measures it as the race starts
  (`FindWindscreen`): the glass straight ahead of the driver's eye, followed down to the dashboard. The eye stays 30 cm from
  it. With no glass at eye level (the Caterham, the Formula car) the screens go 25 cm past the steering wheel.

The page's own forward / back comes on top.

## The wheel and the dials

GT4's closed cars are a blank shell inside. `src/host/cockpit_dash.cpp` gives them a steering wheel and, behind it, a rev
counter, a speedometer and the gear, all live. The wheel's place, size and tilt are GT4's own data for the car
(`CarGeometry`, what the open cars' drivers hold on to); the dials go to the revs, the red line and the speed the race's own
panel uses for the car (`func_0036CDF8`), in mph or km/h as the game is set. Open cars keep the dashboard, wheel and driver
they have. `renderer/dash.inl` puts the parts among the picture's shapes as native shapes of their own, with the car's
matrix, so triple screens, VR and MSAA need nothing more; their depths are put before the car's own shell, which would hide
them. With them the cabin gets a little light, a fifth of what `GT4_CABIN_LIGHT=1` gives.

"Wheel and dials" on the seat's page (`cockpit_dash`): both, the dials alone (with a real wheel before the screen), the wheel
alone, or none: then the cabin is black, as GT4 draws it.

## Your own wheel

For VR, where the wheel in your hands and its buttons are out of sight: a picture or a 3D model of it, in the cockpit where
the real one is. Put it in the folder `steering_wheels` beside `gt4pc.exe` (the page makes the folder and can open it):

| | |
|---|---|
| `.png`, `.jpg` | the wheel straight from the front, its hub in the picture's middle; a `.png` with the background cut out looks best |
| `.glb` | a binary glTF 2.0 model |
| `.obj` | with its `.mtl` and pictures beside it |

Then, in the cockpit view, pause, Tab / View (Select), "Steering wheel ...". The page:

| Row | `gt4.ini` | |
|---|---|---|
| Wheel | `cockpit_wheel` | a file of the folder, or `built-in` |
| Size | `cockpit_wheel_size` | metres across; 0: the model's or the car's own |
| Forward / back, height, left / right, tilt | `cockpit_wheel_forward`, `_height`, `_right`, `_tilt` | metres, degrees |
| Stands | `cockpit_wheel_place` | `car`: where each car has its wheel. `fixed` ("Same always"): the same place before your eyes in every car, as the real one is: 52 cm away and 27 cm down to begin with |
| Turns with | `cockpit_wheel_turns` | `wheel`: one to one with your wheel (its rotation as set on the Wheel page must be right); without one, or with `car`, as the car steers |
| In open cars | `cockpit_wheel_open_cars` | `true`: yours there too, in place of the car's wheel and its driver, whose hands would be on it |

**In VR:** pick "Same always", recentre the headset sitting as you drive, then move the wheel until your hand finds the real
rim where you see it.

A model is turned to face you by itself when it stands or lies (a wheel is flat: the way it is thinnest is the way it faces)
and turns about its own origin when that is near its middle. For one that comes out wrong, a text file of the same name
ending in `.ini` beside it (`mywheel.glb`, `mywheel.ini`):

```
diameter = 30
turn = 90 0 0
```

`diameter` in centimetres, `turn` in degrees about x, y and z. Models over 150,000 triangles are thinned out; pictures go up
to 2048 points a side. A file that cannot be used says so on the page, and why in `gt4.log`. `src/host/cockpit_wheel.cpp`.

## Convertibles

GT4 has an open body, with its whole interior and a driver, for 77 cars (`car/open/` beside `car/lod/`), and races them in it
with two cars on the track at most: the PS2 had no memory for more. `roofs_down` (gt4.ini; "Convertibles" among the
Enhancements) has them open in any field, opponents too (`func_003B5358`). The cockpit view then shows the car's own
dashboard. A few soft tops have a closed body only (the 1998 SLs, the Opel Speedster, the Eclipse Spyder) and stay closed.

## Looking back

L1 / C turns the view round, as in the bumper view, and likewise without the car: from the seat there would be little but
its own back to see. (GT4 does this for the bumper view's camera alone: `func_0037B580`.)

## What is drawn differently (`InsideCar`, gs_renderer.cpp)

The car the eye is in is known by its shapes' own matrices: the eye, taken back into the car's space, lies in it.

- **The driver.** A closed car's driver is a flat dark figure, an open one's head or helmet a piece of its
  own, left out wherever the eye is (leaning back in VR). What else is small and at the eye is left out too. An open car's
  arms and hands on the wheel stay.
- **The windows.** Their frames, the mirrors and some steering wheels are cut out of small pictures (64 to 256 points
  across) whose points are either solid or clear, so from the seat they had steps as large as a finger. The picture is
  read a little out of focus and cut where it is half solid, then evened out along the edge's own direction (a nearly level edge is steps
  ten points long): a smooth edge. Frames drawn with tinted glass are
  blended, and are softened only; the tint, there against looking in, is a quarter as
  strong from inside.
- **The cabin.** Black, as GT4 draws it. `GT4_CABIN_LIGHT=1` gives what has no colour of its own a little daylight by the
  way it faces, less at night; on a plain dashboard that shows as a grey block, so it is a fifth of that, and only with the
  wheel and dials. `=0` to `=1`: that much.

`GT4_INSIDE_PLAIN=1` draws it as GT4 does; `GT4_INSIDE_LOG=1` logs the shapes; `GT4_MOUNT=21` starts a race in it.

## Limits

- The wheel and dials are the same for every closed car but for their place, size and scales. Most mirrors do not show what is
  behind. A few cars (the Mitsubishi i concept) have a very coarse steering wheel picture.
- The mirrors' and wheel's pictures keep their own low resolution; only their outlines are smoothed.
- VR was tried with made-up head poses, not with a headset on.
- An open car's seat goes back 8 cm at most: further, the eye is inside its driver.
- Tried: one picture of every car (722) at Deep Forest; a few again at New York, on triple screens and in VR.
