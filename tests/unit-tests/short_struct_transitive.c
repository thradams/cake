struct dog { int kind; };
struct cat { int kind; int lives; };
struct car { int kind; };

short struct pet { struct dog; struct cat; };
short struct animal { struct pet; };
short struct living_thing { struct animal; };

int main(void)
{
    struct dog rex = { 1 };
    struct cat tom = { 2, 7 };
    struct car beetle = { 3 };

    /* dog is not listed in animal, but it is listed in pet, which is listed in animal */
    struct animal* a1 = { &rex };
    struct animal* a2 = &tom;

    /* two levels deep */
    struct living_thing* l1 = &rex;

    /* pet -> animal -> living_thing upcasts */
    struct pet* p = &rex;
    struct animal* a3 = p;
    struct living_thing* l2 = a3;

    /* downcast needs a cast */
    struct pet* back = a3; //lint 2430

    /* car is not listed at any level */
    struct animal* bad = &beetle; //lint 2430

    return a1->kind + a2->kind + l1->kind + l2->kind + back->kind + bad->kind;
}
