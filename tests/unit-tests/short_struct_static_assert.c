struct a { int type; int w; };
struct b { int type; float r; };

short struct s {
    static_assert(1);
    struct a;
    struct b;
};

static_assert(sizeof(struct s) == sizeof(int));

int main(void)
{
    struct a v = {0};
    struct s* p = &v;
    return p->type;
}
