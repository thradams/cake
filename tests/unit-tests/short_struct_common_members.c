struct a { int type; int w; };
struct same_name_type { int type; float r; };
struct other_name { int kind; int w; };
struct other_type { long type; int w; };
struct other_qualifier { const int type; int w; };

short struct ok { struct a; struct same_name_type; };
short struct name_differs { struct a; struct other_name; }; //lint 2460
short struct type_differs { struct a; struct other_type; }; //lint 2460
short struct qualifier_differs { struct a; struct other_qualifier; }; //lint 2460

int main(void)
{
    struct a v = {0};
    struct ok* p = &v;
    unsigned long n = sizeof(struct ok);
    static_assert(sizeof(struct ok) == sizeof(int));
    return p->type + (int)n;
}

struct plain { char c; int type; };
#pragma pack(push, 1)
struct packed1 { char c; int type; };
#pragma pack(pop)
struct bits1 { int type : 3; int w; };
struct bits2 { int type : 3; int w; };
short struct pack_differs { struct plain; struct packed1; };
static_assert(sizeof(struct pack_differs) == 1);
short struct bitfields { struct bits1; struct bits2; }; //lint 2460

struct plain2 { char c; int type; };
#pragma pack(push, 1)
struct packed2 { char c; int type; };
#pragma pack(pop)
short struct offset_differs { struct plain2; struct packed2; };
static_assert(sizeof(struct offset_differs) == 1);

struct wide { int a; char c; int type; };
#pragma pack(push, 1)
struct wide_packed { int a; char c; int type; };
#pragma pack(pop)
short struct prefix_two { struct wide; struct wide_packed; };
static_assert(sizeof(struct prefix_two) == 8);
