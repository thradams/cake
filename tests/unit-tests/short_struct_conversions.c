struct box { int type; int w, h; };
struct circle { int type; int r; };
struct other { int type; };
short struct shape { struct box; struct circle; };

int main(void)
{
    struct circle c = {0};
    struct other o = {0};
    struct shape* p = &c;
    struct circle* p_circle = (struct circle*) p;
    struct circle* p_implicit = p; //lint 2430
    struct shape* p_other = &o; //lint 2430
    struct other* p_cast_other = (struct other*) p; //lint 123
    struct shape* p_cast_up = (struct shape*) &o; //lint 123
    unsigned long n = sizeof(struct shape);
    return p_circle == 0 && p_implicit == 0 && p_other == 0 && p_cast_other == 0 && p_cast_up == 0 && n == 0;
}
