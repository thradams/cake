/* initializers of elements beyond index 1000 must not be dropped */

#define X10 1, 1, 1, 1, 1, 1, 1, 1, 1, 1
#define X100 X10, X10, X10, X10, X10, X10, X10, X10, X10, X10
#define X500 X100, X100, X100, X100, X100

void designators()
{
    constexpr int big[1500] = { 1, 2, [999] = 3, [1499] = 7 };
    static_assert(big[0] == 1);
    static_assert(big[1] == 2);
    static_assert(big[999] == 3);
    static_assert(big[1000] == 0);
    static_assert(big[1499] == 7);
}

void plain_list()
{
    /* no warning 62 (excess elements in initializer) */
    constexpr int big[1500] = { X500, X500, X500 };
    static_assert(big[0] == 1);
    static_assert(big[1000] == 1);
    static_assert(big[1499] == 1);
}

void plain_list_after_designator()
{
    constexpr int big[1500] = { [1200] = 5, 6 };
    static_assert(big[1200] == 5);
    static_assert(big[1201] == 6);
}

void struct_member()
{
    struct S { int a[1200]; int b; };
    constexpr struct S s = { .a[1100] = 4, .b = 9 };
    static_assert(s.a[1100] == 4);
    static_assert(s.b == 9);
}

/* only the elements that are set are stored */
#define M 1000000

void sparse()
{
    constexpr int huge[M] = { [M - 1] = 12 };
    static_assert(huge[M - 1] == 12);
    static_assert(huge[0] == 0);
    static_assert(huge[500000] == 0);
}

/* arrays without size store only the elements that are set too */
void unsized_arrays()
{
    constexpr int unsized[] = { [M - 1] = 5 };
    static_assert(sizeof unsized == M * sizeof(int));
    static_assert(unsized[M - 1] == 5);
    static_assert(unsized[10] == 0);

    constexpr int a[] = { [5] = 1, 2, [2] = 3, 4 };
    static_assert(sizeof a == 7 * sizeof(int));
    static_assert(a[0] == 0);
    static_assert(a[2] == 3);
    static_assert(a[3] == 4);
    static_assert(a[4] == 0);
    static_assert(a[5] == 1);
    static_assert(a[6] == 2);

    struct P { int x, y; };
    constexpr struct P p[] = { {1, 2}, [3] = {7, 8}, 9 };
    static_assert(sizeof p == 5 * sizeof(struct P));
    static_assert(p[0].y == 2);
    static_assert(p[2].x == 0);
    static_assert(p[3].y == 8);
    static_assert(p[4].x == 9);
}
