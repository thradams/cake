/* C23 6.3.1.1p2: a bit-field whose values fit in int is promoted to int, also when unsigned.
   MSVC targets follow MSVC (dialect_msvc_like_bitfield_promotion): an unsigned bit-field stays unsigned. */
struct B
{
    unsigned x : 3;
    int s : 3;
    unsigned full : 32;
    bool b : 1;
    unsigned long long wide : 40;
} b;

static_assert(_Generic(b.x + 0u, unsigned int: 1, default: 0));
static_assert(_Generic(b.s + 0, int: 1, default: 0));
static_assert(_Generic(b.full + 0, unsigned int: 1, default: 0));
static_assert(_Generic(b.b + 0, int: 1, default: 0));
static_assert(_Generic(b.wide + 0, unsigned long long: 1, default: 0));

#ifdef _MSC_VER
static_assert(_Generic(b.x + 0, unsigned int: 1, default: 0));
static_assert(_Generic(+b.x, unsigned int: 1, default: 0));
#else
static_assert(_Generic(b.x + 0, int: 1, default: 0));
static_assert(_Generic(+b.x, int: 1, default: 0));

int f(void)
{
    b.x = 0;
    return b.x - 1 < 0; /* int arithmetic: -1 < 0, no "always false" warning */
}
#endif
