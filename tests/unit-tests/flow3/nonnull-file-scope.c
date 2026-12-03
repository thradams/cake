/*
    _Notnull on file-scope variables: a value that may be null cannot be
    assigned to it. Inside a function its state is not known, so it is read
    as _Notnull says, even when the definition has no initializer (zero).
*/
#pragma safety enable

int x;
int* _Notnull g1;           /* zero at start: may become non-null later */
int* _Notnull g2 = &x;
int* _Notnull g3 = 0;       //lint 35
extern int* _Notnull g4;

int* maybe(void);

void f(void)
{
    *g1 = 1;   /* ok: read as _Notnull */
    *g2 = 1;
    *g4 = 1;
    g1 = &x;   /* ok */
    g2 = 0;    //lint 35
    g4 = maybe(); //lint 35
}
