struct box { int type; int w; };
struct circle { int type; int r; };

/* the forward declaration is a plain struct */
struct shape;
int area(const struct shape* p);
struct holder { struct shape* p; };

short struct shape { struct box; struct circle; };

/* 'short' only in the definition */
short struct other; //lint 2480
void use(short struct shape* p); //lint 2480

int area(const struct shape* p)
{
    return p->type;
}

int main(void)
{
    struct box b = { 1, 2 };
    struct shape* p = &b;
    return area(p);
}
