#pragma safety enable

/* //lint after the closing parenthesis of a for header applies to the header, like while and if */

void for_with_declaration(void)
{
    int* p = 0;
    for (int i = 0; i < *p; i++) //lint 33
    {
    }
}

void for_with_expression(void)
{
    int* p = 0;
    int i;
    for (i = 0; i < *p; i++) //lint 33
    {
    }
}
