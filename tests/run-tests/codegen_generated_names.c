/* generated names must not clash with user names or keywords (static decl of f was __cdecl, now __cake_f_decl) */
#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

int f(void)
{
    static int decl = 1;
    static int onst = 2;
    decl++;
    onst++;
    return decl + onst;
}

int g(void)
{
    /* same names as in f: hoisted as __cake_g_decl, __cake_g_onst */
    static int decl = 10;
    static int onst = 20;
    return decl + onst;
}

/* the static name_of_f of func takes __cake_func_name_of_f, the __func__ variable of name_of_f */
int func(void)
{
    static int name_of_f = 5;
    return name_of_f;
}

/* the static lock of atomic would be __cake_atomic_lock, the spin lock of the _Atomic helpers */
_Atomic int counter;
int atomic(void)
{
    static int lock = 3;
    counter++;
    return lock + counter;
}

const char* name_of_f(void)
{
    static int x = 0;
    x++;
    return __func__;
}

/* the function uses __func__ before the literal: the literal must declare its own variable */
int func_before_literal(void)
{
    const char* before = __func__;
    const char* literal_name = (static const char* (void)){ return __func__; }();
    const char* after = __func__;
    return strcmp(before, "func_before_literal") == 0 &&
           strcmp(after, "func_before_literal") == 0 &&
           literal_name != before;
}

int main(void)
{
    CHECK(f() == 5);
    CHECK(f() == 7);
    CHECK(g() == 30);
    CHECK(func() == 5);
    CHECK(atomic() == 4);
    CHECK(strcmp(name_of_f(), "name_of_f") == 0);
    CHECK(func_before_literal());

    static const char* dup_name(void) { return __func__; }
    CHECK(strcmp(dup_name(), "dup_name") == 0);

    const char* literal_name = (static const char* (void)){ return __func__; }();
    CHECK(literal_name != NULL);

    /* the literal used __func__ first: main must still get its own */
    CHECK(strcmp(__func__, "main") == 0);
    return failures;
}
