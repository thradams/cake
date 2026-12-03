/* C23 switch statement (constraint): a switch shall not jump into the scope of a variably modified type */
void f(int n, int k)
{
    switch (k)
    {
        int a[n];
    case 1: // Error: jumps into the scope of a
        a[0] = 1;
    }
}
