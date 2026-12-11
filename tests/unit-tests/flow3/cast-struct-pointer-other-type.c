/* a pointer cast to another struct type reads members with the target layout: no false warning 68 */

struct A { void (*f)(void); };
struct B { int n; };

void f(struct A* a, int* out)
{
    struct B* b = (struct B*) a;
    if (b->n == 10)
    {
        *out = 1;
    }
}
