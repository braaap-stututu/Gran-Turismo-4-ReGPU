/* guest_types.h - fixed-width types for everything the PS2 side (the "guest") can see.
 *
 * NOT INCLUDED ANYWHERE YET. This is the vocabulary for the 64-bit host migration described in
 * docs/audit/host64.md; tools/check_64bit.py finds the code that has to adopt it.
 *
 * Why it exists
 * -------------
 * Today the port is a 32-bit process with guest RAM identity-mapped (src/hal/memory.h), so a guest
 * address IS a host pointer and `T *` fields inside guest structs happen to be 4 bytes. On a
 * 64-bit host `T *` is 8 bytes: every struct that mirrors a guest layout changes size, every
 * pointer stored to guest memory overwrites its neighbour, and every pointer<->int cast drops the
 * top half. The rule that prevents all three:
 *
 *     Nothing whose size depends on the host may appear in a guest-visible layout.
 *     Guest-visible = any struct/array/scalar that lives in guest RAM, in a file the game loads,
 *     in a DMA/GIF/VIF packet, or in a kernel/SIF parameter block.
 *
 * Works in C (C99 and later) and C++ (C++11 and later), freestanding (the game side builds with
 * -nostdlibinc; with clang/GCC no libc header is needed).
 *
 * CONVENTIONS (the documented contract)
 * -------------------------------------
 *  1. Scalars: gu8 gu16 gu32 gu64 / gs8 gs16 gs32 gs64 / gf32. Never int/long/size_t/bool/enum
 *     (an enum's size is the compiler's choice; store it as the gsNN/guNN the disassembly loads).
 *
 *  2. Guest addresses: `gptr` (a uint32_t). A guest struct field that holds a pointer is declared
 *         GPTR(Car) next;         // C: plain gptr.  C++: guest_ptr_t<Car>, same 4 bytes.
 *     and is turned into a host pointer only at the point of use:
 *         Car *c = GPTR_GET(Car, node->next);       // C and C++
 *         node->next.get()->field / node->next->field   // C++ only
 *     and written with GPTR_SET(node->next, hostptr) (or `= guest_addr(p)` in C).
 *     GPTR(T) is for FIELDS. Function parameters and return values that cross the C/C++ boundary
 *     use plain `gptr`, so both languages agree on the calling convention.
 *     A NULL host pointer and guest address 0 are the same thing in both directions.
 *
 *  3. Code addresses / function-table entries: `gfnptr` (uint32_t). The value is a 32-bit code
 *     address as the game's data holds it: a PS2 .text address, or the 32-bit entry of the native
 *     function that replaced it. It is NEVER a host `void (*)(void)` stored directly: on a 64-bit
 *     host that is 8 bytes. Tables of callbacks in guest data are arrays of gfnptr (GFNPTR(sig)
 *     documents the signature); the call goes through the function table (hal::NativeFunction).
 *
 *  4. ee-gcc 2.9x vtable entries are 8 bytes: gvtable_entry { gs16 delta; gs16 index; gfnptr fn; }.
 *     Verified against the original code, not assumed:
 *       0038860C lw v0,8(a1) / 00388610 addiu v0,v0,0x48 / 00388614 lh a0,0(v0) /
 *       00388618 lw v1,4(v0) / 0038861C jalr v1 / 00388620 addu a0,a1,a0
 *     -> delta is the s16 at +0, fn the u32 at +4, `this` += delta. That sequence never touches +2.
 *     The entry size of 8 and the meaning of the s16 at +2 come from the pointer-to-member call:
 *       0055ADE4 lh a1,2(v1) / 0055ADE8 bltzl a1 / 0055ADF0 lh v0,4(v1) / 0055ADF4 sll a0,a1,3 /
 *       0055AE04 ld t0,-8(v1) / 0055AE08 dsra32 a2,t0,0
 *     which is a pointer-to-member-function call (gpmf below): index<0 means a plain function at
 *     +4, otherwise index is a 1-based vtable slot (slot*8, entry at -8, fn in its upper 32 bits)
 *     and the s16 at +4 is the offset of the vtable pointer inside the object.
 *     (py -3 tools/ee_dis.py 0038860C +18 ; py -3 tools/ee_dis.py 0055ADE4 +28)
 *
 *  5. `long`: on the EE `long` is 64 bits (ps2sdk common/include/tamtypes.h:29-35: under _EE with
 *     GCC <= 3, `typedef unsigned long u64;`; :57-63 the signed twin). On Win32 AND Win64 `long`
 *     is 32 bits, on Linux/macOS x86_64 it is 64. So the word `long` never appears in a guest
 *     layout or guest function signature: use glong / gulong (64-bit, 8-byte aligned).
 *     Pointer-sized integers of the guest (its size_t, ptrdiff_t, intptr_t) are 32-bit:
 *     gsize / gptrdiff / gintptr / guintptr. Host size_t/ptrdiff_t/uintptr_t are for host
 *     arithmetic only and are narrowed explicitly at the store.
 *
 *  6. 64-bit fields are 8-byte aligned and 128-bit ones 16-byte aligned on the EE; the types
 *     below carry that alignment themselves, so the layout does not depend on the host ABI
 *     (i386 System V would otherwise align uint64_t to 4 inside structs).
 *
 *  7. Every struct that mirrors a guest layout carries GUEST_ASSERT_SIZE / GUEST_ASSERT_OFFSET
 *     lines whose numbers come from the MIPS disassembly (tools/ee_dis.py), so a wrong field width
 *     is a compile error on every host.
 *
 * HOST ADDRESS TRANSLATION
 * ------------------------
 *   guest_ptr(gaddr)   -> host pointer        guest_addr(hostptr) -> guest address
 *   32-bit host: both are the identity (today's behaviour, zero cost).
 *   64-bit host: base + offset. The base is
 *     - the constant GT4_GUEST_BASE if the build defines it (0 keeps the identity mapping: a
 *       64-bit Windows process can still map the guest views below 4 GB), else
 *     - the variable gt4_guest_base, set once at startup by whoever reserved the 4 GB window.
 *       Exactly one translation unit defines it by defining GT4_GUEST_TYPES_IMPLEMENTATION before
 *       including this header.
 *   The translation does no masking: the EE's RAM mirrors and the scratchpad stay distinct guest
 *   addresses backed by views at base + address, exactly as src/hal/memory.cpp maps them today.
 *   Define GT4_GUEST_CHECKS to trap when guest_addr() is handed a host pointer outside the window.
 */
#ifndef GT4_HAL_GUEST_TYPES_H
#define GT4_HAL_GUEST_TYPES_H

/* ---- fixed-width scalars -------------------------------------------------------------------- */
#if defined(__UINT32_TYPE__) && defined(__UINTPTR_TYPE__) && defined(__INT64_TYPE__)
/* clang / GCC: straight from the compiler, no libc header (the game side has none). */
typedef __UINT8_TYPE__ gt4_u8_;
typedef __UINT16_TYPE__ gt4_u16_;
typedef __UINT32_TYPE__ gt4_u32_;
typedef __UINT64_TYPE__ gt4_u64_;
typedef __INT8_TYPE__ gt4_s8_;
typedef __INT16_TYPE__ gt4_s16_;
typedef __INT32_TYPE__ gt4_s32_;
typedef __INT64_TYPE__ gt4_s64_;
typedef __UINTPTR_TYPE__ gt4_hostuptr; /* HOST pointer-sized integer: never stored in guest memory */
#else
#include <stdint.h>
typedef uint8_t gt4_u8_;
typedef uint16_t gt4_u16_;
typedef uint32_t gt4_u32_;
typedef uint64_t gt4_u64_;
typedef int8_t gt4_s8_;
typedef int16_t gt4_s16_;
typedef int32_t gt4_s32_;
typedef int64_t gt4_s64_;
typedef uintptr_t gt4_hostuptr;
#endif

#if defined(__GNUC__) || defined(__clang__)
#define GUEST_ALIGN(n) __attribute__((aligned(n)))
#define GUEST_INLINE static __inline__ __attribute__((always_inline, unused))
#define GT4_GUEST_TRAP() __builtin_trap()
#define GT4_GUEST_MEMCPY(d, s, n) __builtin_memcpy((d), (s), (n))
#elif defined(_MSC_VER)
#include <string.h>
#include <intrin.h>
#define GUEST_ALIGN(n) __declspec(align(n))
#define GUEST_INLINE static __forceinline
#define GT4_GUEST_TRAP() __debugbreak()
#define GT4_GUEST_MEMCPY(d, s, n) memcpy((d), (s), (n))
#else
#error "guest_types.h: unknown compiler (needs an alignment attribute)"
#endif

#if defined(__cplusplus)
#define GUEST_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#define GUEST_ALIGNOF(T) alignof(T)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define GUEST_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#define GUEST_ALIGNOF(T) _Alignof(T)
#else
#define GUEST_SA_CAT2_(a, b) a##b
#define GUEST_SA_CAT_(a, b) GUEST_SA_CAT2_(a, b)
#define GUEST_STATIC_ASSERT(cond, msg) typedef char GUEST_SA_CAT_(guest_static_assert_, __LINE__)[(cond) ? 1 : -1]
#define GUEST_ALIGNOF(T) __alignof(T)
#endif
#define GUEST_OFFSETOF(T, field) __builtin_offsetof(T, field)
#if defined(_MSC_VER) && !defined(__clang__)
#undef GUEST_OFFSETOF
#include <stddef.h>
#define GUEST_OFFSETOF(T, field) offsetof(T, field)
#endif

typedef gt4_u8_ gu8;
typedef gt4_u16_ gu16;
typedef gt4_u32_ gu32;
typedef gt4_s8_ gs8;
typedef gt4_s16_ gs16;
typedef gt4_s32_ gs32;
/* 8-byte aligned on every host, as on the EE (convention 6). */
#if defined(_MSC_VER) && !defined(__clang__)
typedef gt4_u64_ gu64; /* MSVC aligns 64-bit integers to 8 on x86 and x64 already */
typedef gt4_s64_ gs64;
#else
typedef gt4_u64_ gu64 GUEST_ALIGN(8);
typedef gt4_s64_ gs64 GUEST_ALIGN(8);
#endif
typedef float gf32; /* the EE FPU and both VUs are single precision only */

/* A 128-bit EE register / quadword (MMI, VIF/GIF packets, VU vectors): 16-byte aligned. */
typedef union GUEST_ALIGN(16) gu128
{
    gu64 d[2];
    gu32 w[4];
    gu16 h[8];
    gu8 b[16];
    gf32 f[4];
} gu128;

/* ---- the guest's own ABI types (convention 5) ------------------------------------------------ */
typedef gs64 glong;      /* EE `long`  (tamtypes.h:57-63) */
typedef gu64 gulong;     /* EE `unsigned long` (tamtypes.h:29-35) */
typedef gu32 gsize;      /* EE size_t */
typedef gs32 gptrdiff;   /* EE ptrdiff_t */
typedef gs32 gintptr;    /* EE intptr_t */
typedef gu32 guintptr;   /* EE uintptr_t */
/* EE wchar_t: a 4-byte int. Source: the game's own EE libc header, third_party/gt4-decomp/include/libio_legacy.h:155
 * `typedef int _G_wchar_t;` (int is 4 bytes and signed on the EE). ps2sdk defines no wchar_t of its own (grep of
 * ref_src/ps2sdk headers finds none) and ee-gcc's WCHAR_TYPE is not in the local references, so that part is
 * UNVERIFIED. The host build merely follows this: tools/port_build.py passes -fwchar-type=int -fsigned-wchar. */
typedef gs32 gwchar;

/* ---- guest addresses ------------------------------------------------------------------------- */
typedef gu32 gptr;   /* a guest (PS2) data address */
typedef gu32 gfnptr; /* a 32-bit code address held in guest data (convention 3) */
#define GPTR_NULL ((gptr)0)
#define GFNPTR(signature) gfnptr /* documents what the entry points at; the storage is 32 bits */

/* gcc 2.9x vtable slot (convention 4; offsets verified at 0038860C-00388620 and 0055ADE4-0055AE08). */
typedef struct gvtable_entry
{
    gs16 delta; /* +0: added to `this` before the call */
    gs16 index; /* +2: NOT read by the virtual-call sequence (0038860C-00388620 load only +0 and +4); its value in
                   the tables is not verified here, so treat it as opaque padding and preserve it */
    gfnptr fn;  /* +4 */
} gvtable_entry;

/* gcc 2.9x pointer to member function, as it sits in game data (0055ADE4-0055AE08). */
typedef struct gpmf
{
    gs16 delta; /* +0: added to `this` */
    gs16 index; /* +2: < 0 -> u.fn is the function; else 1-based vtable slot */
    union
    {
        gfnptr fn;  /* +4, index < 0 */
        gs16 vtoff; /* +4, index >= 0: offset of the vtable pointer inside the object */
    } u;
} gpmf;

/* ---- host pointer width ---------------------------------------------------------------------- */
#if defined(__SIZEOF_POINTER__)
#if __SIZEOF_POINTER__ == 8
#define GT4_HOST64 1
#else
#define GT4_HOST64 0
#endif
#elif defined(_WIN64)
#define GT4_HOST64 1
#else
#define GT4_HOST64 0
#endif

#if !GT4_HOST64
/* 32-bit host: guest RAM is identity-mapped (src/hal/memory.h). */
#undef GT4_GUEST_BASE
#define GT4_GUEST_BASE ((gt4_hostuptr)0)
#define GT4_GUEST_IDENTITY 1
#elif defined(GT4_GUEST_BASE)
/* 64-bit host, build-time constant base (0 = identity mapping below 4 GB). */
#define GT4_GUEST_IDENTITY 0
#else
/* 64-bit host, base chosen at startup. */
#ifdef __cplusplus
extern "C" {
#endif
extern gt4_hostuptr gt4_guest_base;
#ifdef GT4_GUEST_TYPES_IMPLEMENTATION
gt4_hostuptr gt4_guest_base = 0;
#endif
#ifdef __cplusplus
}
#endif
#define GT4_GUEST_BASE (gt4_guest_base)
#define GT4_GUEST_IDENTITY 0
#endif

/* Guest address -> host pointer. Guest 0 is NULL. */
GUEST_INLINE void *guest_ptr(gptr gaddr)
{
#if GT4_GUEST_IDENTITY
    return (void *)(gt4_hostuptr)gaddr;
#else
    return gaddr ? (void *)((gt4_hostuptr)GT4_GUEST_BASE + (gt4_hostuptr)gaddr) : (void *)0;
#endif
}

/* Same, for an address known not to be 0 (hot paths: no null test on a 64-bit host). */
GUEST_INLINE void *guest_ptr_nn(gptr gaddr)
{
    return (void *)((gt4_hostuptr)GT4_GUEST_BASE + (gt4_hostuptr)gaddr);
}

/* 1 if hostptr is NULL or lies inside the 4 GB guest window. Always 1 on a 32-bit host. */
GUEST_INLINE int guest_addr_ok(const void *hostptr)
{
#if GT4_GUEST_IDENTITY
    (void)hostptr;
    return 1;
#else
    return !hostptr || (gt4_hostuptr)hostptr - (gt4_hostuptr)GT4_GUEST_BASE <= (gt4_hostuptr)0xFFFFFFFFu;
#endif
}

/* Host pointer -> guest address. NULL is guest 0. A pointer outside the guest window (a host
 * stack/heap object on a 64-bit host) has no guest address: that traps under GT4_GUEST_CHECKS. */
GUEST_INLINE gptr guest_addr(const void *hostptr)
{
#if GT4_GUEST_IDENTITY
    return (gptr)(gt4_hostuptr)hostptr;
#else
#ifdef GT4_GUEST_CHECKS
    if (!guest_addr_ok(hostptr))
        GT4_GUEST_TRAP();
#endif
    return hostptr ? (gptr)((gt4_hostuptr)hostptr - (gt4_hostuptr)GT4_GUEST_BASE) : GPTR_NULL;
#endif
}

/* Unaligned, aliasing-safe loads and stores at a guest address (little-endian host, like the EE). */
#define GT4_GUEST_RW_(T, name)                                                \
    GUEST_INLINE T guest_r##name(gptr gaddr)                                  \
    {                                                                         \
        T v;                                                                  \
        GT4_GUEST_MEMCPY(&v, guest_ptr_nn(gaddr), sizeof v);                  \
        return v;                                                             \
    }                                                                         \
    GUEST_INLINE void guest_w##name(gptr gaddr, T v) { GT4_GUEST_MEMCPY(guest_ptr_nn(gaddr), &v, sizeof v); }
GT4_GUEST_RW_(gu8, 8)
GT4_GUEST_RW_(gu16, 16)
GT4_GUEST_RW_(gu32, 32)
GT4_GUEST_RW_(gu64, 64)
GT4_GUEST_RW_(gf32, f32)
#undef GT4_GUEST_RW_

/* ---- typed guest pointers stored as 32 bits (convention 2) ----------------------------------- */
#ifdef __cplusplus
template <class T> struct gt4_guest_ref { typedef T &type; };
template <> struct gt4_guest_ref<void> { typedef void type; };
template <> struct gt4_guest_ref<const void> { typedef void type; };

/* 4 bytes, 4-byte aligned, trivially copyable, no constructors: it can sit in a guest struct, a
 * union, or be memcpy'd, and `{}`/`= {}` zero it. */
template <class T> struct guest_ptr_t
{
    gptr addr;

    T *get() const { return static_cast<T *>(guest_ptr(addr)); }
    T *operator->() const { return get(); }
    typename gt4_guest_ref<T>::type operator*() const { return *get(); }
    typename gt4_guest_ref<T>::type operator[](gs32 i) const { return get()[i]; }
    explicit operator bool() const { return addr != 0; }
    guest_ptr_t &operator=(T *hostptr)
    {
        addr = guest_addr(hostptr);
        return *this;
    }
    static guest_ptr_t from_addr(gptr a)
    {
        guest_ptr_t p;
        p.addr = a;
        return p;
    }
    static guest_ptr_t from_host(T *hostptr) { return from_addr(guest_addr(hostptr)); }
    friend bool operator==(guest_ptr_t a, guest_ptr_t b) { return a.addr == b.addr; }
    friend bool operator!=(guest_ptr_t a, guest_ptr_t b) { return a.addr != b.addr; }
};
#define GPTR(T) guest_ptr_t<T>
#define GPTR_ADDR(field) ((field).addr)
#else
#define GPTR(T) gptr
#define GPTR_ADDR(field) (field)
#endif
/* Language-neutral access to a GPTR(T) field. */
#define GPTR_GET(T, field) ((T *)guest_ptr(GPTR_ADDR(field)))
#define GPTR_SET(field, hostptr) ((void)(GPTR_ADDR(field) = guest_addr(hostptr)))

/* ---- layout assertions (convention 7) -------------------------------------------------------- */
#define GUEST_ASSERT_SIZE(T, size) GUEST_STATIC_ASSERT(sizeof(T) == (size), "guest layout: sizeof(" #T ") != " #size)
#define GUEST_ASSERT_OFFSET(T, field, off) \
    GUEST_STATIC_ASSERT(GUEST_OFFSETOF(T, field) == (off), "guest layout: " #T "." #field " is not at " #off)

GUEST_STATIC_ASSERT(sizeof(gu8) == 1 && sizeof(gs8) == 1, "gu8/gs8");
GUEST_STATIC_ASSERT(sizeof(gu16) == 2 && sizeof(gs16) == 2, "gu16/gs16");
GUEST_STATIC_ASSERT(sizeof(gu32) == 4 && sizeof(gs32) == 4, "gu32/gs32");
GUEST_STATIC_ASSERT(sizeof(gu64) == 8 && sizeof(gs64) == 8, "gu64/gs64");
GUEST_STATIC_ASSERT(GUEST_ALIGNOF(gu64) == 8 && GUEST_ALIGNOF(gs64) == 8, "64-bit guest fields are 8-byte aligned");
GUEST_STATIC_ASSERT(sizeof(gu128) == 16 && GUEST_ALIGNOF(gu128) == 16, "gu128");
GUEST_STATIC_ASSERT(sizeof(gf32) == 4, "gf32");
GUEST_STATIC_ASSERT(sizeof(glong) == 8 && sizeof(gulong) == 8, "EE long is 64-bit");
GUEST_STATIC_ASSERT(sizeof(gsize) == 4 && sizeof(gptrdiff) == 4 && sizeof(gintptr) == 4 && sizeof(guintptr) == 4,
                    "EE pointer-sized integers are 32-bit");
GUEST_STATIC_ASSERT(sizeof(gwchar) == 4, "EE wchar_t is 4 bytes");
GUEST_STATIC_ASSERT(sizeof(gptr) == 4 && sizeof(gfnptr) == 4, "guest addresses are 32-bit");
GUEST_STATIC_ASSERT(sizeof(GPTR(void)) == 4 && GUEST_ALIGNOF(GPTR(void)) == 4, "GPTR(T) is 4 bytes, 4-aligned");
GUEST_STATIC_ASSERT(sizeof(GPTR(gu64)) == 4 && GUEST_ALIGNOF(GPTR(gu64)) == 4, "GPTR(T) does not depend on T");
GUEST_STATIC_ASSERT(sizeof(gt4_hostuptr) == sizeof(void *), "host pointer integer");
GUEST_STATIC_ASSERT(sizeof(void *) == (GT4_HOST64 ? 8 : 4), "GT4_HOST64 detection");
GUEST_ASSERT_SIZE(gvtable_entry, 8);
GUEST_ASSERT_OFFSET(gvtable_entry, delta, 0);
GUEST_ASSERT_OFFSET(gvtable_entry, index, 2);
GUEST_ASSERT_OFFSET(gvtable_entry, fn, 4);
GUEST_ASSERT_SIZE(gpmf, 8);
GUEST_ASSERT_OFFSET(gpmf, delta, 0);
GUEST_ASSERT_OFFSET(gpmf, index, 2);
GUEST_ASSERT_OFFSET(gpmf, u, 4);

#endif /* GT4_HAL_GUEST_TYPES_H */
