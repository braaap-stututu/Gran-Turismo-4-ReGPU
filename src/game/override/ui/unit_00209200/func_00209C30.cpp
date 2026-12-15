struct Handle {
    void *p;
    Handle(const Handle &h) __asm__("_func_00208F00");
    Handle(void *const &ptr) __asm__("_func_00208EE8");
};

struct Node {
    char pad[0x14];
    Handle value;
};

struct Iter {
    Node *node;
    Iter() {}
    Iter(Node *n) : node(n) {}
    Iter(const Iter &i) : node(i.node) {}
};

static inline bool operator==(const Iter &a, const Iter &b) { return a.node == b.node; }

struct Map {
    int m0;
    Node *header;
    Iter end() { return Iter(header); }
};

struct Obj {
    char pad[0x20];
    Map map;
};

extern "C" Iter func_005D5D28(Map *m, void *key);

Handle func_00209C30(Obj *o, void *name) __asm__("_func_00209C30");

Handle func_00209C30(Obj *o, void *name) {
    Iter it = func_005D5D28(&o->map, name);
    if (!(it == o->map.end()))
        return it.node->value;
    return Handle(0);
}
