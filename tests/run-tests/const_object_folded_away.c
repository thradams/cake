#include <stdio.h>

/*
   const/constexpr objects whose uses are replaced by the value are not
   generated; the others are. The values must be the same either way.
   See tests/unit-tests/const_object_folded_away.c.
*/

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

struct point { int x; int y; };

const int file_scope_const = 10;
extern const int file_scope_extern_const;
const int file_scope_extern_const = 20;

static int read_ptr(const int* p) { return *p; }
static int sum_array(const int a[3]) { return a[0] + a[1] + a[2]; }

static int folded(void)
{
    const int a = 1;
    constexpr int b = 2;
    const double d = 2.5;
    static const int c = 3;
    int arr[a + b];
    return a + b + (int) d + c + (int) (sizeof arr / sizeof arr[0]);
}

static int address_taken(void)
{
    const int a = 1;
    constexpr int b = 2;
    return read_ptr(&a) + read_ptr(&b);
}

static int not_constant(int i)
{
    const int a = i;
    return a;
}

static int with_volatile(void)
{
    const volatile int a = 7;
    return a;
}

static int with_struct(void)
{
    const struct point pt = { 1, 2 };
    constexpr struct point cpt = { 3, 4 };
    return pt.x + cpt.y;
}

static int with_array(void)
{
    const int arr[] = { 1, 2, 3 };
    constexpr int carr[] = { 4, 5, 6 };
    return arr[0] + carr[1] + sum_array(arr) + sum_array(carr);
}

static int with_extern(void)
{
    extern const int file_scope_extern_const;
    return file_scope_const + file_scope_extern_const;
}

static int selection_init(int i)
{
    int r = 0;
    if (const int a = 1; a == i)
    {
        r += a;
    }
    if (const int b = 2; b == i)
    {
        r += read_ptr(&b);
    }
    return r;
}

int main(void)
{
    CHECK(folded() == 1 + 2 + 2 + 3 + 3);
    CHECK(address_taken() == 3);
    CHECK(not_constant(5) == 5);
    CHECK(with_volatile() == 7);
    CHECK(with_struct() == 5);
    CHECK(with_array() == 1 + 5 + 6 + 15);
    CHECK(with_extern() == 30);
    CHECK(selection_init(1) == 1);
    CHECK(selection_init(2) == 2);
    CHECK(selection_init(3) == 0);
    return failures;
}
