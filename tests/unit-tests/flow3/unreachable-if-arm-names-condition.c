/* warning 68 on the arm of an if that its condition never takes; the condition ends the path: no report */

_Noreturn int die(void);

void constant_condition(int* out)
{
    int a = 1;
    if (a == 2)
    {
        *out = 1; //lint 68
    }
    else
    {
        *out = 2;
    }
}

void pointer_condition(int* out)
{
    int* p = 0;
    if (p)
    {
        *out = 1; //lint 68
    }
}

void noreturn_in_the_condition(int* out, int v)
{
    if (v > 0 && die())
    {
        *out = 1; //lint 68
    }
    else
    {
        *out = 2;
    }
}

void the_condition_ends_the_path(int* out)
{
    if (die() == 1)
    {
        *out = 1;
    }
    else
    {
        *out = 2;
    }
}
