/* port: GT4_MOUNT=n (tests): the race starts in mounted camera n of the car's own (0 bumper, 1 and 20 chase, 6 bonnet, 7 roof, 21 the cockpit) */
extern char *getenv(const char *);
extern int atoi(const char *);
int RaceBase__getCameraMountModeFromOption(int a) {
    const char *e = getenv("GT4_MOUNT");
    if (e && *e)
        return atoi(e);
    switch (a) {
    case 0: return 0;
    case 1: return 6;
    case 2: return 1;
    }
    return 0;
}
