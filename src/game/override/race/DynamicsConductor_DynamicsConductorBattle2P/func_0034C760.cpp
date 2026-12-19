extern int func_0046BDA0(int, int);

/* GT4 port: grid > 6 cars: a car's pit box is 8 - index (func_0046BDA0), and a course has six boxes,
   keys 3..8 of its pit table (0..2 are the pit-lane entry gates, the last three its exit). Car 6 got
   key 2, a gate, and cars 7.. keys below it or before the table, so a computer car past the sixth went
   down the pit lane without ever reaching its box: no tyres, no fuel. Past six, cars share the six
   boxes in turn. */
int func_0034C760(int arg0, int gt4_p1 = 0) {
    return func_0046BDA0(arg0 + 0xDA50, gt4_p1 % 6);
}
