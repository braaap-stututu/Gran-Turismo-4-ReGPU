#include "host/renderer/lifetime.h"
using renderer::CanRetire;
static_assert(!CanRetire(0, 1, 100, 5));
static_assert(!CanRetire(3, 0, 100, 5));
static_assert(!CanRetire(3, 95, 100, 5));
static_assert(!CanRetire(3, 101, 100, 5));
static_assert(CanRetire(3, 94, 100, 5));
int main() {}
