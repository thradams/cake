#pragma flow enable

/* without safety, a pointer parameter may be null: both branches are reachable */

int f(int* p)
{
    if (p)
    {
        return *p;
    }
    else
    {
        return 0;
    }
}

int h(int a[2])
{
    if (a)
    {
        return a[0];
    }
    else
    {
        return 0;
    }
}
