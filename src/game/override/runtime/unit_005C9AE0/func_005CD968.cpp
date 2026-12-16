/* compiler: ee-gcc2.96-stl */
extern "C" void free(void *p);

template <class T> inline void swap(T &a, T &b)
{
    T tmp = a;
    a = b;
    b = tmp;
}

struct Alloc {
    Alloc() {}
    Alloc(const Alloc &) {}
    ~Alloc() {}
};

/* The destructor hands its buffer to a holder object (stored at sp+0x20) that frees it. */
struct Holder {
    int *p;
    Holder(int *q) : p(q) {}
    ~Holder() { if (p) free(p); }
};

/* GT4 port: g++ 2.96 gives the empty base four bytes, so the list's pointers are at +4, +8 and +12; clang gives it
   none and the function worked four bytes early: it freed the word at +0, which nobody sets, and left the real buffer.
   In a new race object that word was whatever the last race had left there, at times a block inside the object itself:
   the heap then gave the same memory out twice and the race crashed as it loaded. */
struct Vec : Alloc {
    int base;
    int *start;
    int *finish;
    int *eos;
    Vec(const Alloc &a = Alloc()) : start(0), finish(0), eos(0) {}
    ~Vec()
    {
        Holder h(start);
    }
    void swap(Vec &x)
    {
        ::swap(start, x.start);
        ::swap(finish, x.finish);
        ::swap(eos, x.eos);
    }
};

extern "C" void func_005CD968(Vec *v) {
    Vec tmp;
    tmp.swap(*v);
}
