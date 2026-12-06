/*
   short struct: a struct type with the initial members common to the listed
   structs. A pointer to a listed struct converts to a pointer to the short
   struct, the way back needs a cast. The generated code must have the same
   members and the same size as the common part, with the casts in place.
*/

#include <stdio.h>
#include <stddef.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while(0)

enum { KIND_BOX = 1, KIND_CIRCLE = 2 };

struct box {
    int type;
    int w, h;
};

struct circle {
    int type;
    int r;
};

struct square {
    int type;
    int side;
    int unused;
};

short struct shape {
    struct box;
    struct circle;
    struct square;
};

struct header {
    char version;
    int type;
};

struct message_a {
    char version;
    int type;
    int a;
};

struct message_b {
    char version;
    int type;
    double b;
};

short struct message {
    struct message_a;
    struct message_b;
};

struct triangle {
    int type;
    int a, b, c;
};

/* a short struct can list another short struct: the object is still one of the real structs */
short struct any_shape {
    struct shape;
    struct triangle;
};

static int area(struct shape* p)
{
    int result = 0;

    if (p->type == KIND_BOX)
    {
        struct box* p_box = (struct box*) p;
        result = p_box->w * p_box->h;
    }
    else if (p->type == KIND_CIRCLE)
    {
        struct circle* p_circle = (struct circle*) p;
        result = 3 * p_circle->r * p_circle->r;
    }
    else
    {
        struct square* p_square = (struct square*) p;
        result = p_square->side * p_square->side;
    }

    return result;
}

static void set_type(struct shape* p, int type)
{
    p->type = type;
}

int main(void)
{
    struct box b = { KIND_BOX, 3, 4 };
    struct circle c = { KIND_CIRCLE, 2 };
    struct square s = { 3, 5, 0 };

    /* upcast is implicit */
    struct shape* p_box = &b;
    struct shape* p_circle = &c;
    struct shape* p_square = &s;

    CHECK(p_box->type == KIND_BOX);
    CHECK(p_circle->type == KIND_CIRCLE);
    CHECK(p_square->type == 3);

    /* the argument conversion is an upcast too */
    CHECK(area(&b) == 12);
    CHECK(area(&c) == 12);
    CHECK(area(&s) == 25);

    /* the common member is written through the short struct */
    set_type(&c, 7);
    CHECK(c.type == 7);
    CHECK(c.r == 2);

    /* explicit downcast gives back the same object */
    struct box* p_back = (struct box*) p_box;
    CHECK(p_back == &b);
    CHECK(p_back->h == 4);

    /* a mixed array of short struct pointers */
    struct shape* list[3] = { &b, &c, &s };
    int total = 0;
    for (int i = 0; i < 3; i++)
    {
        total += list[i]->type;
    }
    CHECK(total == 7 + KIND_BOX + 3);

    /* nested short struct: upcast from the short struct and from its structs */
    struct triangle t = { 4, 1, 1, 1 };
    struct any_shape* any_list[3] = { p_box, &c, &t };
    CHECK(any_list[0]->type == KIND_BOX);
    CHECK(any_list[1]->type == 7);
    CHECK(any_list[2]->type == 4);
    struct shape* p_back_shape = (struct shape*) any_list[0];
    CHECK(p_back_shape == p_box);
    CHECK(((struct triangle*) any_list[2])->c == 1);
    static_assert(sizeof(struct any_shape) == sizeof(int));

    /* size and layout are the common ones */
    static_assert(sizeof(struct shape) == sizeof(int));
    static_assert(offsetof(struct shape, type) == 0);

    struct shape value = { 0 };
    value.type = 9;
    CHECK(value.type == 9);

    /* the common part can have more than one member, with padding */
    struct message_a ma = { 1, 2, 3 };
    struct message_b mb = { 4, 5, 6.0 };
    struct message* m1 = &ma;
    struct message* m2 = &mb;
    CHECK(m1->version == 1 && m1->type == 2);
    CHECK(m2->version == 4 && m2->type == 5);
    static_assert(sizeof(struct message) == sizeof(struct header));

    return failures;
}
