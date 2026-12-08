/*
   A local const/constexpr arithmetic object whose every use is replaced by
   its value is not generated (STORAGE_SPECIFIER_ODR_USED is not set).
   Any use that needs the object (&x, volatile, _Atomic, non-constant value)
   keeps the declaration.
*/

void use_int(int i);
void use_ptr(const int* p);
void use_array(const int a[3]);

void folded(void)
{
    const int a = 1;
    constexpr int b = 2;
    const double d = 2.5;
    int arr[a + b];
    use_int(a + b);
    use_int((int) d);
    use_int(sizeof arr);
    static_assert(b == 2);

    /* static locals are generated on demand: a folded use generates nothing */
    static const int c = 3;
    use_int(c);
}

void kept_address_taken(void)
{
    const int a = 1;
    constexpr int b = 2;
    use_ptr(&a);
    use_ptr(&b);
}

void kept_volatile(void)
{
    const volatile int a = 1;
    use_int(a);
}

void kept_not_constant(int i)
{
    const int a = i;
    use_int(a);
}

void kept_pointer(void)
{
    constexpr int* p = nullptr;
    use_ptr(p);
}

struct point { int x; int y; };

void kept_struct(void)
{
    const struct point pt = { 1, 2 };
    constexpr struct point cpt = { 3, 4 };
    use_int(pt.x);
    use_int(cpt.y);
}

void kept_array(void)
{
    const int arr[] = { 1, 2, 3 };
    constexpr int carr[] = { 4, 5, 6 };
    use_int(arr[0]);
    use_int(carr[1]);
    use_array(arr);
    use_array(carr);
}

const int file_scope_const = 1;
extern const int file_scope_extern_const;
extern const int file_scope_extern_const_init = 2;

void kept_extern(void)
{
    extern const int block_extern_const;
    use_int(file_scope_const);
    use_int(file_scope_extern_const);
    use_int(file_scope_extern_const_init);
    use_int(block_extern_const);
}

void selection_init(int i)
{
    if (const int a = 1; a == i)
    {
        use_int(a);
    }

    if (const int b = 1; b == i)
    {
        use_ptr(&b);
    }
}
