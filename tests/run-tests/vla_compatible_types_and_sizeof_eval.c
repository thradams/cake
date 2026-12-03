/*
   1. A pointer to a VLA (`int (*)[n]`) is compatible with a pointer to an
      array of constant size (`int (*)[4]`) (6.7.6.2p6). Subtraction,
      comparison and ?: between them used to be rejected as distinct
      pointer types.

   2. The operand of sizeof is evaluated when its type is a VLA
      (6.5.3.4p2): sizeof(*p++) advances p.
*/

#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

static int test_compatible(int n, int c)
{
    int buf[4][4] = { 0 };
    int (*p)[n] = buf;

    CHECK(p == buf);
    CHECK(!(p != buf));

    p++;
    CHECK(p - buf == 1);
    CHECK(p > buf);
    CHECK(buf < p);

    int (*q)[4] = c ? p : buf;
    CHECK(q == buf + 1);

    q = !c ? p : buf;
    CHECK(q == buf);
    return 0;
}

static int test_sizeof_eval(int n)
{
    int buf[4][4] = { 0 };
    int (*p)[n] = buf;

    unsigned long long s = sizeof(*p++);
    CHECK(s == 4 * sizeof(int));
    CHECK(p == (int (*)[n])(buf + 1));

    /* no side effect: nothing changes */
    s = sizeof(*p);
    CHECK(s == 4 * sizeof(int));
    CHECK(p == (int (*)[n])(buf + 1));

    /* not a VLA operand: not evaluated */
    int i = 0;
    s = sizeof(p[i++][0]);
    CHECK(s == sizeof(int));
    CHECK(i == 0);
    return 0;
}

int main(void)
{
    test_compatible(4, 1);
    test_sizeof_eval(4);
    return failures;
}
