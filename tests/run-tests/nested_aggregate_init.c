#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

struct s { int a[2]; const char* name; };
struct s t[2] = { { { 1, 2 }, "one" }, { { 3, 4 }, "two" } };

struct v { int a[2]; int b, c, d; };
struct v v[2] = { { { 1 }, 5, 6, 7 } };

struct inner { int x, y; };
struct outer { struct inner i; int z; };
struct outer o[2] = { { { 1 }, 2 }, { { 3, 4 }, 5 } };

union u { int i; char c; };
struct with_union { union u un; int k; };
struct with_union wu[2] = { { { 1 }, 2 } };

struct outer2 { struct v i[2]; int z; };
constexpr struct outer2 gco = { { { { 1 }, 2 } }, 3 };
struct outer2 gco2 = gco;

static const char ct[4] = { 1, 2, 3, 0 };

int main(void)
{
    char d[4] = { 0 };
    const char local[2] = { 7, 8 };

    constexpr struct v cv = { { 1 }, 5, 6, 7 };
    struct v cv2 = cv;
    constexpr struct outer co = { { 1 }, 2 };
    struct outer co2 = co;
    static struct v sv[2] = { { { 1 }, 5, 6, 7 } };
    struct v av[2] = { { { 1 }, 5, 6, 7 } };

    CHECK(t[0].a[0] == 1 && t[0].a[1] == 2 && strcmp(t[0].name, "one") == 0);
    CHECK(t[1].a[0] == 3 && t[1].a[1] == 4 && strcmp(t[1].name, "two") == 0);
    CHECK(v[0].a[0] == 1 && v[0].a[1] == 0 && v[0].b == 5 && v[0].c == 6 && v[0].d == 7);
    CHECK(v[1].a[0] == 0 && v[1].b == 0 && v[1].d == 0);
    CHECK(o[0].i.x == 1 && o[0].i.y == 0 && o[0].z == 2);
    CHECK(o[1].i.x == 3 && o[1].i.y == 4 && o[1].z == 5);
    CHECK(wu[0].un.i == 1 && wu[0].k == 2 && wu[1].k == 0);
    CHECK(cv2.a[0] == 1 && cv2.a[1] == 0 && cv2.b == 5 && cv2.d == 7);
    CHECK(co2.i.x == 1 && co2.i.y == 0 && co2.z == 2);
    CHECK(sv[0].b == 5 && sv[0].d == 7 && sv[1].b == 0);
    CHECK(gco2.i[0].a[0] == 1 && gco2.i[0].a[1] == 0 && gco2.i[0].b == 2 && gco2.i[1].b == 0 && gco2.z == 3);
    CHECK(av[0].a[0] == 1 && av[0].b == 5 && av[0].d == 7 && av[1].b == 0);

    (void) memcpy(d, (void*) ct, 4);
    CHECK(d[0] == 1 && d[1] == 2 && d[2] == 3 && d[3] == 0);
    (void) memcpy(d, (void*) local, 2);
    CHECK(d[0] == 7 && d[1] == 8);
    CHECK((const char*) ct == &ct[0]);
    CHECK((_Bool) ct);
    CHECK(!ct == 0);
    CHECK((ct == 0) == 0);
    CHECK((ct ? 1 : 2) == 1);
    CHECK((ct && 1) == 1);
    return failures;
}
