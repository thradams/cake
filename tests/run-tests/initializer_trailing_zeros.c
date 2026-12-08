/*
   File scope initializers: trailing zeros are omitted from the generated
   list (issue 562), but zeros before a designated value must stay, and a
   value that follows a nested object must not shift into it.
*/
#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

struct S { int a; int t[5]; int b; };
struct big { int t[2][5]; };
struct N { struct S s; int z; };

static const struct S s1 = { .t[2] = 7 };
static const struct S s2 = { .t[2] = 7, .b = 1 };
static const struct S s3 = { 0 };
static const struct big big_init = { { { 0 } } };
static const struct N n1 = { .s.t[1] = 3, .z = 9 };
int a[10] = { [5] = 1 };
int m[3][4] = { [1][2] = 5 };
int m2[3][4] = { [0][1] = 2, [2][3] = 8 };
int m3[3][4] = { [1] = { 4 } };

struct M { int x; int t[3][4]; int y; };
static const struct M sm1 = { .t[1][2] = 6 };
static const struct M sm2 = { .t[1][2] = 6, .y = 3 };
static const struct big big2 = { .t[0][4] = 1 };

struct S g;
struct big gb;
struct M gm;
struct N gn;

static int m_value(int i, int j, int vi, int vj, int v)
{
    return (i == vi && j == vj) ? v : 0;
}

static void check_s(const struct S* p, int t_index, int t_value, int b)
{
    CHECK(p->a == 0);
    for (int i = 0; i < 5; i++)
    {
        CHECK(p->t[i] == (i == t_index ? t_value : 0));
    }
    CHECK(p->b == b);
}

int main(void)
{
    g = s1;
    check_s(&g, 2, 7, 0);

    g = s2;
    check_s(&g, 2, 7, 1);

    g = s3;
    check_s(&g, -1, 0, 0);

    gb.t[1][4] = 42;
    gb = big_init;
    for (int i = 0; i < 2; i++)
    {
        for (int j = 0; j < 5; j++)
        {
            CHECK(gb.t[i][j] == 0);
        }
    }

    gn = n1;
    check_s(&gn.s, 1, 3, 0);
    CHECK(gn.z == 9);

    for (int i = 0; i < 10; i++)
    {
        CHECK(a[i] == (i == 5 ? 1 : 0));
    }

    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            CHECK(m[i][j] == (i == 1 && j == 2 ? 5 : 0));
        }
    }

    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            CHECK(m2[i][j] == m_value(i, j, 0, 1, 2) + m_value(i, j, 2, 3, 8));
            CHECK(m3[i][j] == m_value(i, j, 1, 0, 4));
        }
    }

    gm = sm1;
    CHECK(gm.x == 0 && gm.y == 0);
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            CHECK(gm.t[i][j] == m_value(i, j, 1, 2, 6));
        }
    }

    gm = sm2;
    CHECK(gm.x == 0 && gm.y == 3);
    for (int i = 0; i < 3; i++)
    {
        for (int j = 0; j < 4; j++)
        {
            CHECK(gm.t[i][j] == m_value(i, j, 1, 2, 6));
        }
    }

    gb = big2;
    for (int i = 0; i < 2; i++)
    {
        for (int j = 0; j < 5; j++)
        {
            CHECK(gb.t[i][j] == m_value(i, j, 0, 4, 1));
        }
    }

    return failures;
}
