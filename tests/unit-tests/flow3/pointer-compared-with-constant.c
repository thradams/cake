#pragma safety enable

/* a nonzero constant is never a pointer target: comparing with or initializing from (T*)10 must not follow address 10 */

struct X {
    int i;
};

void compare_equal(struct X* p)
{
    if (p == (struct X*)10)
    {
        return;
    }
    p->i = 1;
}

void compare_not_equal(struct X* p)
{
    if (p != (struct X*)10)
    {
        p->i = 1;
    }
}

void local_init(void)
{
    struct X* p = (struct X*)10;
    p->i = 1;
}

static struct X* const global_p = (struct X*)10;

void global_init(void)
{
    global_p->i = 1;
}

int main(void)
{
    struct X x = { 0 };
    compare_equal(&x);
    compare_not_equal(&x);
}
