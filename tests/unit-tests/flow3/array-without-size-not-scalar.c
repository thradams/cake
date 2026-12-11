#pragma safety enable

/* must not warn: the array is an address, not an uninitialized value */

int f1(int n)
{
    int v[n];
    v[0] = 1;
    if (v)
    {
        return v[0];
    }
    return 0;
}

int f2(void)
{
    int a[0];
    if (a)
    {
        return 1;
    }
    return 0;
}
