#pragma safety enable

/* a call to a noreturn function as the last statement ends the function: no warning 98 */

_Noreturn void die(int);
[[noreturn]] void die2(int);

int keyword_noreturn(int x)
{
    if (x)
        return 1;
    die(1);
}

int attribute_noreturn(int x)
{
    if (x)
        return 1;
    die2(1);
}

int both_arms_end(int x)
{
    if (x)
        return 1;
    else
        die(1);
}

int falls_off_the_end(int x)
{
    if (x)
        return 1;
} //lint 98
