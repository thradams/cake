#pragma safety enable

void f_nn(int* _Notnull p) { *p = 1; }
void f_ptr(int* p) { if (p) { *p = 1; } }

int main(void)
{
    int x = 0;

    /* match: ok */
    void (*pf5)(int* _Notnull p) = f_nn;
    void (*pf6)(int* p) = f_ptr;
    pf5(&x);
    pf6(0); //lint 35 int* p is not _Opt

    /* mismatch */
    void (*pf3)(int* p) = f_nn; //lint 54 incompatible types
    void (*pf4)(int* _Notnull p) = f_ptr; //lint 54 incompatible types
    pf3(0); //lint 35 int* p is not _Opt
    pf4(&x);
}
