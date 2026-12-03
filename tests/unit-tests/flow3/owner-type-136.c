#pragma safety enable


struct X { char  * _Notnull _Owner owner_variable;   };
char * _Notnull f(struct X *parameter) 
{
    return parameter->owner_variable;
}
