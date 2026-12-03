/*
    _Notnull is a qualifier: it restricts the values. Compatibility (flow.md A15):
    - parameter: the function may add _Opt; _Notnull must match exactly.
    - result: the function may promise more (_Notnull), never less.
    - below the top level: must match, unless the access is read only (const).
*/
#pragma safety enable

void f_plain(int* p);
void f_nonnull(int* _Notnull p);
void f_opt(int* _Opt p);

int* r_plain(void);
int* _Notnull r_nonnull(void);

void parameters(void)
{
    void (*a)(int* p) = f_nonnull;           //lint 54 _Notnull must match
    void (*b)(int* _Notnull p) = f_plain;    //lint 54 _Notnull must match
    void (*c)(int* p) = f_opt;               /* ok: f_opt accepts more */
    void (*d)(int* _Opt p) = f_plain;        //lint 54
    void (*e)(int* _Opt p) = f_nonnull;      //lint 54
    (void)a; (void)b; (void)c; (void)d; (void)e;
}

void results(void)
{
    int* (*a)(void) = r_nonnull;             /* ok: promises more */
    int* _Notnull (*b)(void) = r_plain;      //lint 54
    (void)a; (void)b;
}

struct S { int* m; int* _Notnull n; };
int* g;
int* _Notnull gn;

void pointer_to_pointer(struct S* s)
{
    int* _Notnull* a = &s->m;                //lint 54
    int** b = &s->n;                         //lint 54
    int* _Notnull* c = &s->n;                /* ok */
    int** d = &s->m;                         /* ok */
    int* _Notnull const* e = &s->m;          //lint 54
    int* const* f = &s->n;                   /* ok: read only may forget _Notnull */
    int* _Notnull* h = &g;                   //lint 54
    int** i = &gn;                           //lint 54
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)h; (void)i;
}

void through(int* _Notnull* pn, int** pp)
{
    int** x = pn;                            //lint 54
    int* _Notnull* y = pp;                   //lint 54
    (void)x; (void)y;
}
