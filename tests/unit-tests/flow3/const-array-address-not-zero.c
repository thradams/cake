#pragma safety enable

static const char t[2] = { 1, 2 };
constexpr int ct[2] = { 3, 4 };

/* must not warn: the array is an address, not 0 */

int f1(void)
{
    if (t)
    {
        return 1;
    }
    return 0;
}

int f2(void)
{
    if (t == 0)
    {
        return 1;
    }
    return 2;
}

int f3(void)
{
    if (ct)
    {
        return ct[1];
    }
    return 0;
}
