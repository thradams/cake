/* Integer and floating constant expressions (C23 6.6, 6.4.4) */

static_assert(-1 / 2 == 0);
static_assert(-7 % 3 == -1);
static_assert((unsigned char)300 == 44);
static_assert((-1 < 0u) == 0);
static_assert((1 ? 2 : (1 / 0)) == 2);
static_assert((0 && (1 / 0)) == 0);
static_assert(sizeof(int[3]) == 3 * sizeof(int));
static_assert(sizeof 'a' == sizeof(int));
static_assert(sizeof(u8"a") == 2);
static_assert(sizeof(U"ab") == 3 * sizeof(U'a'));
static_assert((int)2.9 == 2);
static_assert((int)-2.9 == -2);
static_assert(0x1p-1 == 0.5);
static_assert(0x1.8p+1 == 3.0);
static_assert(0x1.p0 == 1.0);
static_assert(.5 == 0.5 && 5. == 5.0 && 1e+1 == 10);
static_assert('\x41' == 65);
static_assert(sizeof("a" "b") == 3);
static_assert(sizeof(u8"a" "b") == 3);
static_assert(010 == 8 && 0x10 == 16 && 0b10 == 2);
static_assert(18446744073709551615u == 0xFFFFFFFFFFFFFFFF);
static_assert(9223372036854775807 > 0);
static_assert((-9223372036854775807 - 1) < 0);
static_assert(~0u == 0xFFFFFFFFu);
static_assert((signed char)-1 < 0);
static_assert(1.0f == 1.0);
static_assert((bool)0.5 == 1);
static_assert((bool)2 == 1);
static_assert(sizeof(bool) == 1);
static_assert(3 ?: 4);

constexpr int K = 3;
int karr[K];
static_assert(sizeof karr == 3 * sizeof(int));

enum { EX = sizeof(int) * 2 };
static_assert(EX == 2 * sizeof(int));
