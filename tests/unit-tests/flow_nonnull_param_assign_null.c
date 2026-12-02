#pragma safety enable

struct point { int x; };

void f(struct point* _Nonnull p)
{
    p->x = 1;
    p = 0; //lint 35
}

void g(struct point* _Opt p)
{
    p = 0; /* ok: _Opt accepts null */
}

void h(struct point* _Nonnull * p)
{
    *p = 0; //lint 35
}

void i(struct point* p)
{
    p = 0; /* ok: no _Nonnull */
}
