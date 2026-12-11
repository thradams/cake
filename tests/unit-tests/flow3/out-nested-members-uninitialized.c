#pragma safety enable

struct T { int a[2]; };
struct U { int x, y; };
struct V { struct U u; int z; };
struct W { struct T t[2]; };

/* must not warn: every member is set on every path */

void array_all(_Out struct T* p, int c)
{
    p->a[0] = 1;
    p->a[1] = 0;
    if (c)
    {
        p->a[1] = 1;
    }
}

void nested_all(_Out struct V* p, int c)
{
    p->u.x = 1;
    p->z = 1;
    if (c)
    {
        p->u.y = 1;
    }
    else
    {
        p->u.y = 2;
    }
}

/* must warn: possibly not initialized */

void array_one_path(_Out struct T* p, int c)
{
    p->a[0] = 1;
    if (c)
    {
        p->a[1] = 1;
    }
} //lint 71

void array_one_path_first(_Out struct T* p, int c)
{
    if (c)
    {
        p->a[1] = 1;
    }
    p->a[0] = 1;
} //lint 71

void nested_one_path(_Out struct V* p, int c)
{
    p->u.x = 1;
    p->z = 1;
    if (c)
    {
        p->u.y = 1;
    }
} //lint 71

void nested_array_one_path(_Out struct W* p, int c)
{
    p->t[0].a[0] = 1;
    p->t[0].a[1] = 1;
    p->t[1].a[0] = 1;
    if (c)
    {
        p->t[1].a[1] = 1;
    }
} //lint 71

/* must warn: never initialized */

void nested_never(_Out struct V* p)
{
    p->u.x = 1;
    p->z = 1;
} //lint 71
