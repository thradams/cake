struct X;
struct Y { int i; };

void f(struct X* p, struct X* q, int (*pa)[], void* pv, struct Y* py)
{
    struct X* p1 = p + 1; //lint 740
    struct X* p2 = 1 + p; //lint 740
    struct X* p3 = p - 1; //lint 740
    long d = p - q; //lint 740
    p++; //lint 740
    --p; //lint 740
    p += 2; //lint 740
    int (*pa1)[] = pa + 1; //lint 740

    /* ok: complete types, and void* as an extension */
    struct Y* py1 = py + 1;
    char* pv1 = (char*) (pv + 1);
    (void) p1; (void) p2; (void) p3; (void) d; (void) pa1; (void) py1; (void) pv1;
}

int main(void) { return 0; }
