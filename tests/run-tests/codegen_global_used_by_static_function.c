#include <stdio.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

/* a static function is emitted where it is first used, so the globals it uses are generated on demand before it: they must not be generated twice */

static int g(void);

int f(void)
{
    return g();
}

int flag = 5;

static int g(void)
{
    int old = flag;
    flag = 1;
    return old;
}

/* tentative definition used by the static function, initializer only in a later definition */

static int h(void);

int call_h(void)
{
    return h();
}

int tentative;

static int h(void)
{
    return tentative;
}

int tentative = 7;

/* extern declaration used by the static function, defined later */

static int k(void);

int call_k(void)
{
    return k();
}

extern int declared;

static int k(void)
{
    return declared;
}

int declared = 9;

/* static used before its definition with initializer */

static int late;

int read_late(void)
{
    return late;
}

static int late = 3;

/* static or inline prototype, definition without it: the function must be generated once */

static int plain(void);

int call_plain(void)
{
    return plain();
}

int plain(void)
{
    return 11;
}

inline int plain_inline(void);

int call_plain_inline(void)
{
    return plain_inline();
}

int plain_inline(void)
{
    return 13;
}

/* extern with initializer is a definition, also when it is used only through an earlier declaration */

extern int exported;

int read_exported(void)
{
    return exported;
}

extern int exported = 17;

int main(void)
{
    CHECK(f() == 5);
    CHECK(flag == 1);
    CHECK(call_h() == 7);
    CHECK(call_k() == 9);
    CHECK(read_late() == 3);
    CHECK(call_plain() == 11);
    CHECK(call_plain_inline() == 13);
    CHECK(read_exported() == 17);
    return failures;
}
