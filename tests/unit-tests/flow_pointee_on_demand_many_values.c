#pragma safety enable

struct X { int* p; int i; };
void use(struct X* x);

void two_values(struct X* x, struct X* y, int c)
{
    if (c) { x = y; }
    x->p = 0;
    *x->p = 1; //lint 33
}

void two_values_tested(struct X* x, struct X* y, int c)
{
    if (c) { x = y; }
    if (x->p)
    {
        if (c) { *x->p = 1; } else { *x->p = 2; }
    }
}

void through_ref(struct X* _Notnull* pp, int c)
{
    if (c) { (*pp)->p = 0; }
    else { (*pp)->p = 0; }
    *(*pp)->p = 1; //lint 33
}

void through_ref_two_targets(struct X* _Notnull* pp, struct X* _Notnull* qq, int c)
{
    struct X* _Notnull* r = pp;
    if (c) { r = qq; }
    (*r)->p = 0;
    *(*r)->p = 1; //lint 33
}

void argument_two_values(struct X* x, struct X* y, int c)
{
    if (c) { x = y; }
    use(x);
    x->p = 0;
    *x->p = 1; //lint 33
}

void argument_then_tested(struct X* x, struct X* y, int c)
{
    if (c) { x = y; }
    use(x);
    if (x->p)
    {
        *x->p = 1;
    }
}
