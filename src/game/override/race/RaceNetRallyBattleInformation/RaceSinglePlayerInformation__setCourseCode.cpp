extern "C" int SPEC_DATABASE__RaceSpec__setCourse(void *, long long);

/* GT4 port: the course id is 64 bits (its table in the high word). setCourse turns down an id without
 * it and the race keeps its default course. */
extern "C" void RaceSinglePlayerInformation__setCourseCode(void *self, long long id)
{
    SPEC_DATABASE__RaceSpec__setCourse(self, id);
}
