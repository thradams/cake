#pragma safety enable

/* the member and result defaults hold when the base type is a typedef; _Opt outside a parameter is error 2410 */

typedef unsigned short uint16_t;
typedef unsigned long size_t;

typedef struct
{
    uint16_t* data; /* nullable by default */
} key1;

typedef struct
{
    uint16_t* _Opt data; //lint 2410
} key2;

typedef struct
{
    uint16_t* _Notnull data;
} key3;

void* _Opt my_realloc(void* _Opt ptr, size_t new_size); //lint 2410

/* a typedef is not a parameter */
typedef int* _Opt nullable_int_ptr; //lint 2410
struct holder { nullable_int_ptr p; };

void f(key1* a, key2* b, key3* c)
{
    *a->data = 1; //lint 33
    *b->data = 1; //lint 33
    *b->data = 2; //lint 33
    *c->data = 1;
}
