struct Blk { long long q[0x102]; };
struct Game { char pad[0x39550]; Blk blk; };
struct Self { char pad[0xD150]; Blk blk; };
extern Game *D_00622F4C;
extern "C" void gt4_mp3_list(void *list); /* GT4 port: func_0045FDF8.cpp puts the list in the Library's order */
extern "C" void RacePhotoMode__virtual_102(Self *self) {
    gt4_mp3_list(&D_00622F4C->blk);
    self->blk = D_00622F4C->blk;
}
