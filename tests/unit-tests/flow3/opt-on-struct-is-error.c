#pragma safety enable

/* _Opt on a struct is error 2410 everywhere: _Opt is accepted only on a pointer parameter */

struct X
{
    char* _Notnull p;
};

void by_value(_Opt struct X x) //lint 2410
{
    (void)x;
}

void through_pointee(_Opt struct X* p) { (void)p; } //lint 2410

void local(void)
{
    _Opt struct X x = { 0 }; //lint 2410
    (void)x;
}
