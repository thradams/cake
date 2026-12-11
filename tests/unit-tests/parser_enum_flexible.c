#ifdef _MSC_VER
/* warning 107: MSVC truncates the enumerators to int */
enum A { A = 11111111111L }; //lint 107
enum B { B = 11111111111L, C = -1 }; //lint 107
#else
enum A { A = 11111111111L };
enum B { B = 11111111111L, C = -1 };
#endif


#ifdef _MSC_VER
/* MSVC: the type is always int and the enumerators are cast to int */
static_assert(sizeof(enum A) == sizeof(int));
static_assert(sizeof(enum B) == sizeof(int));
static_assert(A == (int)11111111111L);
static_assert(B == (int)11111111111L);
#else
static_assert(_Generic(enum A, unsigned long: 1, default: 0));
static_assert(_Generic(enum B, signed long: 1, default: 0));
#endif
