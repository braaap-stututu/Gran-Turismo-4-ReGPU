/* libio (GNU iostream library, gcc 2000-10-03 snapshot): filebuf::sys_write.
 * licence: libio (GPLv2 with the libio special exception, see THIRD_PARTY.md) */
extern long long _IO_file_write(int, int, long long); /* GT4 port: 64-bit size and count */
long long filebuf__virtual_13(int gt4_p0, int gt4_p1, int gt4_p2)
{
    return _IO_file_write(gt4_p0, gt4_p1, gt4_p2);
}
