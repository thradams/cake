#pragma safety enable
#pragma flow limit 30

/* flow analysis stops with warning 97 when a function tracks too many objects,
   reports it once, and reports nothing after it */

/* 40 members, over the limit of 30 (array elements are tracked only when used, see array-elements-on-demand.c) */
struct big
{
    int m0;
    int m1;
    int m2;
    int m3;
    int m4;
    int m5;
    int m6;
    int m7;
    int m8;
    int m9;
    int m10;
    int m11;
    int m12;
    int m13;
    int m14;
    int m15;
    int m16;
    int m17;
    int m18;
    int m19;
    int m20;
    int m21;
    int m22;
    int m23;
    int m24;
    int m25;
    int m26;
    int m27;
    int m28;
    int m29;
    int m30;
    int m31;
    int m32;
    int m33;
    int m34;
    int m35;
    int m36;
    int m37;
    int m38;
    int m39;
};

static struct big g_big;

void fill(struct big* p);

void stops_once(int n)
{
    if (n > 0)
    {
        {
            fill(&g_big); //lint 97
        }
        g_big.m0 = 1;
    }

    int x;
    int y = x; /* not reported: analysis stopped above */
    (void)y;
}

/* the next function is analysed normally */
void analysed_again(void)
{
    int x;
    int y = x; //lint 30
    (void)y;
}
