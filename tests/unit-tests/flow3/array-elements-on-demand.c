#pragma safety enable

#include <stdlib.h>

/* flow tracks an array element only when it is used: the others are the rest of the array, with no limit on the size */

#define M 1000000

void uninitialized_element(void)
{
    int a[M];
    a[3] = 1;
    compile_assert(a[3] == 1);
    int y = a[M - 1]; //lint 30
    (void)y;
}

void zero_filled(void)
{
    int a[M] = { [5] = 2 };
    compile_assert(a[5] == 2);
    compile_assert(a[0] == 0);
    compile_assert(a[M - 1] == 0);
}

void string_zero_filled(void)
{
    char s[M] = "ab";
    compile_assert(s[1] == 'b');
    compile_assert(s[2] == 0);
    compile_assert(s[M - 1] == 0);
}

void compound_literal(void)
{
    int* p = (int[M]){ [M - 1] = 8 };
    compile_assert(p[M - 1] == 8);
    compile_assert(p[3] == 0);
}

void unknown_index_write(int i)
{
    int a[M] = { 0 };
    a[i] = 1;
    compile_assert(a[7] == 0); //lint 67
}

void unknown_index_write_in_a_loop(int n)
{
    int a[M] = { 0 };
    for (int i = 0; i < n; i++)
    {
        a[i] = 2;
    }
    compile_assert(a[M - 1] == 0); //lint 67
}

void element_made_in_a_branch(int c)
{
    int a[M];
    if (c)
    {
        a[2] = 1;
    }
    else
    {
        a[2] = 2;
    }
    compile_assert(a[2] != 0);
    int z = a[9]; //lint 30
    (void)z;
}

void element_written_in_one_branch(int c)
{
    int a[M];
    if (c)
    {
        a[700000] = 1;
    }
    int y = a[700000]; //lint 30
    (void)y;
}

/* a[3] is made in the else branch: in the if branch it is the rest, that a[i] changed */
void element_made_after_the_other_branch(int c, int i)
{
    int a[M] = { 0 };
    if (c)
    {
        a[i] = 5;
    }
    else
    {
        a[3] = 1;
    }
    compile_assert(a[3] != 5); //lint 67
}

void fill(_Out int* p);
void use(const int* p);

void call_writes_every_element(void)
{
    int a[M];
    fill(a);
    int y = a[M - 1];
    (void)y;
}

void call_reads_uninitialized(void)
{
    int a[M];
    use(a); //lint 30
}

void two_dimensions(void)
{
    int m[1000][1000] = { 0 };
    m[999][999] = 5;
    compile_assert(m[999][999] == 5);
    compile_assert(m[999][998] == 0);
    compile_assert(m[0][0] == 0);
}

struct row
{
    int v[100];
};

void array_in_element(void)
{
    struct row rows[1000] = { 0 };
    rows[500].v[50] = 3;
    compile_assert(rows[500].v[50] == 3);
    compile_assert(rows[500].v[49] == 0);
    compile_assert(rows[999].v[99] == 0);
}

/* 1000 * 100 ints: tracking every element would stop the analysis (warning 97) and hide the uninitialized x */
void big_array_of_structs(int n)
{
    struct row rows[1000] = { 0 };
    rows[999].v[99] = 3;
    compile_assert(rows[999].v[99] == 3);
    int x;
    if (n > 0)
    {
        x = 1;
    }
    int y = x; //lint 30
    (void)y;
}

struct big
{
    int v[M];
    int n;
};

void struct_copy(void)
{
    static struct big s1 = { 0 };
    static struct big s2;
    s1.v[7] = 3;
    s2 = s1;
    compile_assert(s2.v[7] == 3);
    compile_assert(s2.v[8] == 0);
}

void parameter_array(int a[M])
{
    a[M - 1] = 4;
    compile_assert(a[M - 1] == 4);
}

int g[M];

void global_array(void)
{
    g[M - 1] = 1;
    compile_assert(g[M - 1] == 1);
}

void pointer_to_element(void)
{
    int a[M] = { 0 };
    int* p = a;
    compile_assert(p[0] == 0);
    p = p + (M - 1);
    compile_assert(*p == 0);
}

void pointer_into_the_middle(void)
{
    int a[2000] = { 0 };
    int* p = &a[1500];
    *p = 2;
    compile_assert(a[1500] == 2);
    compile_assert(p[1] == 0);
}

void owner_elements(void)
{
    char* _Owner a[1000] = { 0 };
    a[999] = malloc(1);
    free(a[999]);
}

void owner_element_leak(void)
{
    char* _Owner a[1000] = { 0 };
    a[999] = malloc(1);
} //lint 29
