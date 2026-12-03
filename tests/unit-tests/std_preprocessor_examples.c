/* Examples from the standard, C23 6.10.5 (macro replacement) */

#define COUNT(...) (sizeof((int[]){__VA_ARGS__}) / sizeof(int))

/* EXAMPLE: placemarkers in ## */
#define t(x, y, z) x ## y ## z
int j[] = { t(1, 2, 3), t(, 4, 5), t(6, , 7), t(8, 9, ),
            t(10, , ), t(, 11, ), t(, , 12), t(, , ) };
static_assert(sizeof j / sizeof j[0] == 7);
static_assert(t(1, 2, 3) == 123 && t(, 4, 5) == 45 && t(6, , 7) == 67 && t(8, 9, ) == 89);

/* EXAMPLE: # and ## */
#define str(s) # s
#define xstr(s) str(s)
#define INCFILE(n) vers ## n
#define glue(a, b) a ## b
#define xglue(a, b) glue(a, b)
#define HIGHLOW "hello"
#define LOW LOW ", world"
static_assert(sizeof(xstr(INCFILE(2).h)) == sizeof("vers2.h"));
static_assert(sizeof(glue(HIGH, LOW)) == sizeof("hello"));
static_assert(sizeof(xglue(HIGH, LOW)) == sizeof("hello, world"));
static_assert(sizeof(str(hello)) == 6 && sizeof(str()) == 1);
static_assert(sizeof(str( a   +   b )) == sizeof("a + b"));
static_assert(sizeof(str("a\n")) == sizeof("\"a\\n\""));
static_assert(sizeof(str('\'')) == sizeof("'\\''"));

/* EXAMPLE: # ## # makes ## */
#define hash_hash # ## #
#define mkstr(a) # a
#define in_between(a) mkstr(a)
#define join(c, d) in_between(c hash_hash d)
static_assert(sizeof(join(x, y)) == sizeof("x ## y"));
static_assert(join(x, y)[2] == '#' && join(x, y)[3] == '#');

/* EXAMPLE: rescanning */
#define x 3
#define f(a) f(x * (a))
#undef x
#define x 2
#define g f
#define w 0, 1
#define m(a) a(w)
#define q(x) x
#define r(x, y) x ## y
#define p() int
p() i[q()] = { q(1), r(2, 3), r(4, ), r(, 5), r(, ) };
static_assert(sizeof i / sizeof i[0] == 4);

/* EXAMPLE: variadic macros */
#define showlist(...) # __VA_ARGS__
static_assert(sizeof(showlist(The first, second, and third items.)) ==
              sizeof("The first, second, and third items."));

/* EXAMPLE: __VA_OPT__ */
#define F(...) COUNT(0 __VA_OPT__(,) __VA_ARGS__)
#define G(X, ...) COUNT(0, X __VA_OPT__(,) __VA_ARGS__)
#define EMP
static_assert(F(1, 2, 3) == 4);
static_assert(F() == 1);
static_assert(F(EMP) == 1);
static_assert(G(1, 2, 3) == 4);
static_assert(G(1, ) == 2);
static_assert(G(1) == 2);

#define H2(X, Y, ...) __VA_OPT__(X ## Y,) __VA_ARGS__
static_assert(COUNT(H2(1, 2, 3, 4)) == 3);
int h2[] = { H2(1, 2, 3, 4) };
static_assert(sizeof h2 / sizeof h2[0] == 3);

#define H3(X, ...) #__VA_OPT__(X##X X##X)
static_assert(sizeof(H3(, 0)) == 1);

#define H5A(...) __VA_OPT__()/**/__VA_OPT__()
#define H5B(X) a ## X ## b
#define H5C(X) H5B(X)
int H5C(H5A());
static_assert(_Generic(ab, int: 1, default: 0));

/* EXAMPLE: macro redefinition with the same token sequence is valid */
#define OBJ_LIKE (1-1)
#define OBJ_LIKE /* white space */ (1-1) /* other */
#define FUNC_LIKE(a) ( a )
#define FUNC_LIKE( a )( /* note the white space */ \
a /* other stuff on this line
*/ )
static_assert(OBJ_LIKE == 0 && FUNC_LIKE(1) == 1);
