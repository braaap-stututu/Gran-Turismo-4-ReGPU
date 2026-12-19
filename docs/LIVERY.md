# Liveries (decals on the cars)

With the new renderer, pictures can be put on the cars' bodies: numbers, logos, stripes. A livery you make goes on
your own car only (or, if you tick it so, on every car of that model). Other cars are left as they are.

How your car is recognised:

- **In a race** (its replay too, and when the B-spec driver has the wheel): the game reports where every car is on the
  course each step; the renderer works out where each car it draws is, finds the step that fits them all, and takes the
  one at your car's place then: at any speed, in any camera view, on triple screens, while paused, the race start's
  fly-bys and a wet road's reflection included. Its livery is found by your car's name, as the race gives it.
- **In the menus** (Home, the garage, tuning, GT Auto, photo travel and the other screens of your own cars): the
  game's garage says which car you are driving; its livery goes on a car of about its size there. Not on a
  dealer's or the used car lot's cars, prizes, or the Arcade's car choice.

## The editor (F4 in a race)

1. Put your pictures (PNG with transparency is best; JPG and BMP work) in the `livery` folder beside `gt4pc.exe`.
2. In a race, pause if you like, and press **F4**. The page opens at the left; your car is the one edited. Its name
   comes from the game.
3. **Click the car** where the decal should go: it goes there, on the side you clicked (left, right, top, front or
   back). Hold the button and move to drag it.
4. **Mouse wheel**: size. **Shift + wheel**: turn it.
5. The rows, those of the tool in hand (Up/Down to choose, Left/Right to change, Enter for the buttons): on your car only or on all of this
   model, which decal, its picture, side,
   place, size, angle, opacity, and whether it is mirrored onto the other side. **Add a decal** makes another
   (a copy of the one picked), **Remove this decal** takes it off.
6. **F4** or **Esc** closes the page. Everything is saved as you go, as a text file in the `livery` folder.

The decal being edited has a yellow frame.

### Paint, glass, lights and trim

Decals and paint go on the car's paint only, unless you ask for more:

- A decal's **On glass too** and **On lights and trim too** rows (`glass`, `lights` in the file) let it go on the
  windows, and on lights, grilles, badges and black plastic. A sticker on glass is solid, not see-through.
- For painting, **Paint on** picks **Paint**, **Lights and trim** or **Glass**: strokes go on that kind of surface
  only, and each kind keeps its own paint.

**Badges** (the maker's emblem, model names, small chrome or black pieces) are left alone too: a decal's **On badges
too** row (`badges`) and the painting's **Paint over badges** row (`paint 1.00 badges` in the file) put them on them.

**GT4's own shading stays**: nothing goes on the black GT4 draws as shadow (the inside of a wheel arch, the dark behind a
grille), and on the paint the panel gaps, seams and slots drawn darker into its texture show through as they did. Black
that is paint (stripes, lettering, a black roof or bonnet, a two-tone car's lower half) is painted over: GT4's reflection
runs over it (its texture's alpha), and its drawn-in shadows are matte.

**A car's own stickers** (a racing car's numbers and sponsors) are painted over with the panel they are on. Those on a
window count as glass. A road car's few count as badges.

How the parts are told apart: GT4 draws its reflection layer over all of a panel, and over floors and cabins only
where they meet one. The car's main paint is the colour, and the way of being lit, of most of that whole surface. Other
parts are paint too when they are large, whatever is on them (stripes, a racing car's logos), or of another colour and
smooth (a roof, the other half of a two-tone car). Each part is judged by the piece of its texture it shows. Grey parts
much darker than the paint (plastic) and busy grey ones on a coloured car (chrome) are lights and trim. Glass is what the
game draws see-through, but for the body parts it draws with the windows: pillars, window surrounds and some roofs, told
by their smooth solid part, are paint. Stickers are see-through sheets that meet neither a window nor the reflection layer.
Known limits: matte parts stay (soft tops, vinyl and other matte roofs, plastic bumpers and sills), as do most sun strips
and a few pieces on single cars; one sticker sheet across both a panel and a window is painted on both. A badge is a piece of trim under 25 cm across that is not
of a lamp's warm colour. `GT4_LIVERY_CLASSES=1` tints each kind (paint green, lights and trim red, glass blue, badges
magenta, the reflection yellow), to check it on a car.

### Coloured headlights

Paint your headlights (Paint on: **Lights and trim**, on the front) and their light takes that colour: the glow GT4
draws on the lamps at night and the flares they throw, on your car only. The colour is the paint's on the front lights,
as strong as it is painted (a thin spray tints the light a little). GT4 does not light the road ahead with your
headlights, so there is no beam on it to colour.

### Gloss

Each decal has a **Gloss** row (`gloss=` in the file), and the paint one (**Paint gloss**, the number on the `paint`
line): from "as the paint" (GT4's reflection runs over it as over the paint) down to matte (no reflection on it), with
satin between.

### Metallic paint

The painting's **Finish** row goes from **solid** over **fine metallic** and **metallic** to **heavy flake**: each stroke
is put on in the finish chosen, so one car can have a metallic stripe on solid paint. **Give all the paint this finish**
changes what is painted already (on the kind of surface in **Paint on**). A decal has its own **Decal finish**
(`metallic=` in the file).

Metallic paint is bright where the surface looks at you or towards the light and darker at its edges, its flakes flash one
by one, and GT4's reflection over it takes on its colour. From further off the flakes are drawn larger and fainter, as
they cannot be smaller than a pixel.

### Painting

The **Tool** row (the third) picks **Decals**, **Brush**, **Spray can** or **Eraser**. With a paint tool, hold the
left mouse button on the car and move: the paint goes where the mouse is, on the side it is over.

- **Colour**: sixteen to pick from (Left/Right).
- **Finish**: solid to metallic (above).
- **Brush size**: in centimetres, also with the mouse wheel.
- **Flow**: how much each pass puts on (the spray can builds up as you go over it again).
- **Paint both sides at once**: a stroke on one side is made on the other too.
- **Clear the paint**: takes all of it off (Enter).

Paint goes under the decals and under GT4's reflection, so the paint's shine runs over it. It is kept as five
pictures beside the livery's file (`<car>_left.png`, `_right.png`, `_top.png`, `_front.png`, `_back.png`, 512 x 512
each), which you can also edit in a paint program. The left, front and top pictures are those sides as seen from
outside the car (on the top one the front is at the top); the right and back pictures are mirrored, as if seen
through the car. Up to four cars can have paint. How metallic each point is goes beside them
(`<car>_left_metal.png` and so on: black solid, white heavy flake), where any of it is; without that picture,
`metallic=0.6` on the `paint` line gives it to all of the paint.

## The file

`livery/<car name>.txt`, which the editor writes and you can also edit by hand (it is read again when saved):

    car Ford Ka '01
    body 7900 6253 15566
    for mine
    decal roundel7.png right 0.000 -0.350 0.500 0.0 1.00 mirror

- `car`: your car's name as the game gives it. A livery `for mine` goes on your car when this is its name (the
  editor writes it: the race's car, or in the menus the one you are driving).
- `body`: the size of the car's body in metres, as the editor measured it. A livery `for all` goes on every car whose
  body is within 8 % of this (a car's size changes a little with its level of detail). Leave the line out and the
  livery goes on every car that has none of its own (unless it says `for mine`).
- `for mine` (the default) or `for all`.
- `decal picture side u v size angle opacity [mirror]`: `u`, `v` the picture's middle on that face, -1 to 1
  (sides: along the car from back to front, and up; top: across from left to right, and along; front and back:
  across and up); `size` its height in metres; `angle` in degrees.

Details: `src/host/livery.h`. `GT4_LIVERY=0` turns liveries off.

## Limits

- The new renderer only (not the older renderer's fallback).
- A decal is projected straight from one side of the car's box, so on strongly curved panels it stretches a little,
  and it does not go on windows or lights.
- Its brightness follows the paint under it; GT4's reflection goes over it.
- On a curved panel between two sides, both sides' paint shows, blended; a stroke across from one side to another is
  not joined up.
- Telling paint from trim is by the game's own data and can be wrong on some cars (`GT4_LIVERY_CLASSES=1` shows it).
  A red tail lamp on a red car counts as paint.
- Gloss takes away GT4's reflection; it does not make anything shinier than the paint.
- A livery `for all` can go on another model of nearly the same size.
- For a moment at a race's start, before the game reports your car's place, a livery goes on every car of its size.
- Two cars of the same model in your garage share a livery in the menus (in a race, only the one you drive has it).
- Tried: races (chase and bumper views, start fly-bys, wet roads, paused), a GT Mode race from its event page to the
  results and the replay, triple screens, VR (without a headset) and the Home screen. Not tried: two players (no second
  controller is connected), painting with a real mouse on every car.
