#pragma safety enable


_Uninitialized void* _Notnull _Owner malloc(unsigned size);
void free(void* _Owner ptr);


struct X {  char * _Notnull _Owner name; };
struct Y { struct X x; };

void f(struct Y * y, _Dtor struct X *  p) 
{
    free(y->x.name);
    y->x = *p; //lint 35 p->name may be null inside a _Dtor
}
