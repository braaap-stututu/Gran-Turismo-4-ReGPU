/* compiler: ee-gcc2.96-no-strict-aliasing */
/* The file system's request pool: 128 nodes (D_0062A078, 0xF0 bytes each, D_0062A070 of them) on a free
 * list; every file the game queues for loading holds one until it has been read. A race queues two
 * engine-sound files per car while it is set up, all at once, so past about 42 cars the pool ran dry and
 * the lookup returned nothing: the load's callback then ran on no object and crashed.
 * GT4 port: the pool gets GT4_POOL_MORE more nodes, built and listed the same way. */
#include "types.h"
extern "C" void *func_004AD1C8(void *);
extern "C" void func_0057CB00(void *, void *);
extern "C" void *func_0060A480(void *);
extern "C" void func_004AF598(void *);
extern char D_00688B70[];
extern s32 D_0062A070;
extern char D_0062A078[];

#define GT4_POOL_MORE 128
static char g_more[GT4_POOL_MORE][0xF0] __attribute__((aligned(16)));

extern "C" void func_004AC490(char *arg0) {
    s32 i;
    char *p;
    char *s3;
    i = 0;
    s3 = arg0 + 0xA8;
    func_004AD1C8(arg0);
    *(s32 *)(arg0 + 0xA4) = (s32)D_00688B70;
    func_0060A480(s3);
    if (D_0062A070 > 0) {
        p = D_0062A078;
        do {
            *(s32 *)(p + 0x38) = (s32)arg0;
            func_0057CB00(s3, p + 0x3C);
            i++;
            p += 0xF0;
        } while (i < D_0062A070);
    }
    for (i = 0; i < GT4_POOL_MORE; i++) {
        p = g_more[i];
        func_004AF598(p);
        *(s32 *)(p + 0x38) = (s32)arg0;
        func_0057CB00(s3, p + 0x3C);
    }
}
