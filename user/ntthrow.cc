/* A C++ exception thrown and caught through a few frames (ticket 0169): MinGW's g++ unwinds with SEH, its
   personality calling RtlUnwindEx to the catch, which must not return (DXVK 2.5.3's dxgi.dll ended with a
   ud2 after an RtlUnwindEx that did). Built as DXVK is: -static-libgcc -static-libstdc++.
   Lines: "ntthrow: caught 42", "ntthrow: caught deep 7", "ntthrow: caught big 9", "ntthrow: caught fp 11", "ntthrow: cleanup 13",
   "ntthrow: caught cleanup 13", "ntthrow: ok". */
#include <cstdio>
#include <stdexcept>
#include <string>

__attribute__((noinline)) static void thrower(int v) { throw std::runtime_error(std::to_string(v)); }

__attribute__((noinline)) static int deep(int n, int v)
{
    volatile char pad[256];             /* (a frame with a stack allocation, as DXVK's have) */
    pad[0] = (char)n;
    if (n == 0)
        thrower(v);
    return deep(n - 1, v) + pad[0];
}

__attribute__((noinline)) static int big(int n, int v)
{
    volatile char pad[4096];            /* (a frame of a page: the stack well below its first commit, as DXVK's is) */
    pad[0] = (char)n;
    if (n == 0)
        thrower(v);
    return big(n - 1, v) + pad[0];
}

/* frame-pointer functions (UWOP_SET_FPREG: alloca, over-aligned locals), as DXVK's: the catch's establisher frame
   is its frame register's, in the search and in the unwind alike */
__attribute__((noinline)) static void thrower_fp(int v, int n)
{
    alignas(32) volatile char a[64];
    volatile char *p = (volatile char *)__builtin_alloca(n);
    p[0] = a[0] = (char)v;
    throw std::runtime_error(std::to_string(v + p[0] - a[0]));
}

__attribute__((noinline)) static int catcher_fp(int n)
{
    volatile char *p = (volatile char *)__builtin_alloca(n);
    p[0] = 1;
    try {
        thrower_fp(11, n);
    } catch (const std::exception &e) {
        std::printf("ntthrow: caught fp %s\n", e.what());
        return p[0];
    }
    return 0;
}

/* a destructor on the way to the catch: libgcc runs it by unwinding to its frame from the handler, a collided
   unwind (ReactOS 0044: it went round until RtlUnwindEx returned, as in DXVK) */
struct Noisy {
    int v;
    ~Noisy() { std::printf("ntthrow: cleanup %d\n", v); }
};

__attribute__((noinline)) static int cleanup(int v)
{
    Noisy n{v};
    thrower(v);
    return n.v;
}

int main()
{
    try {
        throw 42;
    } catch (int v) {
        std::printf("ntthrow: caught %d\n", v);
    }
    try {
        deep(20, 7);
    } catch (const std::exception &e) {
        std::printf("ntthrow: caught deep %s\n", e.what());
    }
    try {
        big(100, 9);                    /* (400 KiB down) */
    } catch (const std::exception &e) {
        std::printf("ntthrow: caught big %s\n", e.what());
    }
    catcher_fp(200);
    try {
        cleanup(13);
    } catch (const std::exception &e) {
        std::printf("ntthrow: caught cleanup %s\n", e.what());
    }
    std::printf("ntthrow: ok\n");
    std::fflush(stdout);
    return 0;
}
