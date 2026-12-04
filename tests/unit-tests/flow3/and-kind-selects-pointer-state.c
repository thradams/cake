#pragma safety enable

/* a member test and a pointer check combined with && : a later test of the member selects the pointer state of the same path */

_Noreturn void exit(int i);
enum kind { K_NONE, K_INT, K_DOUBLE };

struct X {
    enum kind kind;
    int* p1;
    double* p2;
};

/* Must NOT warn. */
void checked_if(struct X* x)
{
    if (x->kind == K_INT && x->p1 == 0) exit(1);
    if (x->kind == K_INT)
        *x->p1 = 1;
}

void checked_switch(struct X* x)
{
    if (x->kind == K_INT && x->p1 == 0) exit(1);
    switch (x->kind)
    {
        case K_INT: *x->p1 = 1; break;
        case K_DOUBLE: break;
        case K_NONE: break;
    }
}

/* Must warn: p2 was never checked. */
void unchecked(struct X* x)
{
    if (x->kind == K_INT && x->p1 == 0) exit(1);

    switch (x->kind)
    {
        case K_INT: *x->p1 = 1; break;
        case K_DOUBLE: *x->p2 = 1.0; break; //lint 33
        case K_NONE: break;
    }
}
