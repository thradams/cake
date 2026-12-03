#pragma safety enable

void tested(int* _Notnull* _Opt p)
{
    if (p)
    {
        **p = 1; /* ok: *p is _Notnull */
    }
}

void tested_copy(int* _Notnull* _Opt p)
{
    if (p)
    {
        int* _Notnull t = *p; /* ok */
        (void)t;
    }
}

void early_return(int* _Notnull* _Opt p)
{
    if (!p)
    {
        return;
    }
    **p = 1; /* ok */
}

void store_null(int* _Notnull* _Opt p)
{
    if (p)
    {
        *p = 0; //lint 35
    }
}

void not_tested(int* _Notnull* _Opt p)
{
    **p = 1; //lint 33
}

void nullable_pointee(int** _Opt p)
{
    if (p)
    {
        **p = 1; //lint 33
    }
}

void nullable_pointee_tested(int** _Opt p)
{
    if (p && *p)
    {
        **p = 1; /* ok */
    }
}

void nullable_pointee_store_null(int** _Opt p)
{
    if (p)
    {
        *p = 0; /* ok: *p is nullable */
    }
}
