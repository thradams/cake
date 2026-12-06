#include <stdio.h>
#include <stdlib.h>


struct box {
    int type;
    int w, h;
};

struct circle {
    int type;
    int r;
};

short struct shape {
    struct box;
    struct circle;
};


void shape_print(const struct shape* p)
{
    switch (p->type)
    {
        case 0:
        {
            const struct box* p_box = (const struct box*) p;
            printf("box %d x %d\n", p_box->w, p_box->h);
        }
        break;
        case 1:
        {
            const struct circle* p_circle = (const struct circle*) p;
            printf("circle r=%d\n", p_circle->r);
        }
        break;
    }
}

void f(const struct shape* p)
{

}
struct triangle {int i; };

int main(void)
{
    struct box box ={.type=0};
    struct circle circle = {.type=1};
    struct triangle triangle = {};
    struct shape* shapes[] = {  &box, &circle  , &triangle  };

    f(&box);

    for (int i = 0; i < _Countof(shapes); i++)
    {
            shape_print(shapes[i]);  
    }

    return 0;
}
