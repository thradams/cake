/* Types of constants and expressions (C23 6.4.4, 6.3.1, 6.5) */

static_assert(_Generic('a', int: 1, default: 0));
static_assert(_Generic(u8'a', unsigned char: 1, default: 0));
static_assert(_Generic(U'a', unsigned int: 1, default: 0));
static_assert(_Generic(u8"a"[0], char: 1, default: 0));
static_assert(_Generic((short)1 + (short)1, int: 1, default: 0));
static_assert(_Generic(0x80000000, unsigned int: 1, default: 0));
static_assert(_Generic(0xFFFFFFFFFFFFFFFF, unsigned long: 1, unsigned long long: 1, default: 0));
static_assert(_Generic(1 ? (int*)0 : (void*)0, int*: 1, default: 0));
static_assert(_Generic(1 ? (int*)0 : 0, int*: 1, default: 0));
static_assert(_Generic(1 ? (const int*)0 : (volatile int*)0, const volatile int*: 1, default: 0));
static_assert(_Generic(1 ? (const int*)0 : (void*)0, const int*: 1, default: 0));
static_assert(_Generic(1 ? nullptr : (int*)0, int*: 1, default: 0));
static_assert(_Generic((char)1, char: 1, signed char: 2, unsigned char: 3) == 1);
static_assert(_Generic(+(char)1, int: 1, default: 0));
static_assert(_Generic(true, bool: 1, default: 0));
static_assert(_Generic(true + 0, int: 1, default: 0));
static_assert(_Generic("abc", char*: 1, default: 0));
static_assert(_Generic((const int)1, int: 1, default: 0));
static_assert(_Generic(1.0f + 1, float: 1, default: 0));
static_assert(_Generic(1.0 * 1.0f, double: 1, default: 0));
static_assert(_Generic(1.0L, long double: 1, default: 0));
static_assert(_Generic(0wb, _BitInt(2): 1, default: 0));
static_assert(_Generic(2wb, _BitInt(3): 1, default: 0));
static_assert(_Generic(0uwb, unsigned _BitInt(1): 1, default: 0));
static_assert(_Generic(1 << 2L, int: 1, default: 0));
static_assert(_Generic((unsigned char)1 << 1, int: 1, default: 0));
static_assert(_Generic(1L < 2, int: 1, default: 0));
static_assert(_Generic(!1.0, int: 1, default: 0));
static_assert(_Generic(nullptr, typeof(nullptr): 1, default: 0));

enum E { EA, EB };
static_assert(_Generic(EA, int: 1, default: 0));

enum F : unsigned char { FA };
static_assert(_Generic(FA, enum F: 1, default: 0));
static_assert(_Generic(FA + 0, int: 1, default: 0));

int arr[3];
static_assert(_Generic(arr, int*: 1, default: 0));
static_assert(_Generic(&arr, int(*)[3]: 1, default: 0));

int fn(void);
static_assert(_Generic(fn, int(*)(void): 1, default: 0));
static_assert(_Generic(typeof_unqual(const int), int: 1, default: 0));
