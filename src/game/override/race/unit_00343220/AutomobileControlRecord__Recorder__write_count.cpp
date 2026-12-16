/* compiler: ee-gcc2.96-no-strict-aliasing */
extern "C" void func_0057ADE0(void *, unsigned long long, int); /* GT4 port: 64 bits */
extern "C" void AutomobileControlRecord__Recorder__write_count(void *w, unsigned int count) {
    unsigned long long n = count;
    if (count != 0) n = count - 1;
    unsigned long long one = 1;
    int bits = 0;
    while (n >= (one << bits)) {
        n -= one << bits;
        bits++;
    }
    func_0057ADE0(w, ~0ULL, bits);
    func_0057ADE0(w, 0ULL, 1);
    func_0057ADE0(w, n, bits);
}
