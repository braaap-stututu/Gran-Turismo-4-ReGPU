/* The cockpit view (src/game/runtime/cockpit.c) */
#pragma once
enum { kCockpitMount = 21 }; /* its place in a car's table of cameras: empty in every car */
/* where the driver's eyes are, in the car's space (metres, y up, forward -z); 0: the car says nothing of a seat */
int gt4_cockpit_eye(void *automobile, float eye[3]);
/* its record in the car's table made; 0: none */
int gt4_cockpit_mount(void *automobile, float *record);
/* which car the view is in (asked as each car is about to be drawn), and the figure about to be drawn */
void gt4_cockpit_car(void *entry, int mount);
void gt4_cockpit_figure(char *model);
int gt4_cockpit_headless(void); /* that figure is the driver the view is from: drawn without its head */
