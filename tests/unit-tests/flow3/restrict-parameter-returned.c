#pragma safety enable

struct item { int value; struct item* _Notnull next; };

int* _Notnull same(int* restrict p)
{
    return p; //lint 102
}

int* _Notnull inside(struct item* restrict it)
{
    return &it->value; //lint 102
}

int* _Notnull through_copy(int* restrict p)
{
    int* q = p;
    return q; //lint 102
}

struct item* _Notnull next_of(struct item* restrict it)
{
    return it->next; /* another object */
}

int* _Notnull maybe(int* restrict p, int* other, int c)
{
    if (c)
    {
        return other;
    }
    return p; //lint 102
}
