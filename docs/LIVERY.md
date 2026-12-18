# Liveries (decals on the cars)

With the new renderer, pictures can be put on the cars' bodies: numbers, logos, stripes. A livery belongs to one car
model and goes on every car of that model in a race, yours included. Other models are left as they are.

## The editor (F4 in a race)

1. Put your pictures (PNG with transparency is best; JPG and BMP work) in the `livery` folder beside `gt4pc.exe`.
2. In a race, pause if you like, and press **F4**. The page opens at the left; the car nearest the camera is the one
   edited (in the chase view, yours). Its name comes from the game.
3. **Click the car** where the decal should go: it goes there, on the side you clicked (left, right, top, front or
   back). Hold the button and move to drag it.
4. **Mouse wheel**: size. **Shift + wheel**: turn it.
5. The rows (Up/Down to choose, Left/Right to change, Enter for the buttons): which decal, its picture, side,
   place, size, angle, opacity, and whether it is mirrored onto the other side. **Add a decal** makes another
   (a copy of the one picked), **Remove this decal** takes it off.
6. **F4** or **Esc** closes the page. Everything is saved as you go, as a text file in the `livery` folder.

The decal being edited has a yellow frame.

## The file

`livery/<car name>.txt`, which the editor writes and you can also edit by hand (it is read again when saved):

    car Ford Ka '01
    body 7900 6253 15566
    decal roundel7.png right 0.000 -0.350 0.500 0.0 1.00 mirror

- `body`: the size of the car's body in the game's own units, as the editor measured it. A livery goes on cars whose
  body is within 4 % of this. Leave the line out and the livery goes on every car that has none of its own.
- `decal picture side u v size angle opacity [mirror]`: `u`, `v` the picture's middle on that face, -1 to 1
  (sides: along the car from back to front, and up; top: across from left to right, and along; front and back:
  across and up); `size` its height in metres; `angle` in degrees.

Details: `src/host/livery.h`. `GT4_LIVERY=0` turns liveries off.

## Limits

- The new renderer only (not the older renderer's fallback).
- A decal is projected straight from one side of the car's box, so on strongly curved panels it stretches a little,
  and it does not go on windows or lights.
- Its brightness follows the paint under it; GT4's reflection goes over it.
- Two car models with bodies of nearly the same size share a livery.
- Not tried yet: replays, the garage and showroom, triple screens, VR, split screen.
