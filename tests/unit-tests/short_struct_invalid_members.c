struct box { int type; int w, h; };
struct circle { int r; };
struct late;
short struct with_declarator { struct box; int x; }; //lint 2440
short struct with_union { struct box; union u; }; //lint 2440
short struct with_unknown { struct box; struct unknown; }; //lint 2450
short struct with_forward { struct box; struct late; }; //lint 2450
short struct without_common { struct box; struct circle; }; //lint 2460
short struct valid { struct box; };
struct late { int type; };
short struct now_known { struct box; struct late; };

int main(void)
{
    struct box b = {0};
    struct now_known* p = &b;
    return p == 0;
}
