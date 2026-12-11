/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
 *
 *  This file implements the `object` system used for compile-time constant
 *  value tracking and folding in the Cake C compiler.
 *
 *  An `object` represents a typed value (integer, float, or composite) that
 *  the compiler tracks statically. Each object carries a value_type
 *  (e.g. TYPE_SIGNED_INT, TYPE_DOUBLE), a state indicating whether the value
 *  is a known constant, unknown, or a reference to another object, and the
 *  actual value stored in a union of host integer/float types.
 *
*/

#pragma once

#include "cake_compat.h"
#include <stdbool.h>
#include <wchar.h>
#include "error.h"
#include "type.h"
#include "integer128.h"
#include <inttypes.h>
struct parser_ctx;


enum object_value_state
{
    CONSTANT_VALUE_STATE_UNINITIALIZED = 0,
    CONSTANT_VALUE_STATE_CONSTANT,
    CONSTANT_VALUE_EQUAL,
    CONSTANT_VALUE_STATE_ANY,
};

enum make_state
{
    MAKE_STATE_ZERO,
    MAKE_STATE_ZERO_CONSTANT,
    MAKE_STATE_UNITIALIZED,
    MAKE_STATE_ANY,
    MAKE_STATE_ANY_LAZY_ARRAYS /* like MAKE_STATE_ANY, but arrays are made without elements */
};

struct object_list
{
    struct object* _Owner head, * tail;
    size_t count;
};

void object_list_push(struct object_list* list, struct object* _Owner item);


struct object
{
    enum object_value_state state;
    enum object_type value_type;
    struct type type;

    const char* _Owner member_designator;

    union
    {
        struct integer128 host_integer128; /* 2x long long */        
        long double host_long_double; /* */
    } value;

    /* the enclosing array or struct; set where the object is built in place (make_object), NULL in object_dup copies. flow follows it from an element pointer to the whole array */
    struct object* parent;
    struct object* p_ref;
    struct expression* p_init_expression;
    struct object_list members; /* arrays store only the elements that were set, sorted by my_index_on_array; a missing element has the array's state */
    size_t my_index_on_array; /* index of this element in its array */
    struct object* _Owner next;
};

void object_swap(struct object* a, struct object* b);
void object_print_value_debug(const struct object* a);
void object_destroy(_Dtor struct object* p);
void object_delete(_Dtor struct object* _Opt _Owner p);
bool object_has_constant_value(const struct object* a);
bool object_has_known_value(const struct object* a);

bool object_has_all_members_constants(const struct object* object);


struct object            object_make_char(const struct platform* target, int value);
struct object            object_make_wchar_t(const struct platform* target, int value);
struct object             object_make_size_t(const struct platform* target, unsigned long long value);
struct object               object_make_bool(const struct platform* target, bool value);
struct object            object_make_nullptr(const struct platform* target);

struct object      object_make_unsigned_char(const struct platform* target, unsigned char value);

struct object         object_make_signed_int(const struct platform* target, long long value);
struct object       object_make_unsigned_int(const struct platform* target, unsigned long long  value);

struct object        object_make_signed_long(const struct platform* target, signed long long value);
struct object      object_make_unsigned_long(const struct platform* target, unsigned long long value);

struct object   object_make_signed_long_long(const struct platform* target, signed long long value);
struct object object_make_unsigned_long_long(const struct platform* target, unsigned long long value);
struct object              object_make_float(const struct platform* target, long double value);
struct object             object_make_double(const struct platform* target, long double value);
struct object        object_make_long_double(const struct platform* target, long double value);
struct object        object_make_reference(struct object* object);

/* Bitfield constructors: width is 1..128 */
struct object   object_make_signed_bitfield(int width, long long value);
struct object object_make_unsigned_bitfield(int width, unsigned long long value);

bool object_type_is_signed_integer(enum object_type type);
bool object_type_is_unsigned_integer(enum object_type type);

/* Bitfield type queries */
bool object_type_is_bitfield(enum object_type t);
bool object_type_is_signed_bitfield(enum object_type t);
bool object_type_is_unsigned_bitfield(enum object_type t);
int  object_type_bitfield_width(enum object_type t);

/* Bit-precise integer constructors: width is 1..64 (2..64 when signed) */
struct object   object_make_signed_bitint(int width, long long value);
struct object object_make_unsigned_bitint(int width, unsigned long long value);

/* Bit-precise integer type queries */
bool object_type_is_bitint(enum object_type t);
bool object_type_is_signed_bitint(enum object_type t);
bool object_type_is_unsigned_bitint(enum object_type t);
int  object_type_bitint_width(enum object_type t);


struct object     object_make_uint8(const struct platform* target, uint8_t value);
struct object     object_make_uint16(const struct platform* target, uint16_t value);
struct object     object_make_uint32(const struct platform* target, uint32_t value);



struct object object_cast(const struct platform* target, enum object_type e, const struct object* a);
enum object_type  type_specifier_to_object_type(const enum type_specifier_flags type_specifier_flags, const struct platform* target);
enum type_specifier_flags object_type_to_type_specifier(enum object_type type);


bool object_increment_value(const struct platform* target, struct object* a);


signed long long object_to_signed_long_long(const struct object* a);
unsigned long long object_to_unsigned_long_long(const struct object* a);


bool object_is_true(const struct object* a);

int object_to_str(const struct object* a, int n, char str[/*n*/]);

int object_is_greater_than_or_equal(const struct platform* target, const struct object* a, const struct object* b);
int object_is_smaller_than_or_equal(const struct platform* target, const struct object* a, const struct object* b);
int object_is_equal(const struct platform* target, const struct object* a, const struct object* b);
int object_is_not_equal(const struct platform* target, const struct object* a, const struct object* b);


//Overflow checks
bool unsigned_long_long_mul(_Out unsigned long long* result, unsigned long long a, unsigned long long b);

void object_default_initialization(struct object* p_object, bool is_constant);

const struct object* object_get_member_const(const struct object* p_object, size_t index);
struct object* object_get_member(const struct object* p_object, size_t index);
/* the element if it was set, NULL if it has the array's state */
struct object* object_array_get(const struct object* p_array, size_t index);
/* the element, created with the array's state if it was not set */
struct object* object_array_get_or_add(struct object* p_array, size_t index, int* errnoarg, const struct platform* target);
/* the index of the element that stands for all the elements not made yet (flow analysis); it is always the last */
#define OBJECT_ARRAY_REST_INDEX SIZE_MAX
/* removes and deletes the element, if it was set */
void object_array_delete_element(struct object* p_array, size_t index);
/* the rest becomes the element index (the same object), NULL when the array has no rest */
struct object* object_array_rest_to_element(struct object* p_array, size_t index);
const struct object* object_get_array_of_element(const struct object* p_object, size_t* p_index);

int make_object_with_member_designator(const struct type* p_type, struct object* obj, const char* member_designator, enum make_state make_state, const struct platform* target);
int make_object(const struct type* p_type, struct object* obj, enum make_state make_state, const struct platform* target);
struct object object_dup(const struct object* src);

bool object_is_reference(const struct object* p_object);
bool object_is_derived(const struct object* p_object);

void object_set_any(struct object* p_object);

bool object_is_one(const struct object* p_object);
bool object_is_zero(const struct object* p_object);

const struct object* _Notnull object_get_referenced(const struct object* p_object);

NODISCARD
int object_set(
    struct parser_ctx* ctx,
    struct object* to,
    struct expression* _Opt init_expression,
    const struct object* from,
    bool is_constant,
    bool requires_constant_initialization);

struct type;

enum object_type type_to_object_type(const struct type* type, const struct platform* target);

void object_print_to_debug(const struct object* object, const struct platform* target);

struct object* object_extend_array_to_index(const struct type* p_type, struct object* a, size_t n, bool is_constant, const struct platform* target);
struct object* _Notnull object_get_non_const_referenced(struct object* p_object);


void object_print_value(const struct platform* target, struct osstream* ss, const struct object* a);

struct object object_add(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_sub(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_mul(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);


struct object object_div(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);



struct object object_mod(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_equal(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);


struct object object_not_equal(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);


struct object object_greater_than_or_equal(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_smaller_than_or_equal(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);



struct object object_greater_than(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_smaller_than(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_logical_not(const struct platform* target, const struct object* a, char warning_message[200]);
struct object object_unary_minus(const struct platform* target, const struct object* a, char warning_message[200]);
struct object object_unary_plus(const struct platform* target, const struct object* a, char warning_message[200]);
struct object object_bitwise_not(const struct platform* target, const struct object* a, char warning_message[200]);

struct object object_bitwise_xor(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_bitwise_or(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_bitwise_and(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_shift_left(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);

struct object object_shift_right(const struct platform* target,
    const struct object* a,
    const struct object* b,
    char warning_message[200]);
