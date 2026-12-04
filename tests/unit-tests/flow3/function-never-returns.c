#pragma safety enable

/* a function whose every path ends in a noreturn call should be marked noreturn */

_Noreturn void die(int);

void never_returns(void)
{
    die(1);
} //lint 106

_Noreturn void already_marked(void)
{
    die(1);
}

[[noreturn]] void already_marked_attribute(void)
{
    die(1);
}

int some_path_returns(int x)
{
    if (x)
        return 1;
    die(1);
}

void ordinary(void)
{
}
