# The cockpit view

Change view (Select / Back / V) goes: chase, bonnet, **cockpit**, bumper. The eye is where the car's driver has theirs,
in every car, left- or right-hand drive. `GT4_COCKPIT=0` (environment) leaves GT4's own three.

## Where the eye is

One car is set by hand (the Caterham: 8 cm lower, its roll cage crossed the road). Otherwise GT4 knows, for each car, where its seat is (to sit the driver's figure in it:
`CarGeometry`). The eye is 0.62 m over the hip point and 0.10 m behind it, looking level ahead. That camera goes into
an empty place (21) of the car's own table of cameras as the view is chosen (`src/game/runtime/cockpit.c`), so GT4's
camera code, the high frame rate's in-between pictures, triple screens, the look stick and VR take it as they do the
bonnet view. It has no shake or lean of its own, which in VR would be felt.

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
| `cockpit_car_<name>` | | one car's own, the five numbers in that order |

In VR the tilt and the field of view are the headset's. On triple screens the field of view is the screens' where their page
(F7) sets it. The race's view is moved as each picture is drawn (`src/hal/cockpit_seat.cpp`), GT4's own camera stays put.

### Where triple screens stand

With the screens' real sizes and distance set (F7, "Screens"), the cockpit is drawn at true scale. "Screens stand at" on the
seat's page (`cockpit_screens`) picks where in the car that puts them, the seat moved for the screens' distance (`triple_dist`):

- **Own seat** (`seat`): the driver's own place; the screens are wherever their distance has them.
- **Wheel** (`wheel`): 8 cm past the car's steering wheel (GT4's data say where that is). Little changes at 55 to 65 cm.
- **Windscreen** (`windscreen`): at the foot of the windscreen, so that they are the car's windows and the blank dashboard is
  behind you. The renderer measures it once a car (`FindWindscreen`): the glass straight ahead of the driver's eye, followed
  down to the dashboard. The eye stays 30 cm from it. A car with no glass at eye level (the Caterham, the Formula car)
  keeps its own seat.

The page's own forward / back comes on top.

## What is drawn differently (`InsideCar`, gs_renderer.cpp)

The car the eye is in is known by its shapes' own matrices: the eye, taken back into the car's space, lies in it.

- **The driver.** A closed car's driver is a flat dark figure, an open one's head or helmet a piece of its
  own, left out wherever the eye is (leaning back in VR). What else is small and at the eye is left out too. An open car's
  arms and hands on the wheel stay.
- **The windows.** Their frames, the mirrors and some steering wheels are cut out of small pictures (64 to 256 points
  across) whose points are either solid or clear, so from the seat they had steps as large as a finger. The picture is
  read a little out of focus and cut where it is half solid: a smooth edge. Frames drawn with tinted glass are
  blended, and are softened only; the tint, there against looking in, is a quarter as
  strong from inside.
- **The cabin.** Black, as GT4 draws it. `GT4_CABIN_LIGHT=1` gives what has no colour of its own a little daylight by the
  way it faces, less at night; on a plain dashboard that shows as a grey block, so it is off.

`GT4_INSIDE_PLAIN=1` draws it as GT4 does; `GT4_INSIDE_LOG=1` logs the shapes; `GT4_MOUNT=21` starts a race in it.

## Limits

- GT4 has no real interiors: the dashboard is a plain black surface without dials, and most mirrors do not show what is
  behind. A few cars (the Mitsubishi i concept) have a very coarse steering wheel picture.
- The mirrors' and wheel's pictures keep their own low resolution; only their outlines are smoothed.
- VR was tried with made-up head poses, not with a headset on.
- Tried: one picture of every car (722) at Deep Forest, about 40 again after the last changes, a night course and triple
  screens. Not seen: the two 1886 three-wheelers, whose rolling start took too long to hand over the car.
