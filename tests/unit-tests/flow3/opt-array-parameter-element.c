#pragma safety enable

int g(char* s, int n, const char* argv[]);

void f(char* s)
{
    const char* argv[100] = { 0 };
    g(s, 10, argv); /* ok: the elements of argv are nullable */
}
