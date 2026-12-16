extern "C" int D_00621F74;
extern "C" void *func_00578CB0(int addr);
extern "C" void func_003ED6B8(void *p, int addr);

/* GT4 port: 0x96000 in a race and 0xB4000 in the menus, or what the biggest car of a mod needs (src/hal/mod_cars.cpp) */
extern "C" int gt4_car_room(int menu);
extern "C" void func_003ED948(int slot) {
    int addr = slot * gt4_car_room(0) + 0x100;
    D_00621F74 = slot;
    func_003ED6B8(func_00578CB0(addr), addr);
}
