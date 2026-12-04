#pragma safety enable

/* two _Out parameters of the same type are distinct objects: writing one does not write the other, and each must be initialized */

void both_written(_Out int* x, _Out int* y)
{
    *x = 0;
    *y = 0;
}

void chained_assignment(_Out int* a, _Out int* b)
{
    *a = *b = 0;
}

void second_written_first(_Out int* x, _Out int* y)
{
    *y = 0;
    *x = 0;
}

void three_written(_Out int* x, _Out int* y, _Out int* z)
{
    *x = 0;
    *y = 0;
    *z = 0;
}

void out_after_plain(int* y, _Out int* x)
{
    *x = 0;
    *y = 0;
}

void second_not_written(_Out int* x, _Out int* y)
{
    *x = 0;
} //lint 71 _Out parameter 'y' is never initialized
