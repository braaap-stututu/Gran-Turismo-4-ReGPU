#include "results_list.h" /* GT4 port: rows past the sixth */
extern "C" void func_003E03E0(char *, int, int, int, int);
extern "C" void func_003E0158(void *self, int row, int a, int b, int c, int d) {
    func_003E03E0(gt4_res_row(self, row), a, b, c, d);
}
