#pragma safety enable

typedef int T;

void func(T * _Notnull p);
void func_nullable(T * p);
void func2(int * a, int * _Notnull b);

void (*pf)(T * p) = func; //lint 54 incompatible types

/* ok: both _Notnull */
void (*pf_nn)(T * _Notnull p) = func;

/* _Notnull must match: pointer _Notnull, function nullable */
void (*pf_nn2)(T * _Notnull p) = func_nullable; //lint 54 incompatible types

/* ok: same nullability */
void (*pf_n)(T * p) = func_nullable;

/* second parameter */
void (*pf2)(int * a, int * b) = func2; //lint 54 incompatible types
void (*pf2_ok)(int * a, int * _Notnull b) = func2;

/* through a typedef of the function pointer */
typedef void (*callback)(T * p);
callback cb = func; //lint 54 incompatible types

struct S
{
    void (*f)(T * p);
};

void take(void (*f)(T * p));

void f(void)
{
    pf = func; //lint 54 incompatible types
    pf_nn = func;
    pf_nn = func_nullable; //lint 54 incompatible types

    struct S s = { 0 };
    s.f = func; //lint 54 incompatible types
    s.f = func_nullable;

    take(func); //lint 54 incompatible types
    take(func_nullable);
}
