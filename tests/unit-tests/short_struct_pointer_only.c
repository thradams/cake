struct dog { int kind; };
struct cat { int kind; int lives; };

short struct pet { struct dog; struct cat; };
short struct animal { struct pet; };

struct pet global_pet; //lint 2470
struct pet global_pets[2]; //lint 2470
extern struct pet extern_pet; //lint 2470
struct pet* global_ptr;
typedef struct pet pet_t;

struct owner {
    struct pet p; //lint 2470
    struct pet ps[2]; //lint 2470
    struct pet* ok;
};

/* no function type can return or take it by value (issue 583); a pointer to it is ok */
struct pet by_value_return(void); //lint 2470
int by_value_param(struct pet p); //lint 2470
int by_pointer(struct pet* p);
struct pet* returns_pointer(void);
struct pet* (*global_fp_pointer)(void);
void takes_fp_return(struct pet (*pf)(void)); //lint 2470
void takes_fp_param(int (*pf)(struct pet)); //lint 2470
void takes_fp_param_pointer(int (*pf)(struct pet*));
void takes_function(void g(struct pet x)); //lint 2470
struct pet (*global_fp)(void); //lint 2470
typedef struct pet pet_fn(void); //lint 2470
int by_array_param(struct pet a[2]);

struct callbacks {
    struct pet (*make)(void); //lint 2470
    struct pet* (*make_pointer)(void);
    int (*use)(struct pet* p);
    int (*use_value)(struct pet p); //lint 2470
};

int defined_param(struct pet p) { //lint 2470
    return 0;
}

int main(void)
{
    struct dog rex = { 1 };
    struct pet local; //lint 2470
    pet_t local_typedef; //lint 2470
    struct pet* p = &rex;
    struct pet* q = &rex;

    int r = 0;

    /* compound literal is an object */
    struct pet* lit = &(struct pet){ 0 }; //lint 2470

    /* pointer arithmetic: the size of the real object is unknown */
    struct pet* p1 = p + 1; //lint 2470
    struct pet* p2 = 1 + p; //lint 2470
    struct pet* p3 = p - 1; //lint 2470
    long d = p - q; //lint 2470
    int k = p[0].kind; //lint 2470
    p++; //lint 2470
    p--; //lint 2470
    ++p; //lint 2470
    --p; //lint 2470
    p += 1; //lint 2470
    p -= 1; //lint 2470

    /* ok */
    int a = p->kind + (*p).kind;
    struct pet* same = &*p;
    unsigned long n = sizeof(struct pet) + _Alignof(struct pet);

    return r + a + k + (int) d + (int) n + lit->kind + p1->kind + p2->kind + p3->kind + same->kind + q->kind;
}
