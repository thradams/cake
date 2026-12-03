#pragma safety enable


struct X {
  char * _Notnull _Owner name;
};

struct X f();
struct X f2()
{
    return f();
}
