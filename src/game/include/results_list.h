/* Extended Grid: the table after the finish line (the Result* classes, a scripted movie of six rows).
   Its data rows (ResultArcade +0x68, 0xC0 bytes each) go on past the sixth here, one for every car,
   and the movie's rows show the six from gt4_res_top on (src/game/runtime/results_list.c). With six
   cars or fewer everything is the game's own. */
#ifndef GT4_RESULTS_LIST_H
#define GT4_RESULTS_LIST_H
#ifdef __cplusplus
extern "C" {
#endif
char *gt4_res_row(void *self, int k);                   /* data row of rank k */
int gt4_res_top(void *self);                            /* the rank in the movie's first row */
void gt4_res_reset(void *self);                         /* a new race's results */
void gt4_res_poll(void *self);                          /* each frame the table is up: scrolling */
void gt4_res_set_icon(void *self, int k, int icon);     /* ResultArcade__setCarIconNumber */
int gt4_res_number(void *shape, char *ctx);             /* drawing a movie shape: nonzero when it was a row's number, drawn here */
#ifdef __cplusplus
}
#endif
#endif
