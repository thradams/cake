struct box { int type; int w, h; };
struct circle { int type; int r; };
struct triangle { int type; int a; };
short struct shape { struct box; struct circle; };

int f(const short struct { struct box; struct circle; } * p)
{
    return p->type;
}

int main(void)
{
    struct box b = { 1, 2, 3 };
    struct circle c = { 2, 1 };
    struct triangle t = { 3, 4 };
    struct shape* ps = &b;
    int r = f(&b) + f(&c);
    r += f(&t); //lint 2430
    r += f(ps); //lint 2430
    short struct { struct circle; struct box; } * p_other_order = ps; //lint 2430
    return r + (p_other_order != 0);
}
