/* the prefix __cake_ is reserved for generated names: error 2420 in every namespace */

int __cake_v0; //lint 2420

void __cake_f(void); //lint 2420

typedef int __cake_t; //lint 2420

enum __cake_E { A }; //lint 2420

enum E { __cake_B }; //lint 2420

struct __cake_S { int x; }; //lint 2420

struct S2 { int __cake_m0; }; //lint 2420

void f(int __cake_p0) //lint 2420
{
    (void)__cake_p0;
__cake_L0: //lint 2420
    goto __cake_L0;
} //lint 106

int ok_name;
