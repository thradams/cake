#pragma safety enable

/*
    `y == c` narrows y on each path where c is a known constant, also when c
    has more than one value (one per path), not only when every path agrees.
    Inside the if, y is 1 or 2, so y != 3 holds.
*/

int unknown();

void one_constant(int y)
{
    int c = 1;
    if (y == c)
    {
        compile_assert(y != 3);
    }
}

void two_constants(int y)
{
    int c = 1;
    if (unknown())
    {
        c = 2;
    }

    if (y == c)
    {
        compile_assert(y != 3);
    }
}

void two_constants_on_the_left(int y)
{
    int c = 1;
    if (unknown())
    {
        c = 2;
    }

    if (c == y)
    {
        compile_assert(y != 3);
    }
}
