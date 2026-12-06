struct box { int type; int w, h; };
struct circle { int type; int r; };
short struct shape { struct box; struct circle; };

int by_value(struct shape s) { //lint 2470
    return s.type;
}

int main(void)
{
    struct circle c = {1, 2};
    struct shape* p = &c;
    struct shape s = {0};
    unsigned long n = sizeof(struct shape);
    int t = p->type;
    int u = s.type;
    int bad = p->r; //lint 720
    struct shape copy = s; //lint 2470
    s.type = 3;
    return n + t + u + bad + copy.type;
}
