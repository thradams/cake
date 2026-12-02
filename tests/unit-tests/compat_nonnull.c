/*
    _Nonnull is a qualifier: it restricts the values. Compatibility (flow.md A15):
    - parameter: what matters to the caller is _Opt. A parameter without _Opt already
      requires a non-null argument, so _Nonnull on it adds nothing for the caller.
    - result: the function may promise more (_Nonnull), never less.
    - below the top level: must match, unless the access is read only (const).
*/
#pragma safety enable

void f_plain(int* p);
void f_nonnull(int* _Nonnull p);
void f_opt(int* _Opt p);

int* r_plain(void);
int* _Nonnull r_nonnull(void);

void parameters(void)
{
    void (*a)(int* p) = f_nonnull;           /* ok: both require non-null */
    void (*b)(int* _Nonnull p) = f_plain;    /* ok */
    void (*c)(int* p) = f_opt;               /* ok: f_opt accepts more */
    void (*d)(int* _Opt p) = f_plain;        //lint 54
    void (*e)(int* _Opt p) = f_nonnull;      //lint 54
    (void)a; (void)b; (void)c; (void)d; (void)e;
}

void results(void)
{
    int* (*a)(void) = r_nonnull;             /* ok: promises more */
    int* _Nonnull (*b)(void) = r_plain;      //lint 54
    (void)a; (void)b;
}

struct S { int* m; int* _Nonnull n; };
int* g;
int* _Nonnull gn;

void pointer_to_pointer(struct S* s)
{
    int* _Nonnull* a = &s->m;                //lint 54
    int** b = &s->n;                         //lint 54
    int* _Nonnull* c = &s->n;                /* ok */
    int** d = &s->m;                         /* ok */
    int* _Nonnull const* e = &s->m;          //lint 54
    int* const* f = &s->n;                   /* ok: read only may forget _Nonnull */
    int* _Nonnull* h = &g;                   //lint 54
    int** i = &gn;                           //lint 54
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; (void)i;
}

void through(int* _Nonnull* pn, int** pp)
{
    int** x = pn;                            //lint 54
    int* _Nonnull* y = pp;                   //lint 54
    (void)x; (void)y;
}
