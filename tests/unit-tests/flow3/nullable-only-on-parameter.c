#pragma safety enable

/*
    _Opt is accepted only on the top level of a parameter (error 2410):
    every other pointer is already nullable. _Notnull is accepted everywhere.
*/

struct X
{
    int* _Opt p; //lint 2410
    int* _Notnull q;
    int* _Opt* pp; //lint 2410
};

int* _Opt f(void); //lint 2410
int* _Notnull g(void);
void h(int* _Notnull p);
void k(int* _Opt p);
void k2(int* _Opt* pp); //lint 2410
void k3(int (* _Opt fp)(void));
void k4(int* (* _Opt fp)(void));
void k5(int a[_Opt 2]);
void k6(int* _Opt a[2]); //lint 2410

void use(int* p)
{
    int* _Opt a = p; //lint 2410
    int* _Notnull c = p;
}

void x_destroy(_Opt _Dtor struct X* p); //lint 2410

/* more positions */
typedef int* _Opt POPT; //lint 2410
int* _Opt global_opt; //lint 2410
void m1(int* _Opt);                      /* abstract parameter */
void m2(int _Opt x); //lint 2410
void m3(void (*cb)(int* _Opt p));        /* parameter of a function pointer parameter */
void m4(int* _Opt (*cb)(void)); //lint 2410
void m5(int* const _Opt p);
void m6(int* _Opt const p);
struct Y { void (*cb)(int* _Opt p); };   /* parameter of a function pointer member */
void m7(int a[_Opt]);
void m8(int a[static _Opt 2]);
void m9(int* _Opt p) { (void)p; }        /* function definition */

void m10(void* p)
{
    int n = sizeof(int* _Opt); //lint 2410
    void* q = (void* _Opt)p; //lint 2400 61
    (void)n; (void)q;
}

/* a pointer typedef: _Opt in the specifiers qualifies the parameter itself */
typedef int* PINT;
void m11(PINT _Opt p);
void m12(_Opt PINT p);
void m13(PINT p);

void m14(void)
{
    m11(0);
    m12(0);
    m13(0); //lint 35
}
