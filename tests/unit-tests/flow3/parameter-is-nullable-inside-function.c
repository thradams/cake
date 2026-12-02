/*
    A parameter without _Opt starts non-null (the caller must not pass null),
    but inside the function it is nullable, like a local: assigning null is ok.
*/
#pragma safety enable

struct X { int x; };

void f(struct X* p)
{
    p->x = 1;  /* ok: non-null at entry */
    p = 0;     /* ok: p is nullable */
    p->x = 2;  //lint 33
}

void caller(void)
{
    f(0);      //lint 35
}
