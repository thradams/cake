#pragma safety enable


void free( void* _Owner ptr);
_Uninitialized void* _Notnull _Owner malloc(int size);

int main()
{
    int* _Owner p = malloc(sizeof(int));
    if (p != 0)
    {
       free(p);     
    }
}
