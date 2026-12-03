#pragma safety enable


char * _Notnull _Owner create();
void f(char * _Owner p);

int main()
{
    f(create());
}
