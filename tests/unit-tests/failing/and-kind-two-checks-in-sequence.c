#pragma safety enable

/* two member checks in sequence: the second && re-tags the values of the first pointer and its correlation with kind is lost (a value keeps only two path references) */

_Noreturn void exit(int i);
enum kind { K_NONE, K_INT, K_DOUBLE };

struct X {
    enum kind kind;
    int* p1;
    double* p2;
};

/* Must NOT warn. */
void checked(struct X* x)
{
    if (x->kind == K_INT && x->p1 == 0) exit(1);
    if (x->kind == K_DOUBLE && x->p2 == 0) exit(1);

    switch (x->kind)
    {
        case K_INT: *x->p1 = 1; break;
        case K_DOUBLE: *x->p2 = 1.0; break;
        case K_NONE: break;
    }
}
