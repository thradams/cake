struct box { int type; int w, h; };
struct circle { int type; int r; };
struct triangle { int type; int a, b, c; };
struct label { int kind; };
struct wide_box { int type; int w; int extra; };
struct wide_circle { int type; int w; double d; };

short struct shape { struct box; struct circle; };
short struct any { struct shape; struct triangle; };
short struct wide { struct wide_box; struct wide_circle; };
short struct limited { struct shape; struct wide_box; };
short struct two { struct wide; struct box; };
short struct no_common { struct shape; struct label; }; //lint 2460

static_assert(sizeof(struct any) == sizeof(int));
static_assert(sizeof(struct wide) == 2 * sizeof(int));
static_assert(sizeof(struct limited) == sizeof(int));
static_assert(sizeof(struct two) == 2 * sizeof(int));

int main(void)
{
    struct box b = { 1, 2, 3 };
    struct label l = { 0 };
    struct shape* ps = &b;
    struct any* pa = ps;
    struct any* pa_box = &b;
    struct shape* ps_implicit = pa; //lint 2430
    struct shape* ps_cast = (struct shape*) pa;
    struct box* pb = (struct box*) pa;
    struct label* pl = (struct label*) pa; //lint 123
    struct any* pa_label = &l; //lint 2430
    struct two* pt = &b;
    int w = pt->w;
    int h = pt->h; //lint 720
    return pa->type + pa_box->type + ps_implicit->type + ps_cast->type + pb->w + pl->kind + pa_label->type + w + h;
}
