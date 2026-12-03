/* Valid declarations, statements and expressions that must compile clean (C23 6.5, 6.7, 6.8) */

typedef int T;
typedef int T;
long long int unsigned ull;
int ext_arr[];
extern int a2[];
int a2[3];
int vla_proto(int n, int a[n][n]);
int vla_proto2(int n, int a[*][*]);
int st(int a[static 3]);
int f0(register int x);
int tent;
int tent;
int tent = 1;
struct S { int n; double d[]; };
struct S2 { struct { int a; }; union { int b; float c; }; } s2 = { .a = 1, .b = 2 };
struct P { int x, y; } pa[] = { [1].y = 2, [0] = { 1, 2 } };
int ar2[2][3] = { 1, 2, 3, 4 };
char str[] = "abc";
_Alignas(16) int al16;
alignas(int) char alc[4];
_Thread_local static int tl;
int (*pfa(void))[3];
int (*(*pfp)(int))(double);
void (*signal_(int sig, void (*func)(int)))(int);
int empty_init[3] = {};
struct S2 s2e = {};
auto ai = 1;
constexpr double cd = 1.5;
typeof(int[2]) ta;
typeof(1 + 1) tb;
int unnamed(int, int);
int unnamed_def(int, int) { return 0; }

static int fwd(void);
static int fwd(void) { return 0; }

int statements(int x)
{
    if (x == 98) goto L1;
L1:
    int y = x;
    switch (x)
    {
    case 1:
        int z = 2;
        (void)z;
        break;
    default:
    }
    {
        if (x == 99) goto L2;
    L2:
    }
    for (int i = 0, j = 0; i < 1; i++, j++) {}
    do; while (0);
    if (x) ; else ;
    goto L3;
L3:
    return y + fwd();
}

struct SA { int a[2]; } sv(void);

int expressions(int* p, void* vp, void (*fp)(void), int n)
{
    int x = 0;
    int* q = vp;
    vp = q;
    (x) = 1;
    int* r = &(int){1};
    (int){1} = 2;
    if (fp == 0 || fp == nullptr || p == (void*)0 || !p) {}
    x = sizeof x++;
    x = sizeof(int[n]);
    *&x = 1;
    p = &p[0];
    x = sv().a[0];
    x = 1 ? 2 : 3;
    x = p ? 1 : 0;
    void* vq = 1 ? p : vp;
    const int* cp = p;
    cp = 1 ? cp : p;
    x += x -= x *= 2;
    x = -x;
    x = +x;
    x = ~x;
    x = (char)x;
    double d = x;
    x = d;
    bool bb = 0.5;
    return x + (int)bb + *r + (vq != 0) + (cp != 0);
}
