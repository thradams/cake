/* C23 6.10.5.2: # followed by __VA_OPT__(content) stringifies the replaced content */

/* standard example: X is empty, so the content gives only placemarkers and the result is "" */
#define H3(X, ...) #__VA_OPT__(X##X X##X)
static_assert(sizeof(H3(, 0)) == 1);

/* with variable arguments, the content is stringified */
#define S1(...) #__VA_OPT__(a b)
static_assert(sizeof(S1(1)) == sizeof("a b"));
static_assert(sizeof(S1()) == 1);

/* parameters inside the content are replaced first */
#define S2(X, ...) #__VA_OPT__(X X)
static_assert(sizeof(S2(x, 1)) == sizeof("x x"));

#define S3(...) #__VA_OPT__(__VA_ARGS__)
static_assert(sizeof(S3(1, 2)) == sizeof("1, 2"));

/* ## inside the content is applied before #: H3 with an argument gives "aa aa" */
static_assert(sizeof(H3(a, 0)) == sizeof("aa aa"));

/* " and \ of a literal inside the content are escaped */
#define S4(...) #__VA_OPT__("q\n")
static_assert(sizeof(S4(1)) == sizeof("\"q\\n\""));
