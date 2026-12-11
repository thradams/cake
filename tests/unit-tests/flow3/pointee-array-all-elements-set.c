#pragma safety enable

#include <stdlib.h>

struct T { int a[2]; };
struct W { struct T t[2]; };
void use_t(const struct T* p);
void use_w(const struct W* p);

/* must not warn: every element is set through the pointer */

void out_all(_Out struct T* p)
{
    p->a[0] = 1;
    p->a[1] = 2;
}

void heap_all(void)
{
    struct T* _Owner p = malloc(sizeof(struct T));
    if (p)
    {
        p->a[1] = 1;
        p->a[0] = 1;
        use_t(p);
        free(p);
    }
}

void stack_through_pointer(void)
{
    struct T t;
    struct T* p = &t; //lint 30 (address of uninitialized t)
    p->a[0] = 1;
    p->a[1] = 1;
    use_t(p);
    use_t(&t);
}

void out_nested(_Out struct W* p)
{
    p->t[0].a[0] = 1;
    p->t[0].a[1] = 1;
    p->t[1].a[0] = 1;
    p->t[1].a[1] = 1;
}

/* must warn: one element is not set */

void out_missing(_Out struct T* p)
{
    p->a[0] = 1;
} //lint 71

void heap_missing(void)
{
    struct T* _Owner p = malloc(sizeof(struct T));
    if (p)
    {
        p->a[0] = 1;
        use_t(p); //lint 30
        free(p);
    }
}

void out_nested_missing(_Out struct W* p)
{
    p->t[0].a[0] = 1;
    p->t[0].a[1] = 1;
    p->t[1].a[0] = 1;
} //lint 71
