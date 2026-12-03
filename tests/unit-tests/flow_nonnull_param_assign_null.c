#pragma safety enable

struct point { int x; };

void f(struct point* _Notnull p)
{
    p->x = 1;
    p = 0; //lint 35
}

void g(struct point* _Opt p)
{
    p = 0; /* ok: _Opt accepts null */
}

void h(struct point* _Notnull * p)
{
    *p = 0; //lint 35
}

void i(struct point* p)
{
    p = 0; /* ok: no _Notnull */
}

void takes_pointer_to_nonnull(int* _Notnull* p);

void caller(void)
{
    takes_pointer_to_nonnull(0); //lint 35
}
