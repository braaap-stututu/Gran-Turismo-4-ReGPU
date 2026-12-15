/* libio (GNU iostream library, gcc 2000-10-03 snapshot): filebuf::seekoff.
 * licence: libio (GPLv2 with the libio special exception, see THIRD_PARTY.md) */
extern long long _IO_file_seekoff(int, long long, int, int);
long long filebuf__virtual_07(int gt4_p0, long long gt4_p1, int gt4_p2, int gt4_p3)
{
    return _IO_file_seekoff(gt4_p0, gt4_p1, gt4_p2, gt4_p3);
}
