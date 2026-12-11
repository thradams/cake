#pragma safety enable

struct S { int a; };
static const struct S zero_s = { 0 };

struct I { unsigned long long w[2]; };
static const struct I zero_i = { 0 };

/* p cannot point to a const object: only its own pointee is written */
void copy_scalar_member(_Out struct S* p)
{
    *p = zero_s;
}

void copy_array_member(_Out struct I* p)
{
    *p = zero_i;
}

void copy_then_fail(_Out struct I* p, int fail)
{
    *p = zero_i;
    if (fail)
    {
        return;
    }
    p->w[1] = 1;
}
