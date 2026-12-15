/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/


#pragma safety enable


#include "cake_compat.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "error.h"

#include "parser.h"
#include "type.h"

#define TYPE_QUALIFIER_CAKE_MASK \
    (TYPE_QUALIFIER_CAKE_OWNER | \
     TYPE_QUALIFIER_CAKE_VIEW  | \
     TYPE_QUALIFIER_CAKE_OPT   | \
     TYPE_QUALIFIER_CAKE_NONNULL | \
     TYPE_QUALIFIER_CAKE_DTOR  | \
     TYPE_QUALIFIER_CAKE_OUT  | \
     TYPE_QUALIFIER_CAKE_UNINIT | \
     TYPE_QUALIFIER_CAKE_CLEAR)

bool is_automatic_variable(enum storage_class_specifier_flags f)
{
    if (f & STORAGE_SPECIFIER_EXTERN)
        return false;

    if (f & STORAGE_SPECIFIER_STATIC)
        return false;

    if (f & STORAGE_SPECIFIER_PARAMETER)
        return true;

    if (f & STORAGE_SPECIFIER_BLOCK_SCOPE)
        return true;

    return false;
}

void print_item(struct osstream* ss, bool* first, const char* item)
{
    if (!(*first))
        ss_fprintf(ss, " ");
    ss_fprintf(ss, "%s", item);
    *first = false;

}

enum alignment_specifier_flags alignment_value_to_flags(long long alignment)
{
    switch (alignment)
    {
    case 1: return ALIGNMENT_SPECIFIER_1_FLAGS;
    case 2: return ALIGNMENT_SPECIFIER_2_FLAGS;
    case 4: return ALIGNMENT_SPECIFIER_4_FLAGS;
    case 8: return ALIGNMENT_SPECIFIER_8_FLAGS;
    case 16: return ALIGNMENT_SPECIFIER_16_FLAGS;
    case 32: return ALIGNMENT_SPECIFIER_32_FLAGS;
    case 64: return ALIGNMENT_SPECIFIER_64_FLAGS;
    case 128: return ALIGNMENT_SPECIFIER_128_FLAGS;
    default: break;
    }
    return ALIGNMENT_SPECIFIER_NONE;
}

static int alignment_flags_to_value(enum alignment_specifier_flags flags)
{
    /* the largest one wins when several were written */
    if (flags & ALIGNMENT_SPECIFIER_128_FLAGS) return 128;
    if (flags & ALIGNMENT_SPECIFIER_64_FLAGS) return 64;
    if (flags & ALIGNMENT_SPECIFIER_32_FLAGS) return 32;
    if (flags & ALIGNMENT_SPECIFIER_16_FLAGS) return 16;
    if (flags & ALIGNMENT_SPECIFIER_8_FLAGS) return 8;
    if (flags & ALIGNMENT_SPECIFIER_4_FLAGS) return 4;
    if (flags & ALIGNMENT_SPECIFIER_2_FLAGS) return 2;
    if (flags & ALIGNMENT_SPECIFIER_1_FLAGS) return 1;
    return 0;
}

bool print_type_alignment_flags(struct osstream* ss, bool* first, enum alignment_specifier_flags flags, const struct platform* target)
{
    int align = alignment_flags_to_value(flags);

    if (align != 0)
    {
        const char* fmt = target->code_alignas_spelling_fmt;
        if (fmt)
        {
            char buffer[50] = { 0 };
            snprintf(buffer, sizeof buffer, fmt, align);
            print_item(ss, first, buffer);
        }
    }
    return *first;
}

bool print_type_specifier_flags(struct osstream* ss, bool* first, enum type_specifier_flags e_type_specifier_flags, int bitint_width)
{
    if (e_type_specifier_flags & TYPE_SPECIFIER_VOID)
        print_item(ss, first, "void");

    if (e_type_specifier_flags & TYPE_SPECIFIER_SIGNED)
        print_item(ss, first, "signed");

    if (e_type_specifier_flags & TYPE_SPECIFIER_UNSIGNED)
        print_item(ss, first, "unsigned");

    if (e_type_specifier_flags & TYPE_SPECIFIER_BITINT)
    {
        char buffer[40] = { 0 };
        snprintf(buffer, sizeof buffer, "_BitInt(%d)", bitint_width);
        print_item(ss, first, buffer);
    }

    if (e_type_specifier_flags & TYPE_SPECIFIER_INT)
        print_item(ss, first, "int");

    if (e_type_specifier_flags & TYPE_SPECIFIER_SHORT)
        print_item(ss, first, "short");

    if (e_type_specifier_flags & TYPE_SPECIFIER_LONG)
        print_item(ss, first, "long");

    if (e_type_specifier_flags & TYPE_SPECIFIER_LONG_LONG)
        print_item(ss, first, "long long");

    if (e_type_specifier_flags & TYPE_SPECIFIER_INT128)
        print_item(ss, first, "__int128");

    if (e_type_specifier_flags & TYPE_SPECIFIER_CHAR)
        print_item(ss, first, "char");

    if (e_type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
        print_item(ss, first, "double");

    if (e_type_specifier_flags & TYPE_SPECIFIER_FLOAT)
        print_item(ss, first, "float");

    if (e_type_specifier_flags & TYPE_SPECIFIER_BOOL)
        print_item(ss, first, "_Bool");

    if (e_type_specifier_flags & TYPE_SPECIFIER_COMPLEX)
        print_item(ss, first, "_Complex");

    if (e_type_specifier_flags & TYPE_SPECIFIER_DECIMAL32)
        print_item(ss, first, "_Decimal32");

    if (e_type_specifier_flags & TYPE_SPECIFIER_DECIMAL64)
        print_item(ss, first, "_Decimal64");

    if (e_type_specifier_flags & TYPE_SPECIFIER_DECIMAL128)
        print_item(ss, first, "_Decimal128");

    if (e_type_specifier_flags & TYPE_SPECIFIER_NULLPTR_T)
        print_item(ss, first, "nullptr_t");

    if (e_type_specifier_flags & TYPE_SPECIFIER_GCC__BUILTIN_VA_LIST)
        print_item(ss, first, "__builtin_va_list");



    return *first;
}

void print_type_qualifier_flags(struct osstream* ss, bool* first, enum type_qualifier_flags e_type_qualifier_flags)
{

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CONST)
        print_item(ss, first, "const");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_RESTRICT)
        print_item(ss, first, "restrict");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
        print_item(ss, first, "volatile");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER)
        print_item(ss, first, "_Owner");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_DTOR)
        print_item(ss, first, "_Dtor");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_UNINIT)
        print_item(ss, first, "_Uninitialized");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_CLEAR)
        print_item(ss, first, "_Clear");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_VIEW)
        print_item(ss, first, "_View");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_OPT)
        print_item(ss, first, "_Opt");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_CAKE_NONNULL)
        print_item(ss, first, "_Notnull");

}

void print_msvc_declspec(struct osstream* ss, bool* first, enum msvc_declspec_flags  msvc_declspec_flags)
{
    /*
       The objective is to print only what changes code generation / link
    */
    if (msvc_declspec_flags & MSVC_DECLSPEC_ALIGN_8_FLAG)
    {
        print_item(ss, first, "__declspec(align(8))");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_ALIGN_16_FLAG)
    {
        print_item(ss, first, "__declspec(align(16))");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_ALIGN_32_FLAG)
    {
        print_item(ss, first, "__declspec(align(32))");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_ALIGN_64_FLAG)
    {
        print_item(ss, first, "__declspec(align(64))");
    }

    if (msvc_declspec_flags & MSVC_DECLSPEC_ALLOCATE_FLAG)
    {
        print_item(ss, first, "__declspec(allocate)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_ALLOCATOR_FLAG)
    {
        print_item(ss, first, "__declspec(allocator)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_APPDOMAIN_FLAG)
    {

    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_CODE_SEG_FLAG)
    {

    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_DEPRECATED_FLAG)
    {

    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_DLLIMPORT_FLAG)
    {
        print_item(ss, first, "__declspec(dllimport)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_DLLEXPORT_FLAG)
    {
        print_item(ss, first, "__declspec(dllexport)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_EMPTY_BASES_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_HYBRID_PATCHABLE_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_JITINTRINSIC_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NAKED_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NOALIAS_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NOINLINE_FLAG)
    {
        print_item(ss, first, "__declspec(noinline)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NORETURN_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NOTHROW_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NOVTABLE_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_NO_SANITIZE_ADDRESS_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_PROCESS_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_PROPERTY_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_RESTRICT_FLAG)
    {
        print_item(ss, first, "__declspec(restrict)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_SAFEBUFFERS_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_SELECTANY_FLAG)
    {
        print_item(ss, first, "__declspec(selectany)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_SPECTRE_FLAG)
    {
        print_item(ss, first, "__declspec(spectre(nomitigation))");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_THREAD_FLAG)
    {
        print_item(ss, first, "__declspec(thread)");
    }
    if (msvc_declspec_flags & MSVC_DECLSPEC_UUID_FLAG)
    {
        //print_item(ss, first, "__declspec(selectany)");
    }
}

void type_integer_promotion(struct type* a)
{
    //_Assert(type_is_integer(a));

    if ((a->type_specifier_flags & TYPE_SPECIFIER_BOOL) ||
        (a->type_specifier_flags & TYPE_SPECIFIER_CHAR) ||
        (a->type_specifier_flags & TYPE_SPECIFIER_SHORT)
        )
    {
        a->type_specifier_flags = (TYPE_SPECIFIER_INT);
    }
}

/* C 6.3.1.1p2: the value of a bit-field narrower than int is int, also when unsigned (same rule as codegen_print_bitfield_promoted_type) */
static void type_bitfield_value_promotion(struct type* p_type, const struct platform* target)
{
    const int width = type_get_bitfield_width(p_type);
    const int int_n_bits = target->int_n_bits;
    p_type->array_num_elements = 0;
    p_type->storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;

    if (p_type->type_specifier_flags & (TYPE_SPECIFIER_BITINT | TYPE_SPECIFIER_ENUM))
    {
        /* bit-precise integers are not promoted, enums keep their type */
    }
    else if (target->dialect_msvc_like_bitfield_promotion && type_is_unsigned_integer(p_type))
    {
        /* MSVC: an unsigned bit-field keeps its unsigned type (unsigned :3 + 0 is unsigned int) */
    }
    else if (type_is_unsigned_integer(p_type) ? width < int_n_bits : width <= int_n_bits)
    {
        p_type->type_specifier_flags = TYPE_SPECIFIER_INT;
    }
    else if (width == int_n_bits)
    {
        p_type->type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_INT;
    }

    type_integer_promotion(p_type);
}

void type_remove_non_cake_qualifiers(struct type* p_type)
{
    p_type->type_qualifier_flags &= TYPE_QUALIFIER_CAKE_MASK;
}

void type_remove_all_qualifiers(struct type* p_type)
{
    p_type->type_qualifier_flags = TYPE_QUALIFIER_NONE;
}

struct type type_lvalue_conversion(const struct type* p_type, const struct platform* target)
{

    enum type_category category = type_get_category(p_type);
    switch (category)
    {
    case TYPE_CATEGORY_FUNCTION:
    {
        /*
           "function returning type" is converted to an expression that has type
           "pointer to function returning type".
        */
        struct type t = type_add_pointer(p_type);
        t.type_qualifier_flags &= ~TYPE_QUALIFIER_CAKE_OPT;
        t.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_PARAMETER;
        t.category = t.category;
        return t;
    }

    case TYPE_CATEGORY_ARRAY:
    {
        /*
          An expression that has type "array of type" is converted
          to an expression with type "pointer to type" that points to the initial element
          of the array object and s not an lvalue.
          If the array object has register storage class, the behavior is undefined.
        */
        struct type t = get_array_item_type(p_type);
        struct type t2 = (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER) ?
            type_param_array_to_pointer(p_type) : /*int a[_Opt 2] is int* _Opt a*/
            type_add_pointer(&t);


        type_remove_non_cake_qualifiers(&t2);
        /*
        int g(const int a[const 20]) {
            // in this function, a has type const int* const (const pointer to const int)
            }
        */
        type_destroy(&t);
        t2.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_PARAMETER;
        return t2;
    }

    case TYPE_CATEGORY_POINTER:
        break;

    case TYPE_CATEGORY_ITSELF:
    default:
        break;
    }

    struct type t = type_dup(p_type);
    type_remove_non_cake_qualifiers(&t);
    t.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_PARAMETER;

    /*
     * C 6.3.1.1p2: a value of a bit-field undergoes integer promotion when
     * used in an expression.  The result is no longer a bit-field designator —
     * clear the flag so downstream checks (sizeof, &, offsetof) are not
     * confused by a temporary value that happens to have been read from one.
     */
    if (type_is_bitfield(&t))
    {
        type_bitfield_value_promotion(&t, target);
    }

    t.category = type_get_category(&t);

    return t;
}

void print_type_core(struct osstream* ss, const struct type* p_type, bool onlydeclarator, bool printname, const struct platform* target)
{
    const struct type* p = p_type;

    while (p)
    {
        const enum type_qualifier_flags qualifiers = p->type_qualifier_flags;

        if (onlydeclarator && p->next == NULL)
            break;

        switch (p->category)
        {
        case TYPE_CATEGORY_ITSELF:
        {
            struct osstream local = { 0 };
            bool first = true;

            print_type_qualifier_flags(&local, &first, qualifiers);

            const struct struct_or_union_specifier* p_short_definition =
                p->struct_or_union_specifier ? get_struct_or_union_definition(p->struct_or_union_specifier) : NULL;

            if (p_short_definition &&
                struct_or_union_specifier_is_short(p_short_definition) &&
                p_short_definition->has_anonymous_tag)
            {
                /* abstract struct without tag: its list is its name */
                ss_fprintf(&local, "%sshort struct {", first ? "" : " ");
                for (const struct member_declaration* p_entry = p_short_definition->member_declaration_list.head;
                     p_entry;
                     p_entry = p_entry->next)
                {
                    if (p_entry->specifier_qualifier_list && p_entry->specifier_qualifier_list->struct_or_union_specifier)
                    {
                        ss_fprintf(&local, " struct %s;", p_entry->specifier_qualifier_list->struct_or_union_specifier->tag_name);
                    }
                }
                ss_fprintf(&local, " }");
            }
            else if (p->struct_or_union_specifier)
            {
                ss_fprintf(&local, "%sstruct %s", first ? "" : " ", p->struct_or_union_specifier->tag_name);
            }
            else if (p->enum_specifier)
            {
                if (p->enum_specifier->tag_token)
                {
                    ss_fprintf(&local, "%senum %s", first ? "" : " ", p->enum_specifier->tag_token->lexeme);
                }
                else
                {
                    ss_fprintf(&local, "%senum ", first ? "" : " ");
                }
            }
            else
            {
                print_type_alignment_flags(&local, &first, p->alignment_specifier_flags, target);
                print_msvc_declspec(&local, &first, p->msvc_declspec_flags);
                print_type_specifier_flags(&local, &first, p->type_specifier_flags, p->bitint_width);
            }



            if (printname && p->name_opt)
            {
                if (first)
                {
                    ss_fprintf(ss, " ");
                    first = false;
                }
                ss_fprintf(ss, "%s", p->name_opt);
            }

            struct osstream local2 = { 0 };
            if (ss->size > 0)
                ss_fprintf(&local2, "%s %s", empty_if_null(local.c_str), empty_if_null(ss->c_str));
            else
                ss_fprintf(&local2, "%s", empty_if_null(local.c_str));

            ss_swap(ss, &local2);
            ss_close(&local);
            ss_close(&local2);
        }
        break;
        case TYPE_CATEGORY_ARRAY:


            if (printname && p->name_opt)
            {
                //if (first)
                //{
                  //  ss_fprintf(ss, " ");
                    //first = false;
                //}
                ss_fprintf(ss, "%s", p->name_opt);
            }

            ss_fprintf(ss, "[");

            bool b = true;
            if (p->has_static_array_size)
            {
                ss_fprintf(ss, "static");
                b = false;
            }

            print_type_qualifier_flags(ss, &b, qualifiers);

            if (p->array_num_elements > 0)
            {
                if (!b)
                    ss_fprintf(ss, " ");

                ss_fprintf(ss, "%d", p->array_num_elements);
            }
            ss_fprintf(ss, "]");

            break;
        case TYPE_CATEGORY_FUNCTION:

            if (printname && p->name_opt)
            {
                //if (first)
                //{
                  //  ss_fprintf(ss, " ");
                    //first = false;
                //}
                ss_fprintf(ss, "%s", p->name_opt);
            }
            ss_fprintf(ss, "(");

            const struct param* pa = p->params.head;

            while (pa)
            {
                struct osstream sslocal = { 0 };
                print_type_core(&sslocal, &pa->type, false, printname, target);
                ss_fprintf(ss, "%s", empty_if_null(sslocal.c_str));
                if (pa->next)
                    ss_fprintf(ss, printname ? "," : ", ");
                ss_close(&sslocal);
                pa = pa->next;
            }
            ss_fprintf(ss, ")");
            break;

        case TYPE_CATEGORY_POINTER:
        {
            struct osstream local = { 0 };
            if (p->next && (
                (p->next->category == TYPE_CATEGORY_FUNCTION ||
                    p->next->category == TYPE_CATEGORY_ARRAY)))
            {
                ss_fprintf(&local, "(");
            }

            ss_fprintf(&local, "*");
            bool first = false;
            const int size_before_qualifiers = local.size;
            print_type_qualifier_flags(&local, &first, qualifiers);

            /* '* _Opt' followed by more declarator: '* _Opt *', not '* _Opt*' (messages only; code generation keeps its output) */
            if (!printname && local.size > size_before_qualifiers && ss->c_str && ss->c_str[0] != '\0')
                ss_fprintf(&local, " ");

            if (printname && p->name_opt)
            {
                if (!first)
                {
                    ss_fprintf(ss, " ");
                }
                ss_fprintf(ss, "%s", p->name_opt);
                first = false;
            }

            if (ss->c_str)
                ss_fprintf(&local, "%s", ss->c_str);

            if (p->next &&
                (p->next->category == TYPE_CATEGORY_FUNCTION ||
                    p->next->category == TYPE_CATEGORY_ARRAY))
            {
                ss_fprintf(&local, ")", empty_if_null(ss->c_str));
            }

            ss_swap(ss, &local);
            ss_close(&local);
        }
        break;
        }

        p = p->next;

    }
}

void print_type(struct osstream* ss, const struct type* p_type, const struct platform* target)
{
    print_type_core(ss, p_type, false, true, target);
}

void print_type_no_names(struct osstream* ss, const struct type* p_type, const struct platform* target)
{
    print_type_core(ss, p_type, false, false, target);
}

void type_print(const struct type* a, const struct platform* target)
{
    struct osstream ss = { 0 };
    print_type(&ss, a, target);
    printf("%s", empty_if_null(ss.c_str));
    ss_close(&ss);
}

enum type_category type_get_category(const struct type* p_type)
{
    return p_type->category;
}

void param_list_add(struct param_list* list, struct param* _Owner p_item)
{
    if (list->head == NULL)
    {
        list->head = p_item;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);
        list->tail->next = p_item; //lint 26 33
    }
    list->tail = p_item;
}

void param_list_destroy(_Dtor struct param_list* p)
{
    struct param* _Owner item = p->head;
    while (item)
    {
        struct param* _Owner next = item->next;
        type_destroy(&item->type);
        free(item);
        item = next;
    }
}

void type_destroy_one(_Dtor struct type* p_type)
{
    free(p_type->name_opt);
    param_list_destroy(&p_type->params);
    assert(p_type->next == NULL);
} //lint 29 assert line 648

void type_destroy(_Dtor struct type* p_type)
{
    free(p_type->name_opt);
    param_list_destroy(&p_type->params);

    struct type* _Owner item = p_type->next;
    while (item)
    {
        struct type* _Owner next = item->next;
        item->next = NULL;
        type_destroy_one(item);
        free(item);
        item = next;
    }

}

void type_delete(struct type* _Owner _Opt p_type)
{
    if (p_type)
    {
        type_destroy(p_type);
        free(p_type);
    }
}

bool type_has_attribute(const struct type* p_type, enum attribute_flags attributes)
{
    if (p_type->attributes_flags & attributes)
    {
        /*
            like
            [[maybe_unused]] int i;
        */
        return true;
    }

    const struct attribute_specifier_sequence* p_attribute_specifier_sequence = NULL;

    if (p_type->struct_or_union_specifier)
    {
        /*
            like
            struct [[maybe_unused]] X { }
            struct X x;
        */
        p_attribute_specifier_sequence = p_type->struct_or_union_specifier->attribute_specifier_sequence_opt;

        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        if (p_attribute_specifier_sequence == NULL && p_complete)
        {
            p_attribute_specifier_sequence = p_complete->attribute_specifier_sequence_opt;
        }
    }
    else if (p_type->enum_specifier)
    {
        const struct enum_specifier* p_complete_enum_specifier =
            get_complete_enum_specifier(p_type->enum_specifier);

        p_attribute_specifier_sequence = p_type->enum_specifier->attribute_specifier_sequence_opt;

        if (p_attribute_specifier_sequence == NULL && p_complete_enum_specifier)
        {
            p_attribute_specifier_sequence = p_complete_enum_specifier->attribute_specifier_sequence_opt;
        }
    }

    if (p_attribute_specifier_sequence &&
        p_attribute_specifier_sequence->attributes_flags & attributes)
    {
        return true;
    }

    return false;
}

bool type_is_maybe_unused(const struct type* p_type)
{
    return type_has_attribute(p_type, STD_ATTRIBUTE_MAYBE_UNUSED);
}

bool type_is_deprecated(const struct type* p_type)
{
    return type_has_attribute(p_type, STD_ATTRIBUTE_DEPRECATED);
}

bool type_is_nodiscard(const struct type* p_type)
{
    return type_has_attribute(p_type, STD_ATTRIBUTE_NODISCARD);
}

bool type_is_array(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ARRAY;
}

/*
  6.2.5: "An array type of unknown size is an incomplete type." That is an
  array declared without a size expression, e.g. 'int a[]' - not 'int a[0]'
  (which has a constant size expression) nor a VLA (which has a non-constant
  one). Note array_num_elements doubles as the bit-field width, hence the
  category check.
*/
bool type_is_array_of_unknown_size(const struct type* p_type)
{
    return p_type->category == TYPE_CATEGORY_ARRAY &&
        p_type->array_num_elements == 0 &&
        p_type->p_array_num_elements_expression == NULL;
}

/* this array level has a dimension that is not a constant expression: int[n] */
bool type_array_size_is_runtime(const struct type* p_type)
{
    return p_type->category == TYPE_CATEGORY_ARRAY &&
        p_type->p_array_num_elements_expression != NULL &&
        !object_has_constant_value(&p_type->p_array_num_elements_expression->object);
}

const struct type* type_get_complete_array(const struct type* p_type)
{
    /*
      The array equivalent of get_complete_struct_or_union_specifier.

      An array of unknown size is completed by a later declaration of the same
      object, the way an incomplete tag is completed by a later definition. The
      type reaches its declarator - which is what the symbol table holds, like
      the first tag seen - and that declarator points to the complete one.
    */

    if (!type_is_array_of_unknown_size(p_type))
    {
        /*p_type is complete*/
        return p_type;
    }

    const struct declarator* p = p_type->p_declarator_opt;
    if (p == NULL)
        return NULL;

    if (p->p_complete_declarator &&
        !type_is_array_of_unknown_size(&p->p_complete_declarator->object.type))
    {
        /*p is the first declarator seen, it points directly to the complete*/
        return &p->p_complete_declarator->object.type;
    }

    if (p->p_complete_declarator &&
        p->p_complete_declarator->p_complete_declarator &&
        !type_is_array_of_unknown_size(&p->p_complete_declarator->p_complete_declarator->object.type))
    {
        /*all others point to the first seen that points to the complete*/
        return &p->p_complete_declarator->p_complete_declarator->object.type;
    }

    return NULL;
}

bool type_has_different_array_parameter_size(const struct type* a, const struct type* b)
{
    /*
      'void f(int a[2]);' and 'void f(int a[3]);' declare the same function -
      an array parameter is adjusted to a pointer - so this is not an error.
      Same for 'void f(int a[]);' against 'void f(int a[2]);'. Cake still
      reports it, because the sizes were probably meant to agree; it is only a
      warning and can be turned off.
    */
    const struct type* pa = a;
    const struct type* pb = b;

    while (pa && pb)
    {
        if (pa->category == TYPE_CATEGORY_FUNCTION &&
            pb->category == TYPE_CATEGORY_FUNCTION)
        {
            const struct param* p_param_a = pa->params.head;
            const struct param* p_param_b = pb->params.head;

            while (p_param_a && p_param_b)
            {
                if (type_is_array(&p_param_a->type) &&
                    type_is_array(&p_param_b->type))
                {
                    const bool a_unknown = type_is_array_of_unknown_size(&p_param_a->type);
                    const bool b_unknown = type_is_array_of_unknown_size(&p_param_b->type);

                    /* 'int a[]' against 'int a[2]', or two different sizes */
                    if (a_unknown != b_unknown ||
                        (!a_unknown && !b_unknown &&
                         p_param_a->type.array_num_elements != p_param_b->type.array_num_elements))
                    {
                        return true;
                    }
                }

                p_param_a = p_param_a->next;
                p_param_b = p_param_b->next;
            }
        }

        pa = pa->next;
        pb = pb->next;
    }

    return false;
}

bool type_is_owner_or_pointer_to_dtor(const struct type* p_type)
{
    if (type_is_pointed_dtor(p_type))
        return true;

    if (type_is_owner(p_type))
    {
        return true;
    }
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_DTOR;
}

bool type_is_pointer_to_owner(const struct type* p_type)
{
    if (p_type->next == NULL)
        return false;

    return type_is_owner(p_type->next);
}

bool type_is_dtor(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_DTOR;
}

bool type_is_uninit(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_UNINIT;
}

bool type_is_clear(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_CLEAR;
}

bool type_is_pointed_const(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_const(p_type->next); //lint 35 assert line 891
}

bool type_is_pointed_out(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_out(p_type->next); //lint 35 assert line 901
}

bool type_is_pointed_dtor(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_dtor(p_type->next); //lint 35 assert line 911
}

bool type_is_pointed_uninit(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_uninit(p_type->next); //lint 35 assert line 921
}

bool type_is_pointed_clear(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_clear(p_type->next); //lint 35 assert line 931
}

bool type_is_pointed_void(const struct type* p_type)
{
    if (!type_is_pointer(p_type))
        return false;

    assert(p_type->next != NULL);

    return type_is_void(p_type->next); //lint 35 assert line 941
}

bool type_is_owner(const struct type* p_type)
{
    if (p_type->struct_or_union_specifier)
    {
        if (p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_VIEW)
            return false;

        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        if (p_complete && p_complete->is_owner)
        {
            //The objective here is fix a type later.
            /*
             struct X;
             struct X f(); //X is _Owner?
             struct X { char * _Owner p; };
             int main()
             {
               struct X x = 1 ? f() : f();
             }
            */

            return true;
        }
    }

    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER;
}

/* any level was written with a typedef name: `my_int* p` */
bool type_has_typedef(const struct type* p_type)
{
    for (const struct type* p = p_type; p != NULL; p = p->next)
    {
        if (p->storage_class_specifier_flags & STORAGE_SPECIFIER_CAKE_FROM_TYPEDEF)
            return true;
    }
    return false;
}

bool type_is_nonnull(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_NONNULL;
}

bool type_is_opt(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OPT;
}


bool type_is_view(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_VIEW;
}

bool type_is_out(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OUT;
}

bool type_is_const(const struct type* p_type)
{
    return p_type->type_qualifier_flags & TYPE_QUALIFIER_CONST;
}

static bool struct_or_union_has_volatile_member(struct struct_or_union_specifier* p_complete)
{
    struct member_declaration* d = p_complete->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->declarator && type_is_volatile_recursive(&md->declarator->object.type))
                    return true;

                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list &&
                 d->specifier_qualifier_list->struct_or_union_specifier)
        {
            /*anonymous struct/union member*/
            struct struct_or_union_specifier* p_anonymous =
                get_complete_struct_or_union_specifier(d->specifier_qualifier_list->struct_or_union_specifier);

            if (p_anonymous && struct_or_union_has_volatile_member(p_anonymous))
                return true;
        }

        d = d->next;
    }
    return false;
}

/*
  Returns true if the type is volatile or if it is a structure/union (or array of)
  that has, at any level, a volatile qualified member.

    struct S { volatile int v; };
    constexpr struct S s = {1}; //error
*/
bool type_is_volatile_recursive(const struct type* p_type)
{
    if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
        return true;

    if (type_is_array(p_type))
    {
        struct type item_type = get_array_item_type(p_type);
        const bool b = type_is_volatile_recursive(&item_type);
        type_destroy(&item_type);
        return b;
    }

    if (type_is_struct_or_union(p_type) && p_type->struct_or_union_specifier)
    {
        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        if (p_complete)
            return struct_or_union_has_volatile_member(p_complete);
    }

    return false;
}

static bool struct_or_union_has_const_member(struct struct_or_union_specifier* p_complete)
{
    /*
        struct X { const int i; };
        int main() {
          struct X a = {};
          struct X b = {};
          a = b; //a is const because a.i is const
        }
    */
    struct member_declaration* d = p_complete->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->declarator && type_is_const_recursive(&md->declarator->object.type))
                    return true;

                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list &&
                 d->specifier_qualifier_list->struct_or_union_specifier)
        {
            /*anonymous struct/union member*/
            struct struct_or_union_specifier* p_anonymous =
                get_complete_struct_or_union_specifier(d->specifier_qualifier_list->struct_or_union_specifier);

            if (p_anonymous && struct_or_union_has_const_member(p_anonymous))
                return true;
        }

        d = d->next;
    }
    return false;
}

/*
  struct X { struct Y* p; }: copying a struct X by value copies p without the
  const of where it came from (warning 120).
*/
bool type_has_pointer_to_non_const_member(const struct type* p_type)
{
    if (type_is_array(p_type))
    {
        struct type item_type = get_array_item_type(p_type);
        const bool b = type_has_pointer_to_non_const_member(&item_type);
        type_destroy(&item_type);
        return b;
    }

    if (type_is_pointer(p_type))
        return !type_is_pointed_const(p_type);

    if (!type_is_struct_or_union(p_type) || p_type->struct_or_union_specifier == NULL)
        return false;

    const struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);
    if (p_complete == NULL)
        return false;

    const struct member_declaration* d = p_complete->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            const struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->declarator && type_has_pointer_to_non_const_member(&md->declarator->object.type))
                    return true;
                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list &&
                 d->specifier_qualifier_list->struct_or_union_specifier)
        {
            /*anonymous struct/union member*/
            struct type anonymous = { .category = TYPE_CATEGORY_ITSELF,
                                      .type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION,
                                      .struct_or_union_specifier = (struct struct_or_union_specifier*)d->specifier_qualifier_list->struct_or_union_specifier }; /* only read */
            if (type_has_pointer_to_non_const_member(&anonymous))
                return true;
        }
        d = d->next;
    }
    return false;
}

/*
  Returns true if the type is const or if it is a structure/union (or array of)
  that has, at any level, a const qualified member. Such objects are not
  modifiable lvalues.

    struct X { const int i; };
    struct X a, b;
    a = b; //error
*/
bool type_is_const_recursive(const struct type* p_type)
{
    if (type_is_const(p_type))
        return true;

    if (type_is_array(p_type))
    {
        struct type item_type = get_array_item_type(p_type);
        const bool b = type_is_const_recursive(&item_type);
        type_destroy(&item_type);
        return b;
    }

    if (type_is_struct_or_union(p_type) && p_type->struct_or_union_specifier)
    {
        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        if (p_complete)
            return struct_or_union_has_const_member(p_complete);
    }

    return false;
}

bool type_is_constexpr(const struct type* p_type)
{
    return (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR);
}

/*
  Returns true if the object value can be used as a constant.
  volatile objects can change outside the program, so they never are.

    const volatile int x = 3;
    int a[x]; //VLA
*/
bool type_is_const_or_constexpr(const struct type* p_type)
{
    if (type_is_volatile_recursive(p_type))
        return false;

    if (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR)
        return true;

    /*
      const int a[] = {1, 2};
      the const is on the (possibly nested) element type, not on the array
    */
    const struct type* p_item_type = p_type;
    while (type_is_array(p_item_type) && p_item_type->next)
        p_item_type = p_item_type->next;

    return p_item_type->type_qualifier_flags & TYPE_QUALIFIER_CONST;
}

bool type_is_pointer_to_const(const struct type* p_type)
{
    if (p_type->category == TYPE_CATEGORY_POINTER)
    {
        if (p_type->next)
        {
            return p_type->next->type_qualifier_flags & TYPE_QUALIFIER_CONST;
        }
    }
    return false;
}

bool type_is_void_ptr(const struct type* p_type)
{
    if (p_type->category == TYPE_CATEGORY_POINTER)
    {
        if (p_type->next)
        {
            return p_type->next->type_specifier_flags & TYPE_SPECIFIER_VOID;
        }
    }
    return false;
}

bool type_is_void(const struct type* p_type)
{
    if (p_type->category == TYPE_CATEGORY_ITSELF)
    {
        return p_type->type_specifier_flags & TYPE_SPECIFIER_VOID;
    }

    return false;
}

bool type_is_nullptr_t(const struct type* p_type)
{
    if (p_type->category == TYPE_CATEGORY_ITSELF)
    {
        return p_type->type_specifier_flags & TYPE_SPECIFIER_NULLPTR_T;
    }

    return false;
}

bool type_is_pointer_to_out(const struct type* p_type)
{
    if (p_type->next == NULL)
        return false;

    if (p_type->category == TYPE_CATEGORY_POINTER)
    {
        return p_type->next->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OUT;
    }
    return false;
}

bool type_is_pointer(const struct type* p_type)
{
    return p_type->category == TYPE_CATEGORY_POINTER;
}

bool type_is_incomplete(const struct type* p_type)
{
    if (p_type->enum_specifier)
    {
        return get_complete_enum_specifier(p_type->enum_specifier) == NULL;
    }
    else if (p_type->struct_or_union_specifier)
    {
        return get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier) == NULL;
    }

    return false;
}

bool type_is_essential_bool(const struct type* p_type)
{
    return p_type->attributes_flags & CAKE_HIDDEN_ATTRIBUTE_LIKE_BOOL;
}
bool type_is_essential_char(const struct type* p_type)
{
    return p_type->attributes_flags & CAKE_HIDDEN_ATTRIBUTE_INT_LIKE_CHAR;
}

bool type_is_enum(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM;
}

bool type_is_enumerator(const struct type* p_type)
{
    return p_type->enum_specifier && p_type->type_specifier_flags != TYPE_SPECIFIER_ENUM;
}

/*
  A pair of definitions whose content comparison is in progress, one frame
  per nesting level on the stack of the comparison. See
  struct_or_union_specifier_is_same_content_impl.
*/
struct tag_compare_frame
{
    const struct struct_or_union_specifier* _Notnull a;
    const struct struct_or_union_specifier* _Notnull b;
    const struct tag_compare_frame* previous;
};

static bool type_is_same_impl(const struct type* a,
                              const struct type* b,
                              bool compare_qualifiers,
                              const struct tag_compare_frame* _Opt p_frames);

static bool struct_or_union_specifier_is_same_content_impl(const struct struct_or_union_specifier* a,
                                                           const struct struct_or_union_specifier* b,
                                                           const struct tag_compare_frame* _Opt p_frames);

static bool struct_or_union_specifier_is_compatible_impl(const struct struct_or_union_specifier* a,
                                                         const struct struct_or_union_specifier* b,
                                                         const struct tag_compare_frame* _Opt p_frames);

/* C23 6.2.7 (N3037): same members, names, types, bit-field widths and alignment; both must be complete */
bool struct_or_union_specifier_is_same_content(const struct struct_or_union_specifier* a,
                                               const struct struct_or_union_specifier* b)
{
    return struct_or_union_specifier_is_same_content_impl(a, b, NULL);
}

static bool struct_or_union_specifier_is_same_content_impl(const struct struct_or_union_specifier* a,
                                                           const struct struct_or_union_specifier* b,
                                                           const struct tag_compare_frame* _Opt p_frames)
{
    bool same = true;

    if (a == b)
    {
        return true;
    }

    if (a->first_token->type != b->first_token->type ||
        a->pack_alignment != b->pack_alignment ||
        a->aligned_attribute != b->aligned_attribute)
    {
        return false;
    }

    /*
      struct N { struct N* next; } redefined in an inner scope: comparing the
      member 'next' compares N with N again. A pair already being compared is
      assumed the same; the outer comparison decides.
    */
    for (const struct tag_compare_frame* p = p_frames; p; p = p->previous)
    {
        if (p->a == a && p->b == b)
        {
            return true;
        }
    }

    struct tag_compare_frame frame = { .a = a, .b = b, .previous = p_frames };

    const struct member_declaration* p_a_declaration = a->member_declaration_list.head;
    const struct member_declaration* p_b_declaration = b->member_declaration_list.head;

    while (same)
    {
        /* static_assert and pragmas inside the struct are not members */
        while (p_a_declaration && p_a_declaration->specifier_qualifier_list == NULL)
        {
            p_a_declaration = p_a_declaration->next;
        }
        while (p_b_declaration && p_b_declaration->specifier_qualifier_list == NULL)
        {
            p_b_declaration = p_b_declaration->next;
        }

        if (p_a_declaration == NULL || p_b_declaration == NULL)
        {
            same = (p_a_declaration == NULL && p_b_declaration == NULL);
            break;
        }

        const struct member_declarator* p_a_declarator =
            p_a_declaration->member_declarator_list_opt ? p_a_declaration->member_declarator_list_opt->head : NULL;
            
        const struct member_declarator* p_b_declarator =
            p_b_declaration->member_declarator_list_opt ? p_b_declaration->member_declarator_list_opt->head : NULL;

        if (p_a_declarator == NULL || p_b_declarator == NULL)
        {
            /* anonymous struct/union member: both sides must be anonymous with the same content */
            const struct struct_or_union_specifier* p_a_anonymous =
                p_a_declaration->specifier_qualifier_list ?
                p_a_declaration->specifier_qualifier_list->struct_or_union_specifier : NULL; 
                
            const struct struct_or_union_specifier* p_b_anonymous =
                p_b_declaration->specifier_qualifier_list ? 
                p_b_declaration->specifier_qualifier_list->struct_or_union_specifier : NULL; 

            if (p_a_declarator != NULL || p_b_declarator != NULL ||
                p_a_anonymous == NULL || p_b_anonymous == NULL)
            {
                same = false;
            }
            else
            {
                const struct struct_or_union_specifier* p_a_complete =get_complete_struct_or_union_specifier(p_a_anonymous);
                    
                const struct struct_or_union_specifier* p_b_complete =get_complete_struct_or_union_specifier(p_b_anonymous);

                same = p_a_complete && p_b_complete &&
                       struct_or_union_specifier_is_same_content_impl(p_a_complete, p_b_complete, &frame);
            }
        }

        while (same && p_a_declarator && p_b_declarator)
        {
            const struct declarator* p_a = p_a_declarator->declarator;
            const struct declarator* p_b = p_b_declarator->declarator;

            const char* a_name = (p_a && p_a->name_opt) ? p_a->name_opt->lexeme : "";
            const char* b_name = (p_b && p_b->name_opt) ? p_b->name_opt->lexeme : "";

            if (strcmp(a_name, b_name) != 0)
            {
                same = false;
            }
            else if ((p_a_declarator->constant_expression == NULL) !=
                     (p_b_declarator->constant_expression == NULL))
            {
                same = false;
            }
            else if (p_a_declarator->constant_expression &&
                     p_b_declarator->constant_expression &&
                     object_to_unsigned_long_long(&p_a_declarator->constant_expression->object) !=
                     object_to_unsigned_long_long(&p_b_declarator->constant_expression->object))
            {
                same = false;
            }
            else if ((p_a == NULL) != (p_b == NULL))
            {
                same = false;
            }
            else if (p_a && p_b)
            {
                const struct struct_or_union_specifier* p_a_member_struct =
                    p_a->object.type.category == TYPE_CATEGORY_ITSELF ? p_a->object.type.struct_or_union_specifier : NULL;
                    
                const struct struct_or_union_specifier* p_b_member_struct =
                    p_b->object.type.category == TYPE_CATEGORY_ITSELF ? p_b->object.type.struct_or_union_specifier : NULL;

                if (p_a_member_struct && p_b_member_struct &&
                    p_a_member_struct->has_anonymous_tag && p_b_member_struct->has_anonymous_tag)
                {
                    /* struct { int i; } m; -- generated tags differ, so compare the content */
                    const struct struct_or_union_specifier* p_a_complete =get_complete_struct_or_union_specifier(p_a_member_struct);
                    const struct struct_or_union_specifier* p_b_complete =get_complete_struct_or_union_specifier(p_b_member_struct);

                    same = p_a_complete && p_b_complete &&
                           p_a->object.type.type_qualifier_flags == p_b->object.type.type_qualifier_flags &&
                           struct_or_union_specifier_is_same_content_impl(p_a_complete, p_b_complete, &frame);
                }
                else
                {
                    same = type_is_same_impl(&p_a->object.type, &p_b->object.type, true, &frame);
                }
            }

            p_a_declarator = p_a_declarator->next;
            p_b_declarator = p_b_declarator->next;
        }

        if (same && (p_a_declarator != NULL || p_b_declarator != NULL))
        {
            same = false;
        }

        p_a_declaration = p_a_declaration->next;
        p_b_declaration = p_b_declaration->next;
    }

    return same;
}

/*
    same kind and tag; two visible definitions are the same type when they are the same definition
    (the parser merges them, see parser.c) or, C23 6.2.7 (N3037), when they have the same content
*/
bool struct_or_union_specifier_is_compatible(const struct struct_or_union_specifier* a,
                                             const struct struct_or_union_specifier* b)
{
    return struct_or_union_specifier_is_compatible_impl(a, b, NULL);
}

static bool struct_or_union_specifier_is_compatible_impl(const struct struct_or_union_specifier* a,
                                                         const struct struct_or_union_specifier* b,
                                                         const struct tag_compare_frame* _Opt p_frames)
{
    bool compatible = true;

    if (a == b)
    {
        return true;
    }

    if (struct_or_union_specifier_is_short(a) || struct_or_union_specifier_is_short(b))
    {
        /* abstract struct: compatible when both list the same structs, the tag does not matter */
        compatible = short_struct_is_same_list(a, b);
    }
    else if (a->first_token->type != b->first_token->type ||
        strcmp(a->tag_name, b->tag_name) != 0)
    {
        compatible = false;
    }
    else
    {
        const struct struct_or_union_specifier* p_a_complete =get_complete_struct_or_union_specifier(a);
        const struct struct_or_union_specifier* p_b_complete =get_complete_struct_or_union_specifier(b);

        if (p_a_complete && p_b_complete)
        {
            compatible = (p_a_complete == p_b_complete) ||
                         struct_or_union_specifier_is_same_content_impl(p_a_complete, p_b_complete, p_frames);
        }
    }

    return compatible;
}

/* C23 6.2.7 (N3037): same underlying type and the same enumerators, in order, with the same values; both must be complete */
bool enum_specifier_is_same_content(const struct enum_specifier* a, const struct enum_specifier* b)
{
    if (a == b)
    {
        return true;
    }

    if (a->has_underlying != b->has_underlying ||
        !type_is_same(&a->integer_type, &b->integer_type, false))
    {
        return false;
    }

    const struct enumerator* p_a = a->enumerator_list.head;
    const struct enumerator* p_b = b->enumerator_list.head;

    while (p_a && p_b)
    {
        if (strcmp(p_a->token->lexeme, p_b->token->lexeme) != 0 ||
            object_to_unsigned_long_long(&p_a->value) != object_to_unsigned_long_long(&p_b->value))
        {
            return false;
        }
        p_a = p_a->next;
        p_b = p_b->next;
    }

    return p_a == NULL && p_b == NULL;
}

/* same tag and the same definition or, C23 6.2.7 (N3037), definitions with the same content */
bool enum_specifier_is_same_type(const struct enum_specifier* a, const struct enum_specifier* b)
{
    const struct enum_specifier* p_a_complete = get_complete_enum_specifier(a);
    const struct enum_specifier* p_b_complete = get_complete_enum_specifier(b);

    if (p_a_complete == p_b_complete)
    {
        return true;
    }

    return p_a_complete != NULL && p_b_complete != NULL &&
           strcmp(a->tag_name, b->tag_name) == 0 &&
           enum_specifier_is_same_content(p_a_complete, p_b_complete);
}

bool type_is_struct_or_union(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION;
}

bool type_is_struct_with_flexible_array_member(const struct type* p_type)
{
    bool result = false;
    if (type_is_struct_or_union(p_type) && p_type->struct_or_union_specifier != NULL)
    {
        const struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        /* the last member declarator of the last member declaration */
        const struct member_declaration* p_last_declaration = p_complete ? p_complete->member_declaration_list.head : NULL;
        while (p_last_declaration && p_last_declaration->next)
        {
            p_last_declaration = p_last_declaration->next;
        }

        if (p_last_declaration && p_last_declaration->member_declarator_list_opt)
        {
            const struct member_declarator* p_last_declarator = p_last_declaration->member_declarator_list_opt->head;
            while (p_last_declarator && p_last_declarator->next)
            {
                p_last_declarator = p_last_declarator->next;
            }

            result = p_last_declarator &&
                p_last_declarator->declarator &&
                type_is_array_of_unknown_size(&p_last_declarator->declarator->object.type);
        }
    }
    return result;
}

bool type_is_union(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;


    if (p_type->struct_or_union_specifier == NULL)
        return false;

    return p_type->struct_or_union_specifier->first_token->type == TK_KEYWORD_UNION;
}

/*
  The three types
  char, signed char, and unsigned char
  are collectively called the character types.
*/
bool type_is_character(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_CHAR;
}

bool type_is_vla(const struct type* p_type)
{
    const struct type* it = p_type;

    while (it && type_is_array(it))
    {
        if (type_array_size_is_runtime(it))
        {
            // int a[7][n]
            //if any of the array is not constant then it is vla
            return true;
        }
        it = it->next;
    }
    return false;
}


bool type_is_vm(const struct type* p_type)
{
    const struct type* p = p_type;

    if (p->category == TYPE_CATEGORY_FUNCTION)
        return false;

    while (p)
    {
        switch (p->category)
        {
        case TYPE_CATEGORY_ARRAY:
            if (p->array_num_elements > 0)
            {
                /* constant size */
            }
            else if (p->p_array_num_elements_expression == NULL)
            {
                /* int [] */
            }
            else if (p->array_num_elements == 0 &&
                     object_is_zero(&p->p_array_num_elements_expression->object))
            {
                /* not VM, int [0] , accepted in many compilers*/
            }
            else
            {
                /* VM, int [expression] */
                return true;
            }
            break;

        case TYPE_CATEGORY_FUNCTION:
        case TYPE_CATEGORY_ITSELF:
        case TYPE_CATEGORY_POINTER:
            break;
        }

        p = p->next;
    }
    return false;
}

bool type_is_bitfield(const struct type* p_type)
{
    return p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_BITFIELD;
}

int type_get_bitfield_width(const struct type* p_type)
{
    return (int)p_type->array_num_elements;
}

bool type_is_bitint(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        (p_type->type_specifier_flags & TYPE_SPECIFIER_BITINT);
}

enum type_specifier_flags bitint_lowered_type_specifier_flags(int width, bool is_unsigned, const struct platform* target)
{
    enum type_specifier_flags flags = TYPE_SPECIFIER_NONE;

    if (width <= target->char_n_bits)
    {
        flags = TYPE_SPECIFIER_CHAR | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_SIGNED);
    }
    else if (width <= target->short_n_bits)
    {
        flags = TYPE_SPECIFIER_SHORT | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_NONE);
    }
    else if (width <= target->int_n_bits)
    {
        flags = TYPE_SPECIFIER_INT | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_NONE);
    }
    else if (width <= target->long_n_bits)
    {
        flags = TYPE_SPECIFIER_LONG | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_NONE);
    }
    else if (width <= target->long_long_n_bits)
    {
        flags = TYPE_SPECIFIER_LONG_LONG | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_NONE);
    }
    else
    {
        flags = TYPE_SPECIFIER_INT128 | (is_unsigned ? TYPE_SPECIFIER_UNSIGNED : TYPE_SPECIFIER_NONE);
    }

    return flags;
}

/*
 * An unnamed bitfield is one with is_bitfield true and no name (name_opt == NULL).
 * The special case int : 0; uses bitfield_width == 0 (zero-width padding);
 * bitfield_width == -1 is reserved for not-yet-resolved widths.
 */
bool type_is_unnamed_bitfield(const struct type* p_type)
{
    return p_type->array_num_elements == 0;
}

bool type_is_decimal128(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_DECIMAL128;
}
bool type_is_decimal64(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_DECIMAL64;
}
bool type_is_decimal32(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_DECIMAL32;
}
bool type_is_long_double(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
    {
        if (p_type->type_specifier_flags & TYPE_SPECIFIER_LONG)
        {
            return true;
        }

    }
    return false;
}

bool type_is_double(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
    {
        if (!(p_type->type_specifier_flags & TYPE_SPECIFIER_LONG))
        {
            return true;
        }

    }
    return false;
}

bool type_is_float(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_FLOAT)
    {
        return true;
    }
    return false;
}


bool type_is_bool(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL;
}

/*
 There are three standard floating types, designated as
 float, double, and long double.

 There are three decimal floating types, designated as _Decimal32, _Decimal64, and _Decimal128.
*/
bool type_is_floating_point(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    return p_type->type_specifier_flags &
        (TYPE_SPECIFIER_DOUBLE |
            TYPE_SPECIFIER_FLOAT);
}

bool type_is_unsigned_integer(const struct type* p_type)
{
    if (type_is_bool(p_type))
        return true;

    if (type_is_integer(p_type) &&
        (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED))
    {
        return true;
    }

    return false;
}

bool type_is_signed(const struct type* p_type)
{
    if (type_is_bool(p_type))
        return false;

    return !(p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED);
}

bool type_is_signed_integer(const struct type* p_type)
{
    if (type_is_bool(p_type))
        return false;

    if (type_is_integer(p_type) &&
        !(p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED))
    {
        return true;
    }

    return false;
}

bool type_is_array_of_char(const struct type* p_type)
{
    if (p_type->category != TYPE_CATEGORY_ARRAY)
        return false;

    assert(p_type->next != NULL);
    return p_type->next->type_specifier_flags & TYPE_SPECIFIER_CHAR; //lint 33 assert line 1812
}

bool type_is_char(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    return p_type->type_specifier_flags & TYPE_SPECIFIER_CHAR;
}

/*
  True for wchar_t, whichever integer type the target maps it to
  (unsigned short on msvc, int elsewhere). Used to tell "%ls" apart
  from "%s" when checking printf format strings.
*/
bool type_is_wchar(const struct type* p_type, const struct platform* target)
{
    if (!type_is_integer(p_type))
        return false;

    return type_to_object_type(p_type, target) == target->wchar_t_type;
}

/*
  The type char, the signed and unsigned integer types,
  and the enumerated types
  are collectively  called integer types.
*/
bool type_is_integer(const struct type* p_type)
{
    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
    {
        /*we cannot check long without check double*/
        //long double
        return false;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
    {
        return true;
    }

    return p_type->type_specifier_flags &
        (TYPE_SPECIFIER_CHAR |
            TYPE_SPECIFIER_SHORT |
            TYPE_SPECIFIER_INT |
            TYPE_SPECIFIER_INT |
            TYPE_SPECIFIER_LONG |
            TYPE_SPECIFIER_SIGNED |
            TYPE_SPECIFIER_UNSIGNED |
            TYPE_SPECIFIER_LONG_LONG |
            TYPE_SPECIFIER_INT128 |
            TYPE_SPECIFIER_BITINT |
            TYPE_SPECIFIER_BOOL);
}

/*
* Integer and floating types are collectively called arithmetic types.
*/
bool type_is_arithmetic(const struct type* p_type)
{
    return type_is_integer(p_type) || type_is_floating_point(p_type);
}

bool type_is_scalar_decay(const struct type* p_type)
{
    if (type_is_arithmetic(p_type))
        return true;

    if (type_is_pointer_or_array(p_type))
        return true;

    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;


    if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
        return true;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_NULLPTR_T)
        return true;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL)
        return true;

    return false;
}
/*
 Arithmetic types, pointer types, and the nullptr_t type are collectively
 called scalar types.
*/
bool type_is_scalar(const struct type* p_type)
{
    if (type_is_arithmetic(p_type))
        return true;

    if (type_is_pointer(p_type))
        return true;

    if (type_get_category(p_type) != TYPE_CATEGORY_ITSELF)
        return false;


    if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
        return true;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_NULLPTR_T)
        return true;

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL)
        return true;

    return false;
}


const struct param_list* type_get_func_or_func_ptr_params(const struct type* p_type)
{
    if (p_type->category == TYPE_CATEGORY_FUNCTION)
    {
        return &p_type->params;
    }
    else if (p_type->category == TYPE_CATEGORY_POINTER)
    {
        if (p_type->next &&
            p_type->next->category == TYPE_CATEGORY_FUNCTION)
        {
            return &p_type->next->params;
        }
    }
    return NULL;
}



bool type_is_function(const struct type* p_type)
{
    return type_get_category(p_type) == TYPE_CATEGORY_FUNCTION;
}

bool type_is_function_or_function_pointer(const struct type* p_type)
{
    if (type_is_function(p_type))
        return true;

    if (type_is_pointer(p_type))
    {
        //TODO not optimized
        struct type t = type_remove_pointer(p_type);
        bool r = type_is_function(&t);
        type_destroy(&t);
        return r;
    }

    return false;
}

bool type_is_empty(const struct type* p_type)
{
    return p_type->category == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags == TYPE_SPECIFIER_NONE;
}

struct type type_add_pointer(const struct type* p_type)
{
    try
    {
        struct type* _Owner p = calloc(1, sizeof(struct type));
        if (p == NULL) throw;
        struct type r0 = type_dup(p_type);
        *p = r0;
        struct type r2 = { 0 };
        r2.next = p;
        r2.category = TYPE_CATEGORY_POINTER;
        r2.storage_class_specifier_flags = p_type->storage_class_specifier_flags;
        return r2;
    }
    catch
    {
    }

    struct type r = { 0 };
    return r;
}

struct type type_remove_pointer(const struct type* p_type)
{
    struct type r = type_dup(p_type);
    if (!type_is_pointer(p_type))
    {
        return r;
    }

    if (r.next)
    {
        struct type next = *r.next;
        /*
          we have moved the contents of r.next, but we also need to delete it's memory
        */
        free(r.next); //lint 29 29 29 
        r.next = NULL;
        type_destroy_one(&r);
        r = next;
    }
    else
    {
        assert(false);
    }

    assert(p_type->next != NULL); //guaranteed by type_is_pointer

    r.storage_class_specifier_flags = p_type->next->storage_class_specifier_flags; //lint 33 assert line 2025
    r.type_qualifier_flags = p_type->next->type_qualifier_flags; //lint 33 assert line 2025

    return r;
}

struct type get_array_item_type(const struct type* p_type)
{
    struct type r = type_dup(p_type);

    if (r.next)
    {
        struct type r2 = *r.next;

        /*
           C11 6.7.3p9: "If the specification of an array type includes any
           type qualifiers, the element type is so-qualified, not the array
           type." A direct declaration (`const int a[3]`) already lands the
           qualifier on the element, but a const propagated ONTO an array type
           afterwards did not -- fix_arrow_member_type puts it on the array
           node, so `const struct X* p; p->arr[0] = 1;` produced an element
           type of plain `int` and the modifiable-lvalue check passed.
           Carrying const/volatile down here fixes every consumer at once.
           Not for a parameter: in `int a[const n]` the qualifier is the
           adjusted pointer's (6.7.6.3p7), a[0] is a plain int.
        */
        if (!(r.type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET))
        {
            r2.type_qualifier_flags |=
                (r.type_qualifier_flags & (TYPE_QUALIFIER_CONST | TYPE_QUALIFIER_VOLATILE));
        }

        free(r.next); //lint 29 29 29 
        free(r.name_opt);
        param_list_destroy(&r.params);
        return r2;
    }

    return r;
}

struct type type_param_array_to_pointer(const struct type* p_type)
{
    assert(type_is_array(p_type));
    struct type t = get_array_item_type(p_type);
    struct type t2 = type_add_pointer(&t);

    if (p_type->type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET)
    {
        /*
         the qualifiers inside the brackets are the pointer's
         void F(int a[static const 5]) {
          static_assert((typeof(a)) == (int* const));
        }
         int a[_Opt 2] is int* _Opt a
        */
        t2.type_qualifier_flags |= (p_type->type_qualifier_flags & ~TYPE_QUALIFIER_ARRAY_BRACKET);
    }

    type_destroy(&t);
    t2.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_PARAMETER;

    return t2;
}

bool type_is_pointer_or_array(const struct type* p_type)
{
    const enum type_category category = type_get_category(p_type);

    if (category == TYPE_CATEGORY_POINTER ||
        category == TYPE_CATEGORY_ARRAY)
    {
        return true;
    }

    if (category == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags == TYPE_SPECIFIER_NULLPTR_T)
    {
        return true;
    }

    return false;
}


//See 6.3.1.1
int type_get_integer_rank(const struct type* p_type1, const struct platform* target)
{
    if (type_is_pointer_or_array(p_type1))
    {
        assert(false);
        return 40;
    }

    if (p_type1->type_specifier_flags & TYPE_SPECIFIER_BITINT)
    {
        /*
          6.3.1.1: the rank of a bit-precise integer is greater than the rank
          of any standard type with less width and less than the rank of any
          standard type with at least the same width; between two bit-precise
          types the wider one ranks higher. Standard ranks are spaced by 10,
          so 'rank of the first standard type that fits - 10 + width / 16'
          orders them (width / 16 stays below 10 for width <= 128).
        */
        const int width = p_type1->bitint_width;
        int standard_rank = 80; /* long long */

        if (width <= target->char_n_bits)
        {
            standard_rank = 20;
        }
        else if (width <= target->short_n_bits)
        {
            standard_rank = 30;
        }
        else if (width <= target->int_n_bits)
        {
            standard_rank = 40;
        }
        else if (width <= target->long_n_bits)
        {
            standard_rank = 50;
        }
        else if (width > target->long_long_n_bits)
        {
            standard_rank = 90; /* __int128 */
        }

        return standard_rank - 10 + width / 16;
    }

    if (p_type1->type_specifier_flags & TYPE_SPECIFIER_INT128)
    {
        return 90;
    }
    else if (p_type1->type_specifier_flags & TYPE_SPECIFIER_LONG_LONG)
    {
        return 80;
    }
    else if ((p_type1->type_specifier_flags & TYPE_SPECIFIER_NULLPTR_T))
    {
        return 50; //?
    }
    else if (p_type1->type_specifier_flags & TYPE_SPECIFIER_LONG)
    {
        return 50;
    }
    else if ((p_type1->type_specifier_flags & TYPE_SPECIFIER_INT) ||
        (p_type1->type_specifier_flags & TYPE_SPECIFIER_ENUM))
    {
        return 40;
    }
    else if (p_type1->type_specifier_flags & TYPE_SPECIFIER_SHORT)
    {
        return 30;
    }
    else if (p_type1->type_specifier_flags & TYPE_SPECIFIER_CHAR)
    {
        return 20;
    }
    else if (p_type1->type_specifier_flags & TYPE_SPECIFIER_BOOL)
    {
        return 10;
    }

    return 0;
}

struct type make_with_specifier_qualifier_list(const struct specifier_qualifier_list* list)
{
    if (list->typeof_specifier)
    {
        return type_dup(&list->typeof_specifier->type);
    }
    else if (list->typedef_declarator)
    {
        return type_dup(&list->typedef_declarator->object.type);
    }
    else
    {
        return make_with_type_specifier_flags(list->type_specifier_flags);
    }
}

struct type type_common(const struct type* p_type1, const struct type* p_type2, const struct platform* target)
{
    //See 6.3.1.8 Usual arithmetic conversions


    /*
       First, if the type of either operand is _Decimal128,
       the other operand is converted to _Decimal128.
    */
    if (type_is_decimal128(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_decimal128(p_type2))
    {
        return type_dup(p_type2);
    }

    /*
      Otherwise, if the type of either operand is _Decimal64,
      the other operand is converted to _Decimal64
    */

    if (type_is_decimal64(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_decimal64(p_type2))
    {
        return type_dup(p_type2);
    }

    /*
      Otherwise, if the type of either operand is _Decimal32,
      the other operand is converted to _Decimal32.
    */
    if (type_is_decimal32(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_decimal32(p_type2))
    {
        return type_dup(p_type2);
    }

    /*
      Otherwise, if the corresponding real type of either operand is long double,
      the other operand is converted, without change of type domain, to a type whose
      corresponding real type is long double
    */
    if (type_is_long_double(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_long_double(p_type2))
    {
        return type_dup(p_type2);
    }

    /*
      Otherwise, if the corresponding real type of either operand is double,
      the other operand is converted, without change of type domain, to a type
      whose corresponding real type is double.
    */

    if (type_is_double(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_double(p_type2))
    {
        return type_dup(p_type2);
    }


    /*
      Otherwise, if the corresponding real type of either operand is float,
      the other operand is converted, without change of type domain,
      to a type whose corresponding real type is float
    */
    if (type_is_float(p_type1))
    {
        return type_dup(p_type1);
    }

    if (type_is_float(p_type2))
    {
        return type_dup(p_type2);
    }

    /*
     Otherwise, if any of the two types is an enumeration, it is converted to its underlying type.
    */
    struct type promoted_a = { 0 };
    struct type promoted_b = { 0 };


    if (type_is_enum(p_type1) && !type_is_enumerator(p_type1))
    {
        assert(p_type1->enum_specifier);
        const struct enum_specifier* p_complete_left = get_complete_enum_specifier(p_type1->enum_specifier); //lint 35 assert line 2300
        if (p_complete_left != NULL)
        {
            promoted_a = type_dup(&p_complete_left->integer_type);
        }
        else
        {
            /* incomplete enum, the underlying type is unknown */
            promoted_a = type_dup(p_type1);
        }
    }
    else
    {
        promoted_a = type_dup(p_type1);
    }

    if (type_is_enum(p_type2) && !type_is_enumerator(p_type2))
    {
        assert(p_type2->enum_specifier);
        const struct enum_specifier* p_complete_right = get_complete_enum_specifier(p_type2->enum_specifier); //lint 35 assert line 2319
        if (p_complete_right != NULL)
        {
            promoted_b = type_dup(&p_complete_right->integer_type);
        }
        else
        {
            /* incomplete enum, the underlying type is unknown */
            promoted_b = type_dup(p_type2);
        }
    }
    else
    {
        promoted_b = type_dup(p_type2);
    }

    /*
      the result of an operation is not a bit-field, also when an operand is
      one: sizeof(s.bits + 0) is valid (see type_lvalue_conversion)
    */
    if (type_is_bitfield(&promoted_a))
    {
        type_bitfield_value_promotion(&promoted_a, target);
    }

    if (type_is_bitfield(&promoted_b))
    {
        type_bitfield_value_promotion(&promoted_b, target);
    }

    /*
      Then, the integer promotions are performed on both operands. Next, the following rules are
      applied to the promoted operands
    */
    type_integer_promotion(&promoted_a);
    type_integer_promotion(&promoted_b);



    /*
      if both operands have the same type, then no further conversion is needed
    */
    if (type_is_same(&promoted_a, &promoted_b, false))
    {
        type_destroy(&promoted_b);
        return promoted_a;
    }

    /*
     Otherwise, if both operands have signed integer types or both have unsigned integer
     types, the operand with the type of lesser integer conversion rank is converted to the type
     of the operand with greater rank.
    */

    if (type_is_signed_integer(&promoted_a) == type_is_signed_integer(&promoted_b))
    {
        if (type_get_integer_rank(&promoted_a, target) > type_get_integer_rank(&promoted_b, target))
        {
            type_destroy(&promoted_b);
            return promoted_a;
        }

        type_destroy(&promoted_a);
        return promoted_b;
    }


    /*
     Otherwise, if the operand that has unsigned integer type has rank greater or equal to
     the rank of the type of the other operand, then the operand with signed integer type is
     converted to the type of the operand with unsigned integer type.
    */

    struct type* p_signed_promoted = type_is_signed_integer(&promoted_a) ? &promoted_a : &promoted_b;
    struct type* p_unsigned_promoted = type_is_unsigned_integer(&promoted_a) ? &promoted_a : &promoted_b;

    assert(p_signed_promoted != p_unsigned_promoted);

    if (type_get_integer_rank(p_unsigned_promoted, target) >= type_get_integer_rank(p_signed_promoted, target))
    {
        struct type r = { 0 };
        type_swap(&r, p_unsigned_promoted);
        type_destroy(&promoted_a);
        type_destroy(&promoted_b);
        return r;
    }

    /*
      Otherwise, if the type of the operand with signed integer type can represent all the values
      of the type of the operand with unsigned integer type, then the operand with unsigned
      integer type is converted to the type of the operand with signed integer type
    */

    size_t signed_promoted_sizeof = 0;
    if (type_get_sizeof(p_signed_promoted, &signed_promoted_sizeof, target) != 0)
    {
        assert(false);
    }

    size_t unsigned_promoted_sizeof = 0;
    if (type_get_sizeof(p_unsigned_promoted, &unsigned_promoted_sizeof, target) != 0)
    {
        assert(false);
    }

    /*
      The comparison is on value bits: a _BitInt(40) occupies 8 bytes but only
      holds 40 bits, so a signed _BitInt(48) does hold every unsigned _BitInt(40).
    */
    size_t signed_promoted_bits = signed_promoted_sizeof * 8;
    if (type_is_bitint(p_signed_promoted))
    {
        signed_promoted_bits = (size_t)p_signed_promoted->bitint_width;
    }

    size_t unsigned_promoted_bits = unsigned_promoted_sizeof * 8;
    if (type_is_bitint(p_unsigned_promoted))
    {
        unsigned_promoted_bits = (size_t)p_unsigned_promoted->bitint_width;
    }

    if (signed_promoted_bits > unsigned_promoted_bits)
    {
        struct type r = { 0 };
        type_swap(&r, p_signed_promoted);
        type_destroy(&promoted_a);
        type_destroy(&promoted_b);
        return r;
    }

    /*
      Otherwise, both operands are converted to the unsigned integer type corresponding to
      the type of the operand with signed integer type
    */

    struct type r = { 0 };
    type_swap(&r, p_signed_promoted);
    r.type_specifier_flags |= TYPE_SPECIFIER_UNSIGNED;
    type_destroy(&promoted_a);
    type_destroy(&promoted_b);
    return r;
}

struct type type_dup(const struct type* p_type)
{
    try
    {
        struct type_list l = { 0 };
        const struct type* p = p_type;
        while (p)
        {
            struct type* _Owner p_new = calloc(1, sizeof(struct type));
            if (p_new == NULL)
            {
                type_list_destroy(&l);
                throw;
            }

            *p_new = *p; //lint 120 shallow clone, not following rules

            //actually I was not the _Owner of p_new->next
            p_new->next = NULL; //lint 26 not following rules

            if (p->name_opt)
            {
                //actually p_new->name_opt was not mine..
                p_new->name_opt = strdup(p->name_opt); //lint 26 not following rules 
            }

            if (p->category == TYPE_CATEGORY_FUNCTION)
            {
                //actually p_new->params.head  p_new->params.tail and was not mine..
                p_new->params.head = NULL;//lint 26 not following rules
                p_new->params.tail = NULL;

                const struct param* p_param = p->params.head;
                while (p_param)
                {
                    struct param* _Owner p_new_param = calloc(1, sizeof * p_new_param);
                    if (p_new_param == NULL)
                    {
                        type_list_destroy(&l);
                        type_delete(p_new);
                        throw;
                    }

                    p_new_param->type = type_dup(&p_param->type);
                    p_new_param->p_parameter_declaration = p_param->p_parameter_declaration;

                    param_list_add(&p_new->params, p_new_param);
                    p_param = p_param->next;
                }
            }

            type_list_push_back(&l, p_new);
            p = p->next;
        }

        if (l.head == NULL)
            throw;

        struct type r = *l.head;
        /*
           we have moved the content of l.head
           but we also need to delete the memory
        */
        free(l.head);

        /*
            type_dup deliberately steps outside the ownership rules: `*p_new = *p`
            copies the whole struct so every field comes across, and the owner
            members it brought along are immediately replaced (next nulled,
            name_opt re-strdup'd, params rebuilt) -- see the "actually I was not
            the _Owner of ..." notes above. p is const and is never consumed,
            but each copied owner member reads as a move.
        */
        return r; //lint 72 72 72 not following rules
    }
    catch
    {
    }

    struct type empty = { 0 };
    return empty; //lint 72 72 72 not following rules
}

static enum sizeof_result get_offsetof_struct(struct struct_or_union_specifier* complete_struct_or_union_specifier,
    const char* member, size_t* sz, struct type* _Opt p_member_type_out, const struct platform* target)
{
    enum sizeof_result sizeof_result = SIZEOF_RESULT_OK;

    /* #pragma pack(n) caps every member's alignment at n */
    const size_t pack_alignment = complete_struct_or_union_specifier->pack_alignment;

    const bool is_union =
        (complete_struct_or_union_specifier->first_token->type == TK_KEYWORD_UNION);
    const bool msvc_target = target->msvc_like_bitfield_layout;

    size_t size = 0;
    try
    {
        size_t maxalign = 0;

        /* bitfield packing state — mirrors get_sizeof_struct exactly */
        size_t bf_storage_bits = 0;
        size_t bf_bits_used = 0;
        bool bf_run_open = false; /* previous member was a bit-field */

        struct member_declaration* d = complete_struct_or_union_specifier->member_declaration_list.head;
        while (d)
        {
            if (d->member_declarator_list_opt)
            {
                struct member_declarator* md = d->member_declarator_list_opt->head;
                while (md)
                {
                    if (md->constant_expression)
                    {
                        /*
                         * Bitfield member.
                         * offsetof a bitfield is implementation-defined; we report the
                         * byte offset of its storage unit — matching GCC/Clang behaviour.
                         */
                        unsigned long long bit_width =
                            object_to_unsigned_long_long(&md->constant_expression->object);

                        size_t field_type_size = 0;
                        if (md->declarator)
                        {
                            /* Temporarily clear is_bitfield so type_get_sizeof doesn't reject it */
                            struct type tmp = type_dup(&md->declarator->object.type);
                            tmp.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;

                            sizeof_result = type_get_sizeof(&tmp, &field_type_size, target);
                            if (sizeof_result != SIZEOF_RESULT_OK)
                            {
                                type_destroy(&tmp);
                                throw;
                            }
                            type_destroy(&tmp);
                        }
                        else
                        {
                            field_type_size = target->int_n_bits / 8;
                        }

                        size_t field_align = field_type_size;
                        size_t storage_bits = field_type_size * 8;

                        if (pack_alignment > 0 && field_align > pack_alignment)
                            field_align = pack_alignment;

                        /* GCC: an unnamed bit-field never affects alignment */
                        const bool named_bitfield = md->declarator != NULL && md->declarator->name_opt != NULL;
                        if ((msvc_target || named_bitfield) && field_align > maxalign)
                            maxalign = field_align;

                        if (!msvc_target)
                        {
                            /*
                             * GCC/Clang: a bit-field goes at the next free bit; it is
                             * only moved up (to its type's alignment) when it would
                             * straddle a storage unit of its type. Under #pragma pack
                             * that straddle rule is dropped altogether. So
                             *   struct { char a; int b:20; char c; }
                             * has b at bits 8..27 of the first int unit and c at
                             * byte 4 (size 8), and
                             *   struct { unsigned char a:3; unsigned int b:9; }
                             * has b at bits 3..11 (size 4).
                             * State is kept as whole bytes in `size` plus 0-7 bits in
                             * bf_bits_used, with bf_storage_bits = 8 while a partial
                             * byte is open so the flushes elsewhere close it as
                             * exactly one byte. A zero-width bit-field aligns to its
                             * type's natural alignment even when packed.
                             */
                            if (bit_width == 0)
                            {
                                if (bf_bits_used > 0)
                                {
                                    if (!is_union)
                                        size += 1;
                                    bf_bits_used = 0;
                                    bf_storage_bits = 0;
                                }
                                if (!is_union && field_type_size > 0 && size % field_type_size != 0)
                                    size += field_type_size - (size % field_type_size);
                            }
                            else if (is_union)
                            {
                                size_t unit_bytes = pack_alignment > 0 ?
                                    ((size_t)bit_width + 7) / 8 : field_type_size;
                                if (unit_bytes > size)
                                    size = unit_bytes;
                            }
                            else
                            {
                                if (target->lcc_like_bitfield_layout && !bf_run_open &&
                                    field_align > 0 && size % field_align != 0)
                                {
                                    /* LCC: a bit-field after a non-bit-field member starts a new unit */
                                    size += field_align - (size % field_align);
                                }
                                bf_run_open = true;
                                size_t bit = size * 8 + bf_bits_used;
                                size_t unit_bits = field_type_size * 8;
                                if (pack_alignment == 0 && unit_bits > 0 &&
                                    bit / unit_bits != (bit + (size_t)bit_width - 1) / unit_bits)
                                {
                                    bit += unit_bits - (bit % unit_bits);
                                }
                                if (md->declarator && md->declarator->name_opt &&
                                    strcmp(md->declarator->name_opt->lexeme, member) == 0)
                                {
                                    *sz = bit / 8;
                                    if (p_member_type_out)
                                    {
                                        *p_member_type_out = type_dup(&md->declarator->object.type);
                                    }
                                    return SIZEOF_RESULT_BITFIELD;
                                }

                                bit += (size_t)bit_width;
                                size = bit / 8;
                                bf_bits_used = bit % 8;
                                bf_storage_bits = bf_bits_used > 0 ? 8 : 0;
                            }
                        }
                        else if (bit_width == 0)
                        {
                            /* zero-width: flush current storage unit */
                            if (bf_bits_used > 0)
                            {
                                if (!is_union)
                                    size += bf_storage_bits / 8;
                                bf_bits_used = 0;
                                bf_storage_bits = 0;
                            }
                        }
                        else
                        {
                            const bool need_new_unit =
                                bf_storage_bits == 0 ||
                                bf_bits_used + bit_width > bf_storage_bits ||
                                (msvc_target && bf_storage_bits != storage_bits);

                            if (need_new_unit)
                            {
                                bool merged = false;
                                if (!msvc_target &&
                                    bf_bits_used > 0 &&
                                    storage_bits > bf_storage_bits &&
                                    bf_bits_used + bit_width <= storage_bits)
                                {
                                    if (!is_union && field_align > 0 && size % field_align != 0)
                                        size += field_align - (size % field_align);
                                    bf_storage_bits = storage_bits;
                                    merged = true;
                                }

                                if (!merged)
                                {
                                    if (bf_bits_used > 0 && !is_union)
                                        size += bf_storage_bits / 8;
                                    if (!is_union && field_align > 0 && size % field_align != 0)
                                        size += field_align - (size % field_align);
                                    bf_storage_bits = storage_bits;
                                    bf_bits_used = 0;
                                }
                            }

                            /*
                             * Named bitfield: report byte offset of its storage unit
                             * but tell the caller it is a bit-field (n3958 constraint:
                             * the member-designator shall not designate a bit-field)
                             */
                            if (md->declarator && md->declarator->name_opt &&
                                strcmp(md->declarator->name_opt->lexeme, member) == 0)
                            {
                                *sz = is_union ? 0 : size; /* every union member starts at offset 0 */
                                if (p_member_type_out)
                                {
                                    *p_member_type_out = type_dup(&md->declarator->object.type);
                                }
                                return SIZEOF_RESULT_BITFIELD;
                            }

                            bf_bits_used += (size_t)bit_width;
                        }
                    }
                    else if (md->declarator)
                    {
                        /* Normal (non-bitfield) member — flush any open bitfield unit first */
                        bf_run_open = false;
                        if (bf_bits_used > 0)
                        {
                            if (!is_union)
                                size += bf_storage_bits / 8;
                            bf_bits_used = 0;
                            bf_storage_bits = 0;
                        }

                        assert(md->declarator->name_opt != NULL);

                        size_t align = type_get_alignof(&md->declarator->object.type, target);
                        if (pack_alignment > 0 && align > pack_alignment)
                            align = pack_alignment;
                        if (md->declarator->gcc_packed)
                            align = 1;

                        if (align == 0)
                          throw;

                        if (align > maxalign)
                            maxalign = align;

                        if (!is_union && size % align != 0)
                            size += align - (size % align);

                        if (strcmp(md->declarator->name_opt->lexeme, member) == 0) //lint 33 assert line 2737
                        {
                            *sz = is_union ? 0 : size; /* every union member starts at offset 0 */
                            if (p_member_type_out)
                            {
                                *p_member_type_out = type_dup(&md->declarator->object.type);
                            }
                            return SIZEOF_RESULT_OK;
                        }

                        size_t item_size = 0;
                        sizeof_result = type_get_sizeof(&md->declarator->object.type, &item_size, target);
                        if (sizeof_result != 0)
                            throw;

                        if (is_union)
                        {
                            if (item_size > size)
                                size = item_size;
                        }
                        else
                        {
                            size += item_size;
                        }
                    }
                    else
                    {
                        sizeof_result = SIZEOF_RESULT_INCOMPLETE;
                        throw;
                    }

                    md = md->next;
                }
            }
            else if (d->specifier_qualifier_list)
            {
                /* Flush any open bitfield unit before an anonymous struct/union */
                bf_run_open = false;
                if (bf_bits_used > 0)
                {
                    if (!is_union)
                        size += bf_storage_bits / 8;
                    bf_bits_used = 0;
                    bf_storage_bits = 0;
                }

                if (d->specifier_qualifier_list->struct_or_union_specifier)
                {
                    struct type t = { 0 };
                    t.category = TYPE_CATEGORY_ITSELF;
                    t.struct_or_union_specifier = d->specifier_qualifier_list->struct_or_union_specifier;
                    t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;

                    size_t align = type_get_alignof(&t, target);
                    if (pack_alignment > 0 && align > pack_alignment)
                        align = pack_alignment;

                    if (align == 0) throw;
                    if (align > maxalign)
                        maxalign = align;

                    if (!is_union && size % align != 0)
                        size += align - (size % align);

                    /* the member may live inside this anonymous struct/union */
                    struct struct_or_union_specifier* p_inner_complete =
                        get_complete_struct_or_union_specifier(d->specifier_qualifier_list->struct_or_union_specifier);
                    if (p_inner_complete)
                    {
                        size_t inner_offset = 0;
                        enum sizeof_result inner_result =
                            get_offsetof_struct(p_inner_complete, member, &inner_offset, p_member_type_out, target);
                        if (inner_result == SIZEOF_RESULT_OK || inner_result == SIZEOF_RESULT_BITFIELD)
                        {
                            *sz = (is_union ? 0 : size) + inner_offset;
                            type_destroy(&t);
                            return inner_result;
                        }
                    }

                    size_t item_size = 0;

                    sizeof_result = type_get_sizeof(&t, &item_size, target);
                    if (sizeof_result != 0)
                        throw;

                    if (is_union)
                    {
                        if (item_size > size)
                            size = item_size;
                    }
                    else
                    {
                        if (item_size > SIZE_MAX - size)
                        {
                            sizeof_result = SIZEOF_RESULT_OVERLOW;
                            throw;
                        }
                        size += item_size;
                    }
                    type_destroy(&t);
                }
                else
                {
                    sizeof_result = SIZEOF_RESULT_INCOMPLETE;
                    throw;
                }
            }

            d = d->next;
        }

        sizeof_result = SIZEOF_RESULT_INCOMPLETE; /* member not found */
    }
    catch
    {
        return sizeof_result;
    }

    return sizeof_result;
}

enum sizeof_result get_sizeof_struct(struct struct_or_union_specifier* complete_struct_or_union_specifier, size_t* sz, const struct platform* target)
{
    enum sizeof_result sizeof_result = SIZEOF_RESULT_OK;
    const bool msvc_target = target->msvc_like_bitfield_layout;

    /* #pragma pack(n) caps every member's alignment at n */
    const size_t pack_alignment = complete_struct_or_union_specifier->pack_alignment;

    const bool is_union =
        (complete_struct_or_union_specifier->first_token->type == TK_KEYWORD_UNION);

    if (struct_or_union_specifier_is_short(complete_struct_or_union_specifier))
    {
        /* abstract struct: only the common initial members of the listed structs */
        struct struct_or_union_specifier* p_first_struct = get_short_struct_first_struct(complete_struct_or_union_specifier);
        const int common_count = short_struct_common_member_count(complete_struct_or_union_specifier, target);
        size_t short_size = 0;
        size_t short_align = 1;
        for (int i = 0; p_first_struct && i < common_count && sizeof_result == SIZEOF_RESULT_OK; i++)
        {
            struct member_declarator* p_common = find_member_declarator_by_index(&p_first_struct->member_declaration_list, i);
            if (p_common && p_common->declarator)
            {
                size_t member_size = 0;
                sizeof_result = type_get_sizeof(&p_common->declarator->object.type, &member_size, target);
                const size_t member_align = type_get_alignof(&p_common->declarator->object.type, target);
                if (member_align > short_align)
                    short_align = member_align;
                short_size = (short_size + member_align - 1) / member_align * member_align + member_size;
            }
        }
        *sz = (short_size + short_align - 1) / short_align * short_align;
        return sizeof_result;
    }

    size_t size = 0;
    try
    {
        size_t maxalign = 0;

        /*
         * Bitfield packing state.
         * bf_storage_bits: width in bits of the current storage unit (e.g. 32 for int).
         * bf_bits_used:    how many of those bits have been consumed so far.
         * When bf_bits_used > 0 a storage unit has been "opened" but not yet
         * added to `size`.
         */
        size_t bf_storage_bits = 0;
        size_t bf_bits_used = 0;
        bool bf_run_open = false; /* previous member was a bit-field */

        struct member_declaration* d = complete_struct_or_union_specifier->member_declaration_list.head;
        while (d)
        {
            if (d->member_declarator_list_opt)
            {
                struct member_declarator* md = d->member_declarator_list_opt->head;
                while (md)
                {
                    if (md->constant_expression)
                    {
                        /*
                         * Bitfield member:  declarator opt : constant-expression
                         *
                         * The declarator may be absent for unnamed bitfields.
                         * The underlying storage unit is the declared type (or int
                         * for unnamed bitfields that carry no declarator).
                         */
                        unsigned long long bit_width =
                            object_to_unsigned_long_long(&md->constant_expression->object);

                        size_t field_type_size = 0;
                        if (md->declarator)
                        {
                            enum storage_class_specifier_flags before = md->declarator->object.type.storage_class_specifier_flags;
                            md->declarator->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;
                            sizeof_result = type_get_sizeof(&md->declarator->object.type, &field_type_size, target);
                            md->declarator->object.type.storage_class_specifier_flags = before;

                            if (sizeof_result != SIZEOF_RESULT_OK)
                                throw;
                        }
                        else
                        {
                            /* unnamed bitfield — use int as the storage unit */
                            field_type_size = target->int_n_bits / 8;
                        }

                        size_t field_align = field_type_size;
                        size_t storage_bits = field_type_size * 8;

                        if (pack_alignment > 0 && field_align > pack_alignment)
                            field_align = pack_alignment;

                        /* GCC: an unnamed bit-field never affects alignment */
                        const bool named_bitfield = md->declarator != NULL && md->declarator->name_opt != NULL;
                        if ((msvc_target || named_bitfield) && field_align > maxalign)
                            maxalign = field_align;

                        if (!msvc_target)
                        {
                            /*
                             * GCC/Clang: a bit-field goes at the next free bit; it is
                             * only moved up (to its type's alignment) when it would
                             * straddle a storage unit of its type. Under #pragma pack
                             * that straddle rule is dropped altogether. So
                             *   struct { char a; int b:20; char c; }
                             * has b at bits 8..27 of the first int unit and c at
                             * byte 4 (size 8), and
                             *   struct { unsigned char a:3; unsigned int b:9; }
                             * has b at bits 3..11 (size 4).
                             * State is kept as whole bytes in `size` plus 0-7 bits in
                             * bf_bits_used, with bf_storage_bits = 8 while a partial
                             * byte is open so the flushes elsewhere close it as
                             * exactly one byte. A zero-width bit-field aligns to its
                             * type's natural alignment even when packed.
                             */
                            if (bit_width == 0)
                            {
                                if (bf_bits_used > 0)
                                {
                                    if (!is_union)
                                        size += 1;
                                    bf_bits_used = 0;
                                    bf_storage_bits = 0;
                                }
                                if (!is_union && field_type_size > 0 && size % field_type_size != 0)
                                    size += field_type_size - (size % field_type_size);
                            }
                            else if (is_union)
                            {
                                size_t unit_bytes = pack_alignment > 0 ?
                                    ((size_t)bit_width + 7) / 8 : field_type_size;
                                if (unit_bytes > size)
                                    size = unit_bytes;
                            }
                            else
                            {
                                if (target->lcc_like_bitfield_layout && !bf_run_open &&
                                    field_align > 0 && size % field_align != 0)
                                {
                                    /* LCC: a bit-field after a non-bit-field member starts a new unit */
                                    size += field_align - (size % field_align);
                                }
                                bf_run_open = true;
                                size_t bit = size * 8 + bf_bits_used;
                                size_t unit_bits = field_type_size * 8;
                                if (pack_alignment == 0 && unit_bits > 0 &&
                                    bit / unit_bits != (bit + (size_t)bit_width - 1) / unit_bits)
                                {
                                    bit += unit_bits - (bit % unit_bits);
                                }
                                md->bit_offset = bit;
                                bit += (size_t)bit_width;
                                size = bit / 8;
                                bf_bits_used = bit % 8;
                                bf_storage_bits = bf_bits_used > 0 ? 8 : 0;
                            }
                        }
                        else if (bit_width == 0)
                        {
                            /*
                             * Zero-width unnamed bitfield (e.g. "int : 0;"):
                             * flush the current storage unit so the next bitfield
                             * starts on a fresh storage-unit boundary.
                             */
                            if (bf_bits_used > 0)
                            {
                                if (!is_union)
                                    size += bf_storage_bits / 8;
                                bf_bits_used = 0;
                                bf_storage_bits = 0;
                            }
                        }
                        else
                        {
                            /*
                             * Decide whether to open a new storage unit.
                             *
                             * MSVC (msvc_like_bitfield_layout):
                             *   A new unit is required when:
                             *     (a) no unit is open yet,
                             *     (b) bits do not fit in remaining capacity, OR
                             *     (c) the declared type size differs from the
                             *         current storage unit size.
                             *   Rule (c) means type changes always force a flush,
                             *   even when the bits would still fit.
                             *
                             * GCC (all other targets):
                             *   A new unit is required only for (a) and (b).
                             *   Additionally, when a new unit IS needed and the
                             *   current field's declared type is larger than the
                             *   previous unit, GCC re-evaluates whether ALL bits
                             *   accumulated so far (bf_bits_used + bit_width) fit
                             *   inside the larger type.  If they do, the previous
                             *   content is merged into the new, larger unit without
                             *   flushing — matching the GCC cross-type packing
                             *   behaviour observed for e.g.:
                             *     struct { unsigned char a:3; unsigned int b:9; }
                             *   which GCC lays out as a single int unit (size 4),
                             *   while MSVC uses a char unit + int unit (size 8).
                             */
                            const bool need_new_unit =
                                bf_storage_bits == 0 ||
                                bf_bits_used + bit_width > bf_storage_bits ||
                                (msvc_target && bf_storage_bits != storage_bits);

                            if (need_new_unit)
                            {
                                /*
                                 * GCC cross-type merge: if the new field's storage
                                 * unit is larger than the current one, and ALL bits
                                 * (previously accumulated + incoming) fit inside it,
                                 * absorb the old content into the new unit instead
                                 * of flushing a separate unit to `size`.
                                 */
                                bool merged = false;
                                if (!msvc_target &&
                                    bf_bits_used > 0 &&
                                    storage_bits > bf_storage_bits &&
                                    bf_bits_used + bit_width <= storage_bits)
                                {
                                    /* upgrade the open unit to the larger type */
                                    /* align `size` for the upgraded unit */
                                    if (!is_union && field_align > 0 && size % field_align != 0)
                                        size += field_align - (size % field_align);
                                    bf_storage_bits = storage_bits;
                                    merged = true;
                                }

                                if (!merged)
                                {
                                    /* flush the previous storage unit */
                                    if (bf_bits_used > 0 && !is_union)
                                        size += bf_storage_bits / 8;

                                    /* align `size` for the new storage unit */
                                    if (!is_union && field_align > 0 && size % field_align != 0)
                                        size += field_align - (size % field_align);

                                    bf_storage_bits = storage_bits;
                                    bf_bits_used = 0;
                                }
                            }
                            /* a union keeps its open unit at offset 0 */
                            md->bit_offset = is_union ? 0 : size * 8 + bf_bits_used;
                            bf_bits_used += (size_t)bit_width;
                        }
                    }
                    else if (md->declarator)
                    {
                        /*
                         * Normal (non-bitfield) member.
                         * First flush any open bitfield storage unit.
                         */
                        bf_run_open = false;
                        if (bf_bits_used > 0)
                        {
                            if (!is_union)
                                size += bf_storage_bits / 8;
                            bf_bits_used = 0;
                            bf_storage_bits = 0;
                        }

                        size_t align = type_get_alignof(&md->declarator->object.type, target);
                        if (pack_alignment > 0 && align > pack_alignment)
                            align = pack_alignment;
                        if (md->declarator->gcc_packed)
                            align = 1;

                        if (align == 0) 
                          throw;

                        if (align > maxalign)
                            maxalign = align;

                        if (!is_union && size % align != 0)
                            size += align - (size % align);

                        md->bit_offset = is_union ? 0 : size * 8;

                        size_t item_size = 0;
                        sizeof_result = type_get_sizeof(&md->declarator->object.type, &item_size, target);
                        switch (sizeof_result)
                        {
                        case SIZEOF_RESULT_OK:
                            break;
                        case SIZEOF_RESULT_OVERLOW:
                        case SIZEOF_RESULT_RUNTIME:
                        case SIZEOF_RESULT_FUNCTION:
                        case SIZEOF_RESULT_BITFIELD:
                            throw;

                        case SIZEOF_RESULT_INCOMPLETE:
                            /* handle C99 flexible array members */
                            if (md->next == NULL && d && d->next == NULL)
                            {
                                if (type_get_category(&md->declarator->object.type) == TYPE_CATEGORY_ARRAY)
                                {
                                    /*
                                      struct X {
                                        int i;
                                        double data[];
                                      };
                                    */
                                    sizeof_result = SIZEOF_RESULT_OK;
                                    item_size = 0;
                                }
                            }
                            else
                            {
                                throw;
                            }
                            break;
                        }

                        if (is_union)
                        {
                            if (item_size > size)
                                size = item_size;
                        }
                        else
                        {
                            size += item_size;
                        }
                    }
                    else
                    {
                        sizeof_result = SIZEOF_RESULT_INCOMPLETE;
                        throw;
                    }
                    md = md->next;
                }
            }
            else if (d->specifier_qualifier_list)
            {
                /* Flush any open bitfield storage unit before an anonymous struct/union */
                bf_run_open = false;
                if (bf_bits_used > 0)
                {
                    if (!is_union)
                        size += bf_storage_bits / 8;
                    bf_bits_used = 0;
                    bf_storage_bits = 0;
                }

                if (d->specifier_qualifier_list->struct_or_union_specifier)
                {
                    struct type t = { 0 };
                    t.category = TYPE_CATEGORY_ITSELF;
                    t.struct_or_union_specifier = d->specifier_qualifier_list->struct_or_union_specifier;
                    t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;

                    size_t align = type_get_alignof(&t, target);
                    if (pack_alignment > 0 && align > pack_alignment)
                        align = pack_alignment;

                    if (align == 0)
                      throw;
                      
                    if (align > maxalign)
                        maxalign = align;

                    if (!is_union && size % align != 0)
                        size += align - (size % align);

                    size_t item_size = 0;

                    sizeof_result = type_get_sizeof(&t, &item_size, target);
                    if (sizeof_result != 0)
                        throw;

                    if (is_union)
                    {
                        if (item_size > size)
                            size = item_size;
                    }
                    else
                    {
                        if (item_size > SIZE_MAX - size)
                        {
                            sizeof_result = SIZEOF_RESULT_OVERLOW;
                            throw;
                        }
                        size += item_size;
                    }
                    type_destroy(&t);
                }
                else
                {
                    sizeof_result = SIZEOF_RESULT_INCOMPLETE;
                    throw;
                }
            }

            d = d->next; 
        }

        /* Flush any trailing open bitfield storage unit */
        if (bf_bits_used > 0)
        {
            if (is_union)
            {
                /* For a union, the bitfield storage unit contributes to the max size */
                size_t unit_bytes = bf_storage_bits / 8;
                if (unit_bytes > size)
                    size = unit_bytes;
            }
            else
            {
                size += bf_storage_bits / 8;
            }
        }

        /* __attribute__((aligned(n))) on the struct only ever raises it */
        if ((size_t)complete_struct_or_union_specifier->aligned_attribute > maxalign)
            maxalign = complete_struct_or_union_specifier->aligned_attribute;

        if (maxalign != 0)
        {
            if (size % maxalign != 0)
            {
                size += maxalign - (size % maxalign);
            }
        }
        else
        {
            sizeof_result = SIZEOF_RESULT_INCOMPLETE;
            throw;
        }
    }
    catch
    {
        return sizeof_result;
    }

    *sz = size;
    return sizeof_result;
}

size_t type_get_alignof(const struct type* p_type, const struct platform* target);
size_t get_alignof_struct(struct struct_or_union_specifier* complete_struct_or_union_specifier, const struct platform* target)
{
    const bool msvc_target = target->msvc_like_bitfield_layout;

    if (struct_or_union_specifier_is_short(complete_struct_or_union_specifier))
    {
        /* abstract struct: alignment of the common initial members */
        struct struct_or_union_specifier* p_first_struct = get_short_struct_first_struct(complete_struct_or_union_specifier);
        const int common_count = short_struct_common_member_count(complete_struct_or_union_specifier, target);
        size_t short_align = 1;
        for (int i = 0; p_first_struct && i < common_count; i++)
        {
            struct member_declarator* p_common = find_member_declarator_by_index(&p_first_struct->member_declaration_list, i);
            if (p_common && p_common->declarator)
            {
                const size_t member_align = type_get_alignof(&p_common->declarator->object.type, target);
                if (member_align > short_align)
                    short_align = member_align;
            }
        }
        return short_align;
    }

    size_t align = 0;
    struct member_declaration* d = complete_struct_or_union_specifier->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->declarator && !md->constant_expression)
                {
                    /*
                     * Normal (non-bitfield) member: always contributes to alignment
                     * on both GCC and MSVC. __attribute__((packed)) on it: 1.
                     */
                    size_t temp_align = md->declarator->gcc_packed ? 1 :
                        type_get_alignof(&md->declarator->object.type, target);
                    if (temp_align > align)
                        align = temp_align;
                }
                else if (md->declarator && md->declarator->name_opt && md->constant_expression)
                {
                    /*
                     * Named bitfield member.
                     *
                     * GCC (struct and union): the storage-unit type always contributes
                     * to alignment, matching a normal member of that type.
                     *
                     * MSVC struct: bitfields contribute their storage-unit type alignment.
                     *   struct ExactFit { unsigned int a:8; b:8; c:8; d:8; };
                     *   alignof(ExactFit) == 4   (alignment of unsigned int)
                     *
                     * MSVC union: bitfields do NOT contribute to alignment.
                     * A union whose members are all bitfields gets alignof == 1 on MSVC.
                     *   union BitUnion { unsigned int lo:16; unsigned int hi:16; };
                     *   sizeof(BitUnion)  == 4   (one int storage unit)
                     *   alignof(BitUnion) == 1   (MSVC) vs 4 (GCC)
                     */
                    const bool is_union =
                        (complete_struct_or_union_specifier->first_token->type == TK_KEYWORD_UNION);
                    if (!msvc_target || !is_union)
                    {
                        size_t temp_align = type_get_alignof(&md->declarator->object.type, target);
                        if (temp_align > align)
                            align = temp_align;
                    }
                    /* MSVC union: skip — bitfields do not affect union alignment */
                }
                else if (md->constant_expression)
                {
                    /*
                     * Unnamed bitfield (e.g. "int : 3;" or "int : 0;").
                     * Neither GCC (SysV ABI: unnamed bit-fields' types do not
                     * affect the alignment of a structure) nor MSVC counts it.
                     */
                }
                /* else: truly empty slot — nothing to contribute */
                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list)
        {
            /*We don't have the declarator like in */
            /*
              struct X {
                union {
                    struct {
                        int Zone;
                    };
                    int Value;
                };
            };
            static_assert(alignof(struct X) == 1);
            */

            /*so we create a type using only specifiers*/

            struct type type = { 0 };

            type.type_specifier_flags = d->specifier_qualifier_list->type_specifier_flags;
            type.bitint_width = d->specifier_qualifier_list->bitint_width;

            type.enum_specifier = d->specifier_qualifier_list->enum_specifier;
            type.struct_or_union_specifier = d->specifier_qualifier_list->struct_or_union_specifier;


            size_t temp_align = type_get_alignof(&type, target);
            if (temp_align > align)
            {
                align = temp_align;
            }

            type_destroy(&type);
        }
        else
        {
            /*static_assert*/
        }
        d = d->next;
    }

    /*
     * If all members are bitfields and the target is MSVC, `align` is still 0
     * here because bitfields were skipped. Fall back to 1 (minimum alignment).
     * GCC always has at least one member contributing, so align > 0 there.
     */
    if (align == 0)
        align = 1;

    /* #pragma pack(n) caps every member's alignment at n, so the struct's too */
    const size_t pack_alignment = complete_struct_or_union_specifier->pack_alignment;
    if (pack_alignment > 0 && align > pack_alignment)
        align = pack_alignment;

    /* __attribute__((aligned(n))) on the struct only ever raises it */
    if ((size_t)complete_struct_or_union_specifier->aligned_attribute > align)
        align = complete_struct_or_union_specifier->aligned_attribute;

    return align;
}


size_t type_get_alignof(const struct type* p_type, const struct platform* target)
{
    size_t align = 0;

    enum type_category category = type_get_category(p_type);

    if (category == TYPE_CATEGORY_POINTER)
    {
        align = target->pointer_alignment;
    }
    else if (category == TYPE_CATEGORY_FUNCTION)
    {
        align = SIZE_MAX - 1;
        //seterror(error, "sizeof function");
    }
    else if (category == TYPE_CATEGORY_ITSELF)
    {
        if (p_type->type_specifier_flags & TYPE_SPECIFIER_CHAR)
        {
            align = target->char_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL)
        {
            align = target->bool_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_SHORT)
        {
            align = target->short_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_BITINT)
        {
            /* implementation-defined: the alignment of the standard type it is lowered to */
            struct type lowered = { 0 };
            lowered.category = TYPE_CATEGORY_ITSELF;
            lowered.type_specifier_flags = bitint_lowered_type_specifier_flags(p_type->bitint_width, false, target);
            align = type_get_alignof(&lowered, target);
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
        {
            const struct enum_specifier* p_complete_enum = NULL;
            if (p_type->enum_specifier)
            {
                p_complete_enum = get_complete_enum_specifier(p_type->enum_specifier);
            }

            if (p_complete_enum != NULL)
            {
                align = type_get_alignof(&p_complete_enum->integer_type, target);
            }
            else
            {
                align = target->int_alignment;
            }
        }
        else if (p_type->type_specifier_flags == (TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_DOUBLE))
        {
            //before 
            align = target->long_double_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_LONG)
        {
            align = target->long_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_LONG_LONG)
        {
            align = target->long_long_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_INT128)
        {
            align = target->int128_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_INT) //must be after long
        {
            align = target->int_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_FLOAT)
        {
            align = target->float_alignment;
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
        {
            align = target->double_alignment;
        }

        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_GCC__BUILTIN_VA_LIST)
        {
#if __GNUC__
            align = _Alignof(__builtin_va_list);
#else
            align = target->pointer_alignment;
#endif
        }
        else if (p_type->type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION)
        {
            if (p_type->struct_or_union_specifier)
            {
                struct struct_or_union_specifier* p_complete =
                    get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

                align = 1;
                if (p_complete)
                {
                    align = get_alignof_struct(p_complete, target);
                }
                else
                {
                    align = SIZE_MAX - 2;
                }
            }
            else
            {
                align = SIZE_MAX - 2;
                assert(false);
            }
        }
        else if (p_type->type_specifier_flags == TYPE_SPECIFIER_NONE)
        {
            align = SIZE_MAX - 3;
            //seterror(error, "type information is missing");
        }
        else if (p_type->type_specifier_flags == TYPE_SPECIFIER_VOID)
        {
            align = 1;
        }
        else if (p_type->type_specifier_flags == TYPE_SPECIFIER_NULLPTR_T)
        {
            align = target->pointer_alignment;
        }
        else
        {
            assert(false);
        }
    }
    else if (category == TYPE_CATEGORY_ARRAY)
    {

        struct type type = get_array_item_type(p_type);
        align = type_get_alignof(&type, target);
        type_destroy(&type);
    }

    /*
        _Alignas(n) / __attribute__((aligned(n))) only ever raise the
        alignment: _Alignas below the natural one is a constraint violation,
        and GCC ignores a smaller aligned(n).
    */
    if (category == TYPE_CATEGORY_ITSELF || category == TYPE_CATEGORY_ARRAY)
    {
        size_t requested = alignment_flags_to_value(p_type->alignment_specifier_flags);
        if (requested > align)
            align = requested;
    }

    assert(align > 0);
    return align;
}

enum sizeof_result type_get_offsetof(const struct type* p_type, const char* member, size_t* size, struct type* _Opt p_member_type_out, const struct platform* target)
{
    *size = 0; //out

    const enum type_category category = type_get_category(p_type);

    if (category != TYPE_CATEGORY_ITSELF)
    {
        *size = sizeof(void*);
        return SIZEOF_RESULT_FUNCTION;
    }

    if (!(p_type->type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION))
    {
        return SIZEOF_RESULT_INCOMPLETE;
    }

    if (p_type->struct_or_union_specifier == NULL)
    {
        return SIZEOF_RESULT_INCOMPLETE;
    }

    struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

    if (p_complete == NULL)
        return SIZEOF_RESULT_INCOMPLETE;

    return get_offsetof_struct(p_complete, member, size, p_member_type_out, target);
}

enum sizeof_result type_get_sizeof(const struct type* p_type, size_t* size, const struct platform* target)
{
    *size = 0; //out

    /* sizeof applied to a bitfield member is ill-formed in C */
    if (type_is_bitfield(p_type))
        return SIZEOF_RESULT_BITFIELD;

    const enum type_category category = type_get_category(p_type);

    if (category == TYPE_CATEGORY_POINTER)
    {
        *size = target->pointer_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (category == TYPE_CATEGORY_FUNCTION)
    {
        *size = target->pointer_n_bits / 8;
        return SIZEOF_RESULT_FUNCTION;
    }

    if (category == TYPE_CATEGORY_ARRAY)
    {
        if (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)
        {
            //void f(int a[2])            
            *size = target->pointer_n_bits / 8;
            return SIZEOF_RESULT_OK;
        }
        else
        {
            if (p_type->array_num_elements <= 0)
            {
                if (p_type->p_array_num_elements_expression == NULL)
                {
                    /*
                      'int a[];' may be completed by a later declaration
                      ('int a[2];'), just like an incomplete tag is completed
                      by a later definition. Issue #333.
                    */
                    const struct type* p_complete = type_get_complete_array(p_type);
                    if (p_complete != NULL)
                    {
                        return type_get_sizeof(p_complete, size, target);
                    }

                    /* int [] */
                    return SIZEOF_RESULT_INCOMPLETE;
                }

                if (object_is_zero(&p_type->p_array_num_elements_expression->object))
                {
                    /*
                    *  MSVC, GCC, clang..have it
                    *  int[0]
                    */
                }
                else
                {
                    /* int [expression] */
                    return SIZEOF_RESULT_RUNTIME;
                }
            }
            unsigned long long arraysize = p_type->array_num_elements;
            struct type type = get_array_item_type(p_type);

            size_t sz = 0;

            const enum sizeof_result er = type_get_sizeof(&type, &sz, target);
            if (er != SIZEOF_RESULT_OK)
            {
                type_destroy(&type);
                return er;
            }
            type_destroy(&type);


            unsigned long long result = 0;
            if (unsigned_long_long_mul(&result, sz, arraysize))
            {
#if !defined(__CATALINA__)
#if SIZE_MAX < 0xFFFFFFFFFFFFFFFFULL
                /*
                    Only meaningful when size_t is narrower than unsigned long
                    long -- on a 64-bit host SIZE_MAX == ULLONG_MAX, so
                    `result` (itself an unsigned long long) can never exceed
                    it and this branch is unreachable by construction. Left
                    compiled in for a 64-bit `result` it confused the flow
                    analyzer into also mis-marking the unrelated MSVC cap
                    check below as unreachable.
                */
                if (result > SIZE_MAX)
                {
                    return SIZEOF_RESULT_OVERLOW;
                }
#endif
#endif

                /*
                  MSVC caps a single object at 0x7FFFFFFF (~2GB) bytes even
                  when targeting x64, independent of the 64-bit size_t range
                  (C2089 'identifier': type too large -- e.g.
                  char huge_array[0x7fffffffU][0x7fffffffU]; whose total size
                  is well within SIZE_MAX but still rejected). GCC/clang
                  targets do not share this limit, so only enforce it there.
                */
                if (target->msvc_like_object_size_limit &&
                    result > 0x7FFFFFFFULL)
                {
                    return SIZEOF_RESULT_OVERLOW;
                }

                *size = (size_t)result;
            }
            else
            {
                return SIZEOF_RESULT_OVERLOW;
            }
            return SIZEOF_RESULT_OK;
        }
    }

    assert(category == TYPE_CATEGORY_ITSELF);

    if (p_type->array_num_elements > 0)
    {
        //sizeof aplied to bitfield
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_CHAR)
    {
        *size = target->char_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL)
    {
        *size = target->bool_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_SHORT)
    {
        *size = target->short_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_BITINT)
    {
        /* implementation-defined: the size of the standard type it is lowered to */
        struct type lowered = { 0 };
        lowered.category = TYPE_CATEGORY_ITSELF;
        lowered.type_specifier_flags = bitint_lowered_type_specifier_flags(p_type->bitint_width, false, target);
        return type_get_sizeof(&lowered, size, target);
    }

    else if (p_type->type_specifier_flags & TYPE_SPECIFIER_GCC__BUILTIN_VA_LIST)
    {
#if __GNUC__
        * size = sizeof(__builtin_va_list);
#else
        * size = target->pointer_n_bits / 8;
#endif
        return SIZEOF_RESULT_OK;
    }

    /*must be before long*/
    if (p_type->type_specifier_flags == (TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_DOUBLE))
    {
        *size = target->long_double_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_LONG)
    {
        *size = target->long_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_LONG_LONG)
    {
        *size = target->long_long_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_INT128)
    {
        *size = target->int128_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_INT) //must be after long
    {
        //typedef long unsigned int uint64_t;
        *size = target->int_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_FLOAT)
    {
        *size = target->float_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_DOUBLE)
    {
        *size = target->double_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }



    if (p_type->type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION)
    {
        if (p_type->struct_or_union_specifier == NULL)
        {
            return SIZEOF_RESULT_INCOMPLETE;
        }

        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier);

        if (p_complete == NULL)
            return SIZEOF_RESULT_INCOMPLETE;

        return get_sizeof_struct(p_complete, size, target);
    }

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
    {
        if (p_type->enum_specifier)
        {
            const struct enum_specifier* p_complete_enum = get_complete_enum_specifier(p_type->enum_specifier);
            if (p_complete_enum == NULL)
            {
                return SIZEOF_RESULT_INCOMPLETE;
            }

            enum sizeof_result result = type_get_sizeof(&p_complete_enum->integer_type, size, target);
            return result;
        }
        else
        {
            *size = target->int_n_bits / 8;
        }
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_NONE)
    {
        *size = 0;
        return SIZEOF_RESULT_INCOMPLETE;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_VOID)
    {
        *size = 1;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_NULLPTR_T)
    {
        *size = target->pointer_n_bits / 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_DECIMAL32)
    {
        *size = 4;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_DECIMAL64)
    {
        *size = 8;
        return SIZEOF_RESULT_OK;
    }

    if (p_type->type_specifier_flags == TYPE_SPECIFIER_DECIMAL128)
    {
        *size = 16;
        return SIZEOF_RESULT_OK;
    }


    return SIZEOF_RESULT_INCOMPLETE;
}

void type_get_integer_range(const struct type* p_type, const struct platform* target, long long* min, unsigned long long* max)
{
    const struct type* p_effective_type = p_type;
    bool is_signed = true;
    int n_bits = target_get_num_of_bits(target, TYPE_SIGNED_INT); /*fallback: int*/

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_ENUM)
    {
        const struct enum_specifier* p_complete_enum = NULL;

        if (p_type->enum_specifier)
        {
            p_complete_enum = get_complete_enum_specifier(p_type->enum_specifier);
        }

        if (p_complete_enum != NULL)
        {
            p_effective_type = &p_complete_enum->integer_type;
        }
    }

    size_t sz = 0;
    if (type_get_sizeof(p_effective_type, &sz, target) == SIZEOF_RESULT_OK && sz > 0)
    {
        n_bits = (int)(sz * 8);
        is_signed = type_is_signed_integer(p_effective_type);
    }

    if (n_bits > 64)
        n_bits = 64;


    *min = is_signed ? (n_bits >= 64 ? LLONG_MIN : -(long long)(1ULL << (n_bits - 1))) : 0;
    *max = n_bits >= 64 ? ULLONG_MAX : (1ULL << n_bits) - 1;
}

void type_set_attributes(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        p_type->attributes_flags =
            pdeclarator->declaration_specifiers->attributes_flags;
    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        //p_type->type_qualifier_flags =
          //  pdeclarator->specifier_qualifier_list->ATR;
    }
}

struct type make_type_using_declarator(struct parser_ctx* ctx, struct declarator* pdeclarator);

bool function_returns_void(const struct type* p_type)
{
    struct type t = get_function_return_type(p_type);
    bool r = type_is_void(&t);
    type_destroy(&t);
    return r;
}

struct type get_function_return_type(const struct type* p_type)
{
    try
    {
        if (p_type->next == NULL)
            throw;

        if (type_is_pointer(p_type))
        {
            if (p_type->next->next == NULL)
            {
                throw;
            }

            /*pointer to function returning ... */
            struct type r = type_dup(p_type->next->next);
            return r;
        }

        /*function returning ... */
        struct type r = type_dup(p_type->next);
        return r;
    }
    catch
    {
    }
    struct type empty = { 0 };
    return empty;
}


void type_set_int(struct type* p_type)
{
    p_type->type_specifier_flags = TYPE_SPECIFIER_INT;
    p_type->type_qualifier_flags = TYPE_QUALIFIER_NONE;
    p_type->category = TYPE_CATEGORY_ITSELF;
}

struct type type_make_enumerator(const struct enumerator* enumerator)
{
    enum type_specifier_flags flags = object_type_to_type_specifier(enumerator->value.value_type) | TYPE_SPECIFIER_ENUM;
    struct type type = make_with_type_specifier_flags(flags);
    type.enum_specifier = enumerator->enum_specifier;
    return type;
}

struct type type_make_long_double()
{
    struct type t = { 0 };
    t.type_specifier_flags = TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_DOUBLE;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_double()
{
    struct type t = { 0 };
    t.type_specifier_flags = TYPE_SPECIFIER_DOUBLE;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_float()
{
    struct type t = { 0 };
    t.type_specifier_flags = TYPE_SPECIFIER_FLOAT;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_ptrdiff_t(const struct platform* target)
{
    struct type t = { 0 };
    t.type_specifier_flags = object_type_to_type_specifier(target->ptrdiff_type);
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_size_t(const struct platform* target)
{
    struct type t = { 0 };
    t.type_specifier_flags = object_type_to_type_specifier(target->size_t_type);
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type make_void_ptr_type()
{
    struct type t = { 0 };
    try
    {
        struct type* _Owner p = calloc(1, sizeof * p);
        if (p == NULL) throw;

        t.category = TYPE_CATEGORY_POINTER;
        p->category = TYPE_CATEGORY_ITSELF;
        p->type_specifier_flags = TYPE_SPECIFIER_VOID;
        t.next = p;
    }
    catch
    {

    }
    return t;
}

struct type make_void_type()
{
    struct type t = { 0 };
    t.type_specifier_flags = TYPE_SPECIFIER_VOID;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_int_bool_like()
{
    struct type t = { 0 };
    t.type_specifier_flags = TYPE_SPECIFIER_INT;
    t.attributes_flags = CAKE_HIDDEN_ATTRIBUTE_LIKE_BOOL;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type make_with_type_specifier_flags(enum type_specifier_flags f)
{
    struct type t = { 0 };
    t.type_specifier_flags = f;
    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type make_size_t_type(const struct platform* target)
{
    struct type t = { 0 };
    t.type_specifier_flags = object_type_to_type_specifier(target->size_t_type);

    t.category = TYPE_CATEGORY_ITSELF;
    return t;
}

struct type type_make_literal_string(int number_of_chars_including_zero,
    enum type_specifier_flags chartype,
    enum type_qualifier_flags qualifiers)
{
    struct type t = { 0 };

    try
    {
        struct type* _Owner p2 = calloc(1, sizeof(struct type));
        if (p2 == NULL) throw;

        t.category = TYPE_CATEGORY_ARRAY;
        t.array_num_elements = number_of_chars_including_zero;

        p2->category = TYPE_CATEGORY_ITSELF;
        p2->type_specifier_flags = chartype;
        p2->type_qualifier_flags = qualifiers;
        t.next = p2;
    }
    catch
    {
    }

    return t;
}

bool type_is_same(const struct type* a, const struct type* b, bool compare_qualifiers)
{
    return type_is_same_impl(a, b, compare_qualifiers, NULL);
}

static bool type_is_same_impl(const struct type* a,
                              const struct type* b,
                              bool compare_qualifiers,
                              const struct tag_compare_frame* _Opt p_frames)
{
    const struct type* pa = a;
    const struct type* pb = b;

    while (pa && pb)
    {
        /*
          6.2.7: an array of unknown size is compatible with an array of
          known size (the composite type is the one with the known size), so
          only a mismatch between two *known* sizes makes them different.

          A parameter of array type is adjusted to a pointer (6.7.6.3), so its
          size is not part of the type either - 'f(int a[2])' and 'f(int a[3])'
          declare the same function. It is still worth reporting, see
          type_has_different_array_parameter_size.
          issue #164
        */
        if (pa->array_num_elements != pb->array_num_elements &&
            !type_is_array_of_unknown_size(pa) &&
            !type_is_array_of_unknown_size(pb) &&
            !type_array_size_is_runtime(pa) &&
            !type_array_size_is_runtime(pb) && /* 6.7.6.2p6: int[n] is compatible with any size */
            !((pa->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER) &&
              (pb->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)))
        {
            return false;
        }

        if (pa->category != pb->category)
        {
            return false;
        }

        if (pa->bitint_width != pb->bitint_width)
        {
            return false;
        }

        bool underlying_matched = false;
        if (pa->type_specifier_flags == TYPE_SPECIFIER_ENUM)
        {
            assert(pa->enum_specifier);
            /* an incomplete enum has no known underlying type to compare against */
            const struct enum_specifier* p_complete_a = get_complete_enum_specifier(pa->enum_specifier); //lint 35 35 assert line 4149
            if (p_complete_a != NULL)
            {
                if (!type_is_same_impl(&p_complete_a->integer_type, pb, compare_qualifiers, p_frames))
                {
                    return false;
                }
                underlying_matched = true;
            }
        }

        if (pb->type_specifier_flags == TYPE_SPECIFIER_ENUM)
        {
            assert(pb->enum_specifier);
            /* an incomplete enum has no known underlying type to compare against */
            const struct enum_specifier* p_complete_b = get_complete_enum_specifier(pb->enum_specifier); //lint 35 35 assert line 4164
            if (p_complete_b != NULL)
            {
                if (!type_is_same_impl(pa, &p_complete_b->integer_type, compare_qualifiers, p_frames))
                {
                    return false;
                }
                underlying_matched = true;
            }
        }

        if (pa->enum_specifier && pb->enum_specifier)
        {
            const struct enum_specifier* pa_complete_enum = get_complete_enum_specifier(pa->enum_specifier);
            const struct enum_specifier* pb_complete_enum = get_complete_enum_specifier(pb->enum_specifier);
            if (!enum_specifier_is_same_type(pa->enum_specifier, pb->enum_specifier))
            {
                return false;
            }

            // both dont have enumerator list
            // must have same tag
            if (pa_complete_enum == NULL && pb_complete_enum == NULL && strcmp(pa->enum_specifier->tag_name, pb->enum_specifier->tag_name) != 0)
            {
                return false;
            }
        }


        if (pa->enum_specifier && !pb->enum_specifier)
        {
            //TODO enum with types
            //enum  x int
           //return false;
        }

        if (!pa->enum_specifier && pb->enum_specifier)
        {
            //TODO enum with types
            //int x enum
            //return false;
        }

        //if (pa->name_opt != pb->name_opt) return false;
        if (pa->has_static_array_size != pb->has_static_array_size)
            return false;

        if (pa->category == TYPE_CATEGORY_FUNCTION)
        {

            if (pa->params.is_var_args != pb->params.is_var_args)
            {
                return false;
            }

            if (pa->params.is_void != pb->params.is_void)
            {
                return false;
            }

            if (!pa->params.is_void && !pb->params.is_void)
            {
                const struct param* p_param_a = pa->params.head;
                const struct param* p_param_b = pb->params.head;
                while (p_param_a && p_param_b)
                {
                    /*
                      Two function types are compatible only if corresponding
                      parameter types are compatible. A parameter's top-level
                      qualifier ('void f(int)' vs 'void f(const int)', or
                      'int*' vs 'int *const') never affects the function
                      type - it only matters inside the function body - so it
                      is dropped here regardless of the caller's
                      compare_qualifiers. Qualifiers of what a parameter
                      points to are significant at every deeper level, e.g.
                      'int*' vs 'const int*' are not compatible parameter
                      types, so those are always compared strictly.
                    */
                    /*
                      'int a[const 2]' is adjusted to 'int* const a' (6.7.6.3p7),
                      so an array parameter is compared as that pointer
                    */
                    struct type a_param = type_is_array(&p_param_a->type) ?
                        type_param_array_to_pointer(&p_param_a->type) :
                        type_dup(&p_param_a->type);
                    struct type b_param = type_is_array(&p_param_b->type) ?
                        type_param_array_to_pointer(&p_param_b->type) :
                        type_dup(&p_param_b->type);
                    type_remove_all_qualifiers(&a_param);
                    type_remove_all_qualifiers(&b_param);

                    const bool same = type_is_same_impl(&a_param, &b_param, true, p_frames);

                    type_destroy(&a_param);
                    type_destroy(&b_param);

                    if (!same)
                    {
                        return false;
                    }
                    p_param_a = p_param_a->next;
                    p_param_b = p_param_b->next;
                }
                if (p_param_a != NULL || p_param_b != NULL)
                {
                    return false;
                }
            }
        }

        if (pa->struct_or_union_specifier &&
            pb->struct_or_union_specifier)
        {
            if (!struct_or_union_specifier_is_compatible_impl(pa->struct_or_union_specifier,
                                                              pb->struct_or_union_specifier, p_frames))
            {
                return false;
            }
        }

        if (compare_qualifiers)
        {
            enum type_qualifier_flags aq = pa->type_qualifier_flags;
            enum type_qualifier_flags bq = pb->type_qualifier_flags;

            unsigned int all = (TYPE_QUALIFIER_CAKE_OWNER | TYPE_QUALIFIER_CAKE_VIEW |
             TYPE_QUALIFIER_CAKE_OPT | TYPE_QUALIFIER_CAKE_DTOR | TYPE_QUALIFIER_CAKE_OUT |
             TYPE_QUALIFIER_CAKE_UNINIT | TYPE_QUALIFIER_CAKE_CLEAR | TYPE_QUALIFIER_CAKE_NONNULL);

            aq = aq & ~all;
            bq = bq & ~all;

            if (aq != bq)
                return false;
        }


        enum type_specifier_flags a_flags = pa->type_specifier_flags;
        enum type_specifier_flags b_flags = pb->type_specifier_flags;

        a_flags &= ~TYPE_SPECIFIER_ENUM;
        b_flags &= ~TYPE_SPECIFIER_ENUM;

        if ((a_flags & TYPE_SPECIFIER_CHAR) == 0)
        {
            a_flags &= ~TYPE_SPECIFIER_SIGNED;
        }

        if ((b_flags & TYPE_SPECIFIER_CHAR) == 0)
        {
            b_flags &= ~TYPE_SPECIFIER_SIGNED;
        }

        /*
          'int' is redundant when short/long/long long is present, so
          'long long' and 'long long int' name the same type (likewise
          'long'/'long int' and 'short'/'short int'). Normalize away the
          redundant TYPE_SPECIFIER_INT before comparing. (issue #164)
        */
        if (a_flags & (TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT128))
        {
            a_flags &= ~TYPE_SPECIFIER_INT;
        }

        if (b_flags & (TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT128))
        {
            b_flags &= ~TYPE_SPECIFIER_INT;
        }

        if (a_flags != b_flags && !underlying_matched)
        {
            return false;
        }


        pa = pa->next;
        pb = pb->next;
    }
    return pa == NULL && pb == NULL;
}

bool type_is_compatible(const struct type* a, const struct type* b)
{
    const struct type* pa = a;
    const struct type* pb = b;

    while (pa && pb)
    {
        if (pa->has_static_array_size &&
            pb->has_static_array_size &&
            pa->array_num_elements != pb->array_num_elements)
        {
            return false;
        }

        if (pa->category != pb->category)
        {
            /*
              C23 6.7.6.1p2: compatible types require the same type
              category at every level (both pointers, both arrays, etc).
              Callers are expected to apply lvalue/array-to-pointer
              conversion before calling this function, as expressions.c
              does for the top-level assignment check.
            */
            return false;
        }

        if (pa->enum_specifier &&
            pb->enum_specifier &&
            !enum_specifier_is_same_type(pa->enum_specifier, pb->enum_specifier))
        {
            return false;
        }

        /*
          enum x non-enum (e.g. 'enum E *' vs 'int *'): an enumerated type
          is a distinct type from its implementation-chosen underlying
          integer type (C23 6.7.3.2), so these are not compatible. This
          falls out below already, since TYPE_SPECIFIER_ENUM is not
          stripped from a_flags/b_flags before the specifier comparison
          (unlike type_is_same, which ignores it intentionally).
        */

        //if (pa->name_opt != pb->name_opt) return false;
        if (pa->has_static_array_size != pb->has_static_array_size)
            return false;

        if (pa->category == TYPE_CATEGORY_FUNCTION)
        {

            if (pa->params.is_var_args != pb->params.is_var_args)
            {
                return false;
            }

            if (pa->params.is_void != pb->params.is_void)
            {
                return false;
            }

            if (!pa->params.is_void && !pb->params.is_void)
            {
                const struct param* p_param_a = pa->params.head;
                const struct param* p_param_b = pb->params.head;
                while (p_param_a && p_param_b)
                {
                    /*
                      C23 6.7.6.3p15 / 6.7.6.1p2: for two function types to be
                      compatible, corresponding parameter types must be
                      compatible, ignoring the *top-level* qualifiers of each
                      parameter's declared type (those only matter inside the
                      function body: 'void f(int)' and 'void f(const int)'
                      declare the same function, likewise 'int*' and
                      'int *const'). But qualifiers of what a parameter
                      *points to* are significant at every level beyond the
                      top: two pointer types are compatible only if identically
                      qualified and pointing to compatible types, so
                      'int*' vs 'const int*' (and 'int**' vs 'const int**')
                      are NOT compatible parameter types.
                      Issue #226: void(*)(int*) and void(*)(const int*) are
                      not compatible function pointer types.
                    */
                    struct type a_param = type_dup(&p_param_a->type);
                    struct type b_param = type_dup(&p_param_b->type);
                    type_remove_all_qualifiers(&a_param);
                    type_remove_all_qualifiers(&b_param);

                    const bool same = type_is_same(&a_param, &b_param, true);

                    type_destroy(&a_param);
                    type_destroy(&b_param);

                    if (!same)
                    {
                        return false;
                    }
                    p_param_a = p_param_a->next;
                    p_param_b = p_param_b->next;
                }
                if (p_param_a != NULL || p_param_b != NULL)
                {
                    return false;
                }
            }
        }

        if (pa->struct_or_union_specifier &&
            pb->struct_or_union_specifier)
        {
            if (!struct_or_union_specifier_is_compatible(pa->struct_or_union_specifier,
                                                         pb->struct_or_union_specifier))
            {
                return false;
            }
        }

        enum type_specifier_flags a_flags = pa->type_specifier_flags;
        enum type_specifier_flags b_flags = pb->type_specifier_flags;

        if ((a_flags & TYPE_SPECIFIER_CHAR) == 0)
        {
            a_flags &= ~TYPE_SPECIFIER_SIGNED;
        }

        if ((b_flags & TYPE_SPECIFIER_CHAR) == 0)
        {
            b_flags &= ~TYPE_SPECIFIER_SIGNED;
        }

        /*
          'int' is redundant when short/long/long long is present, so
          'long long' and 'long long int' name the same type (likewise
          'long'/'long int' and 'short'/'short int'). Normalize away the
          redundant TYPE_SPECIFIER_INT before comparing. (issue #164)
        */
        if (a_flags & (TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT128))
        {
            a_flags &= ~TYPE_SPECIFIER_INT;
        }

        if (b_flags & (TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT128))
        {
            b_flags &= ~TYPE_SPECIFIER_INT;
        }

        if (a_flags != b_flags)
        {
            return false;
        }


        pa = pa->next;
        pb = pb->next;
    }
    return pa == NULL && pb == NULL;
}

/*
  Cake extensions, not C23: _Opt, _Owner, [[nodiscard]] and [[noreturn]]
  in assignment, as flow.md A15 says. src is assigned to dest; both are
  already lvalue converted. type_is_compatible checks the C rules; this
  only checks the extensions and stops where the C types differ.
*/
bool type_extensions_are_compatible(const struct type* src, const struct type* dest)
{
    const struct type* pa = src;
    const struct type* pb = dest;
    int level = 0;
    bool is_result = false;
    bool has_function = false;

    /* attributes can be on any node of the declarator (e.g. [[nodiscard]] is on the result) */
    enum attribute_flags a_attributes = 0;
    enum attribute_flags b_attributes = 0;

    while (pa && pb && pa->category == pb->category)
    {
        /* below level 0 nothing is a parameter: nullable unless _Notnull */
        const bool a_opt = !(pa->type_qualifier_flags & TYPE_QUALIFIER_CAKE_NONNULL);
        const bool b_opt = !(pb->type_qualifier_flags & TYPE_QUALIFIER_CAKE_NONNULL);
        const bool a_owner = pa->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER;
        const bool b_owner = pb->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER;

        if (is_result)
        {
            /* A15.3: the result may remove _Opt, _Owner must match */
            if ((a_opt && !b_opt) || a_owner != b_owner)
            {
                return false;
            }
        }
        else if (level == 1 &&
                 (pa->storage_class_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE) &&
                 !(pa->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC))
        {
            /* &local: the local is always nullable and flow tracks its value */
        }
        else if (level > 0 && pb->category == TYPE_CATEGORY_POINTER)
        {
            /* A15.1: level 0 (the copied value) is checked by flow and check_assigment */
            /* A15.2 */
            if (pb->type_qualifier_flags & TYPE_QUALIFIER_CONST)
            {
                if (a_opt && !b_opt) /* read only: may add _Opt */
                    return false;
            }
            else if (pb->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OUT)
            {
                if (b_opt && !a_opt) /* write only: may remove _Opt */
                    return false;
            }
            else if (a_opt != b_opt)
            {
                return false;
            }
        }

        if (pa->category == TYPE_CATEGORY_FUNCTION)
        {
            /* A15.3: the function may add _Opt to a parameter, _Owner must match */
            const struct param* p_param_a = pa->params.head;
            const struct param* p_param_b = pb->params.head;
            while (p_param_a && p_param_b)
            {
                const enum type_qualifier_flags aq = p_param_a->type.type_qualifier_flags;
                const enum type_qualifier_flags bq = p_param_b->type.type_qualifier_flags;
                if ((bq & TYPE_QUALIFIER_CAKE_OPT) && !(aq & TYPE_QUALIFIER_CAKE_OPT))
                {
                    return false;
                }
                /* _Notnull of the parameters must match */
                if ((aq & TYPE_QUALIFIER_CAKE_NONNULL) != (bq & TYPE_QUALIFIER_CAKE_NONNULL))
                {
                    return false;
                }
                if ((aq & TYPE_QUALIFIER_CAKE_OWNER) != (bq & TYPE_QUALIFIER_CAKE_OWNER))
                {
                    return false;
                }
                p_param_a = p_param_a->next;
                p_param_b = p_param_b->next;
            }
        }

        a_attributes |= pa->attributes_flags;
        b_attributes |= pb->attributes_flags;
        is_result = pa->category == TYPE_CATEGORY_FUNCTION;
        has_function = has_function || is_result;
        level++;
        pa = pa->next;
        pb = pb->next;
    }

    /*
      A15.4: the destination may add [[nodiscard]]; A15.5: [[noreturn]] must match.
      Only between functions: the result of a [[nodiscard]] call, void* p = malloc(1),
      is a value that keeps the attribute in its type.
    */
    if (!has_function)
    {
        return true;
    }
    if ((a_attributes & STD_ATTRIBUTE_NODISCARD) && !(b_attributes & STD_ATTRIBUTE_NODISCARD))
    {
        return false;
    }
    if ((a_attributes & STD_ATTRIBUTE_NORETURN) != (b_attributes & STD_ATTRIBUTE_NORETURN))
    {
        return false;
    }

    return true;
}

void type_clear(struct type* a)
{
    struct type tmp = { 0 };
    type_swap(&tmp, a);
    type_destroy(&tmp);
}

void type_swap(struct type* a, struct type* b)
{
    struct type temp = *a;
    *a = *b;
    *b = temp;
}


void type_visit_to_mark_anonymous(struct type* p_type)
{
    //TODO better visit?
    if (p_type->struct_or_union_specifier != NULL &&
        p_type->struct_or_union_specifier->has_anonymous_tag)
    {
        if (p_type->struct_or_union_specifier->complete_struct_or_union_specifier_indirection)
        {
            p_type->struct_or_union_specifier->complete_struct_or_union_specifier_indirection->show_anonymous_tag = true;
        }
        p_type->struct_or_union_specifier->show_anonymous_tag = true;
    }

}


void type_merge_qualifiers_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{

    enum type_qualifier_flags type_qualifier_flags = TYPE_QUALIFIER_NONE;


    if (pdeclarator->declaration_specifiers)
    {
        type_qualifier_flags = pdeclarator->declaration_specifiers->type_qualifier_flags;


    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        type_qualifier_flags = pdeclarator->specifier_qualifier_list->type_qualifier_flags;


    }

    p_type->type_qualifier_flags |= type_qualifier_flags;
}


void type_set_qualifiers_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{

    enum type_qualifier_flags type_qualifier_flags = TYPE_QUALIFIER_NONE;
    if (pdeclarator->declaration_specifiers)
    {
        type_qualifier_flags = pdeclarator->declaration_specifiers->type_qualifier_flags;

    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        type_qualifier_flags = pdeclarator->specifier_qualifier_list->type_qualifier_flags;

    }

    p_type->type_qualifier_flags = type_qualifier_flags;


}
void type_set_alignment_specifier_flags_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        p_type->alignment_specifier_flags |=
            pdeclarator->declaration_specifiers->alignment_specifier_flags;
    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        p_type->alignment_specifier_flags =
            pdeclarator->specifier_qualifier_list->alignment_specifier_flags;
    }

    /* __attribute__((aligned(n))) on the declarator behaves as _Alignas(n) */
    if (pdeclarator->gcc_aligned > 0)
    {
        p_type->alignment_specifier_flags |= alignment_value_to_flags(pdeclarator->gcc_aligned);
    }
}

void type_set_msvc_declspec_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        p_type->msvc_declspec_flags |=
            pdeclarator->declaration_specifiers->msvc_declspec_flags;
    }
}

void type_set_storage_specifiers_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        p_type->storage_class_specifier_flags |=
            pdeclarator->declaration_specifiers->storage_class_specifier_flags;
    }
    else
    {
        //struct member
        //_Assert(false);
        /*
           where we don't have specifiers?
        */
        //p_type->storage_class_specifier_flags |= STORAGE_SPECIFIER_AUTO;
    }
}


void type_set_specifiers_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        p_type->type_specifier_flags =
            pdeclarator->declaration_specifiers->type_specifier_flags;
        p_type->bitint_width = pdeclarator->declaration_specifiers->bitint_width;

        p_type->enum_specifier = pdeclarator->declaration_specifiers->enum_specifier;
        p_type->struct_or_union_specifier = (struct struct_or_union_specifier*)pdeclarator->declaration_specifiers->struct_or_union_specifier; /* the type links to the AST */

    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        p_type->type_specifier_flags =
            pdeclarator->specifier_qualifier_list->type_specifier_flags;
        p_type->bitint_width = pdeclarator->specifier_qualifier_list->bitint_width;
        p_type->enum_specifier = pdeclarator->specifier_qualifier_list->enum_specifier;
        p_type->struct_or_union_specifier = (struct struct_or_union_specifier*)pdeclarator->specifier_qualifier_list->struct_or_union_specifier; /* the type links to the AST */

    }


}

void type_set_attributes_using_declarator(struct type* p_type, const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        if (pdeclarator->declaration_specifiers->attributes_flags & STD_ATTRIBUTE_NODISCARD)
        {
            p_type->storage_class_specifier_flags |= STORAGE_SPECIFIER_FUNCTION_RETURN_NODISCARD;
        }
        p_type->attributes_flags =
            pdeclarator->declaration_specifiers->attributes_flags;
    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        //p_type->attributes_flags =
          //  pdeclarator->specifier_qualifier_list->attributes_flags;
    }
}


void type_list_push_front(struct type_list* books, struct type* _Owner new_book)
{
    assert(new_book->next == NULL);

    if (books->head == NULL)
    {
        books->head = new_book;
        books->tail = new_book;
    }
    else
    {
        new_book->next = books->head; //lint 26 assert line 4755
        books->head = new_book;
    }
}

void type_list_destroy(_Dtor struct type_list* p_type_list)
{
    struct type* _Owner item = p_type_list->head;
    while (item)
    {
        struct type* _Owner next = item->next;
        item->next = NULL;
        type_destroy_one(item);
        free(item);
        item = next;
    }
}

void type_list_push_back(struct type_list* type_list, struct type* _Owner new_book)
{
    if (type_list->tail == NULL)
    {
        assert(type_list->head == NULL);
        type_list->head = new_book; //lint 26 assert line 4786
    }
    else
    {
        assert(type_list->tail->next == NULL);
        type_list->tail->next = new_book; //lint 26 assert line 4791
    }

    type_list->tail = new_book;
}

void make_type_using_declarator_core(struct parser_ctx* ctx, struct declarator* pdeclarator, char** ppname, struct type_list* list);

void  make_type_using_direct_declarator(struct parser_ctx* ctx,
    struct direct_declarator* pdirectdeclarator,
    char** ppname,
    struct type_list* list)
{
    try
    {
        if (pdirectdeclarator->declarator)
        {
            make_type_using_declarator_core(ctx, pdirectdeclarator->declarator, ppname, list);
        }

        else if (pdirectdeclarator->function_declarator)
        {
            if (pdirectdeclarator->function_declarator->direct_declarator)
            {
                make_type_using_direct_declarator(ctx,
                    pdirectdeclarator->function_declarator->direct_declarator,
                    ppname,
                    list);
            }

            struct type* _Owner p_func = calloc(1, sizeof(struct type));
            if (p_func == NULL) throw;

            p_func->category = TYPE_CATEGORY_FUNCTION;

            assert(pdirectdeclarator->function_declarator->direct_declarator != NULL);
            if (pdirectdeclarator->function_declarator->direct_declarator->p_calling_convention) //lint 33 assert line 4827
            {
                const char* calling_convention_lexeme =
                    pdirectdeclarator->function_declarator->direct_declarator->p_calling_convention->lexeme; //lint 33 assert line 4827

                if (strcmp(calling_convention_lexeme, "__fastcall") == 0)
                    p_func->attributes_flags |= CAKE_ATTRIBUTE_FASTCALL;
                else if (strcmp(calling_convention_lexeme, "__stdcall") == 0)
                    p_func->attributes_flags |= CAKE_ATTRIBUTE_STDCALL;
                else if (strcmp(calling_convention_lexeme, "__cdecl") == 0)
                    p_func->attributes_flags |= CAKE_ATTRIBUTE_CDECL;
                else
                {
                    type_delete(p_func);
                    throw;
                }
            }

            p_func->params.p_function_declarator = pdirectdeclarator->function_declarator;

            if (pdirectdeclarator->function_declarator->parameter_type_list_opt)
            {
                p_func->params.is_var_args = pdirectdeclarator->function_declarator->parameter_type_list_opt->is_var_args;
                p_func->params.is_void = pdirectdeclarator->function_declarator->parameter_type_list_opt->is_void;
            }
            else
            {
                p_func->params.is_void = true;
            }

            if (pdirectdeclarator->function_declarator->parameter_type_list_opt &&
                pdirectdeclarator->function_declarator->parameter_type_list_opt->parameter_list)
            {

                struct parameter_declaration* p =
                    pdirectdeclarator->function_declarator->parameter_type_list_opt->parameter_list->head;

                while (p)
                {
                    if (p->declarator == NULL)
                    {
                        type_delete(p_func);
                        throw;
                    }

                    struct param* _Owner p_new_param = calloc(1, sizeof(struct param));
                    if (p_new_param == NULL)
                    {
                        type_delete(p_func);
                        throw;
                    }

                    p_new_param->type = type_dup(&p->declarator->object.type);
                    p_new_param->p_parameter_declaration = p;
                    param_list_add(&p_func->params, p_new_param);
                    p = p->next;
                }
            }


            type_list_push_back(list, p_func);
        }
        else if (pdirectdeclarator->array_declarator)
        {

            if (pdirectdeclarator->array_declarator->direct_declarator)
            {
                make_type_using_direct_declarator(ctx,
                    pdirectdeclarator->array_declarator->direct_declarator,
                    ppname,
                    list);
            }

            struct type* _Owner  p = calloc(1, sizeof(struct type));
            if (p == NULL) throw;

            p->category = TYPE_CATEGORY_ARRAY;


            p->array_num_elements = 0;
            p->p_array_num_elements_expression = pdirectdeclarator->array_declarator->assignment_expression;
            p->vm_dim_id = ctx->vm_dim_id++;
            p->p_current_function_opt = ctx->p_current_function_opt;

            if (p->p_array_num_elements_expression)
            {
                if (object_has_constant_value(&p->p_array_num_elements_expression->object))
                {
                    p->array_num_elements = (size_t)object_to_unsigned_long_long(&p->p_array_num_elements_expression->object);
                }
            }

            if (pdirectdeclarator->array_declarator->static_token_opt)
            {
                p->has_static_array_size = true;
            }

            if (pdirectdeclarator->array_declarator->type_qualifier_list_opt)
            {
                p->type_qualifier_flags = pdirectdeclarator->array_declarator->type_qualifier_list_opt->flags |
                                          TYPE_QUALIFIER_ARRAY_BRACKET;
            }

            type_list_push_back(list, p);

            // if (pdirectdeclarator->name_opt)
             //{
               //  p->name_opt = strdup(pdirectdeclarator->name_opt->lexeme);
             //}
        }

        if (pdirectdeclarator->name_opt)
        {
            *ppname = pdirectdeclarator->name_opt->lexeme;
        }

    }
    catch
    {
        //tODO
    }
}

void make_type_using_declarator_core(struct parser_ctx* ctx, struct declarator* pdeclarator,
    char** ppname, struct type_list* list)
{
    try
    {
        struct type_list pointers = { 0 };
        struct pointer* pointer = pdeclarator->pointer;
        while (pointer)
        {
            struct type* _Owner p_flat = calloc(1, sizeof(struct type));
            if (p_flat == NULL)
            {
                type_list_destroy(&pointers);
                throw;
            }

            if (pointer->type_qualifier_list_opt)
            {
                p_flat->type_qualifier_flags = pointer->type_qualifier_list_opt->flags;
            }

            if (pointer->attribute_specifier_sequence_opt)
            {
                p_flat->attributes_flags |= pointer->attribute_specifier_sequence_opt->attributes_flags;
            }
            p_flat->category = TYPE_CATEGORY_POINTER;

            if (pointer->calling_convention)
            {
                const char* calling_convention_lexeme =
                    pointer->calling_convention->lexeme;
                if (strcmp(calling_convention_lexeme, "__fastcall") == 0)
                    p_flat->attributes_flags |= CAKE_ATTRIBUTE_FASTCALL;
                else if (strcmp(calling_convention_lexeme, "__stdcall") == 0)
                    p_flat->attributes_flags |= CAKE_ATTRIBUTE_STDCALL;
                else if (strcmp(calling_convention_lexeme, "__cdecl") == 0)
                    p_flat->attributes_flags |= CAKE_ATTRIBUTE_CDECL;
                else
                {
                    type_list_destroy(&pointers);
                    type_delete(p_flat);
                    throw;
                }
            }

            type_list_push_front(&pointers, p_flat); /*inverted*/
            pointer = pointer->pointer;
        }

        if (pdeclarator->direct_declarator)
        {
            make_type_using_direct_declarator(ctx, pdeclarator->direct_declarator, ppname, list);

            if (list->head &&
                list->head->category == TYPE_CATEGORY_ARRAY)
            {
                /*
                  This array type was built from this declarator's own '[...]',
                  so it links back to it - the declarator is what the symbol
                  table holds, and where a later declaration completing an
                  array of unknown size is recorded. A type that instead comes
                  from the declaration specifiers ('typeof(a) b') is not built
                  here and keeps the declarator it already carried, which is
                  the one that gets completed. Issue #333.
                */
                list->head->p_declarator_opt = pdeclarator;
            }

            if (list->head &&
                list->head->category == TYPE_CATEGORY_FUNCTION)
            {
                if (pointers.head)
                {
                    pointers.head->storage_class_specifier_flags |= STORAGE_SPECIFIER_FUNCTION_RETURN;

                    if (pdeclarator->declaration_specifiers &&
                        pdeclarator->declaration_specifiers->attributes_flags & STD_ATTRIBUTE_NODISCARD)
                    {
                        pointers.head->attributes_flags |= STD_ATTRIBUTE_NODISCARD;
                    }
                }
            }
        }

        while (pointers.head)
        {
            struct type* _Owner p = pointers.head;
            pointers.head = p->next;
            p->next = NULL;
            type_list_push_back(list, p);
        }
    }
    catch
    {
    }
}

const struct typeof_specifier* declarator_get_typeof_specifier_const(const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        return pdeclarator->declaration_specifiers->typeof_specifier;
    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        return pdeclarator->specifier_qualifier_list->typeof_specifier;
    }
    return NULL;
}

struct typeof_specifier* declarator_get_typeof_specifier(struct declarator* pdeclarator)
{
    return (struct typeof_specifier*) declarator_get_typeof_specifier_const(pdeclarator);
}

const struct declarator* declarator_get_typedef_declarator_const(const struct declarator* pdeclarator)
{
    if (pdeclarator->declaration_specifiers)
    {
        return pdeclarator->declaration_specifiers->typedef_declarator;
    }
    else if (pdeclarator->specifier_qualifier_list)
    {
        return pdeclarator->specifier_qualifier_list->typedef_declarator;
    }

    return NULL;
}

struct declarator* declarator_get_typedef_declarator(struct declarator* pdeclarator)
{
    return (struct declarator*) declarator_get_typedef_declarator_const(pdeclarator);
}

/* abstract struct: true when the type is an abstract struct or an array of them; prints the abstract struct type into ss */
bool type_is_abstract_struct(const struct type* p_type, struct osstream* ss, const struct platform* target)
{
    bool result = false;
    if (type_is_array(p_type))
    {
        struct type item = get_array_item_type(p_type);
        result = type_is_abstract_struct(&item, ss, target);
        type_destroy(&item);
    }
    else if (type_is_struct_or_union(p_type) && p_type->struct_or_union_specifier)
    {
        result = struct_or_union_specifier_is_short(p_type->struct_or_union_specifier);
        if (result)
        {
            print_type_no_names(ss, p_type, target);
        }
    }
    return result;
}

static bool is_valid_type(const struct parser_ctx* ctx, const struct token* _Opt p_token, const struct type* p_type)
{
    if (p_token == NULL)
        p_token = ctx->current;

    const struct type* p = p_type;
    while (p)
    {
        /* _Atomic int a[5] is an array of atomic; only _Atomic applied to an array or function type itself is invalid */
        if (p->type_qualifier_flags & TYPE_QUALIFIER__ATOMIC)
        {
            if (p->category == TYPE_CATEGORY_ARRAY)
            {
                diagnostic(C_ERROR_ATOMIC_QUALIFIER_ON_ARRAY,
                                            ctx,
                                            p_token,
                                            NULL,
                                            "'_Atomic' qualifier cannot be applied to array types");
                return false;
            }
            if (p->category == TYPE_CATEGORY_FUNCTION)
            {
                diagnostic(C_ERROR_ATOMIC_QUALIFIER_ON_FUNCTION,
                                            ctx,
                                            p_token,
                                            NULL,
                                            "'_Atomic' qualifier cannot be applied to function types");
                return false;
            }
        }

        if (p->category == TYPE_CATEGORY_FUNCTION)
        {
            /* abstract struct cannot be a parameter by value, also of a function pointer or typedef (issue 583) */
            const struct param* p_param = p->params.head;
            while (p_param)
            {
                struct osstream ss_param = { 0 };
                if (!type_is_array(&p_param->type) && type_is_abstract_struct(&p_param->type, &ss_param, &ctx->options.platform))
                {
                    diagnostic(C_ERROR_ABSTRACT_STRUCT_OBJECT, ctx, p_token, NULL, "'%s' is abstract, it cannot be a parameter by value; use a pointer", empty_if_null(ss_param.c_str));
                }
                ss_close(&ss_param);
                p_param = p_param->next;
            }

            if (p->next && p->next->category == TYPE_CATEGORY_FUNCTION)
            {
                diagnostic(C_ERROR_FUNCTION_RETURNS_FUNCTION,
                                            ctx,
                                            p_token,
                                            NULL,
                                            "function returning function");
                return false;
            }
            else if (p->next && p->next->category == TYPE_CATEGORY_ARRAY)
            {
                diagnostic(C_ERROR_FUNCTION_RETURNS_ARRAY,
                                            ctx,
                                            p_token,
                                            NULL,
                                            "function returning array");
                return false;
            }
            else if (p->next && p->next->category == TYPE_CATEGORY_ITSELF)
            {
                /* abstract struct cannot be returned by value, also by a function pointer or typedef (issue 583) */
                struct osstream ss = { 0 };
                if (type_is_abstract_struct(p->next, &ss, &ctx->options.platform))
                {
                    diagnostic(C_ERROR_ABSTRACT_STRUCT_OBJECT, ctx, p_token, NULL, "'%s' is abstract, it cannot be returned by value; use a pointer", empty_if_null(ss.c_str));
                }
                ss_close(&ss);
            }
            else if (p->next && p->next->category == TYPE_CATEGORY_POINTER)
            {
                /*
                int main(){
                    int n;
                    static typeof(int (*)[n]) f(){};
                }
                */

                const struct type* p2 = p->next;
                while (p2)
                {
                    if (p2->category == TYPE_CATEGORY_ARRAY && type_is_vm(p2))
                    {
                        diagnostic(C_ERROR_FUNCTION_RETURNS_ARRAY,
                                            ctx,
                                            p_token,
                                            NULL,
                                            "function returning VM type");
                        return false;
                    }
                    p2 = p2->next;
                }
            }
        }
        else if (p->category == TYPE_CATEGORY_ITSELF &&
                 p->type_specifier_flags == TYPE_SPECIFIER_NONE)
        {
            diagnostic(C_ERROR_INVALID_TYPE,
                                        ctx,
                                        p_token,
                                        NULL,
                                        p_token && p_token->type == TK_IDENTIFIER ? "missing type specifier for '%s'" : "missing type specifier", p_token ? p_token->lexeme : "");
            return false;
        }

        if (p)
            p = p->next;
    }

    return true;
}

struct type make_type_using_declarator(struct parser_ctx* ctx, struct declarator* pdeclarator)
{

    try
    {
        struct type_list list = { 0 };

        char* name = NULL;
        make_type_using_declarator_core(ctx, pdeclarator, &name, &list);


        if (declarator_get_typeof_specifier(pdeclarator))
        {
            struct type* _Owner p_nt = calloc(1, sizeof(struct type));
            if (p_nt == NULL)
            {
                type_list_destroy(&list);
                throw;
            }

            struct typeof_specifier* p_typeof_specifier = declarator_get_typeof_specifier(pdeclarator);
            if (p_typeof_specifier == NULL)
            {
                free(p_nt);
                type_list_destroy(&list);
                throw;
            }

            *p_nt = type_dup(&p_typeof_specifier->type);

            if (list.head != NULL)
                type_set_qualifiers_using_declarator(list.head, pdeclarator);

            if (list.tail)
            {
                assert(list.tail->next == NULL);
                list.tail->next = p_nt; //lint 26
            }
            else
            {
                type_list_push_back(&list, p_nt);
            }
        }
        else if ((pdeclarator->declaration_specifiers && pdeclarator->declaration_specifiers->atomic_type_specifier) ||
                 (pdeclarator->specifier_qualifier_list && pdeclarator->specifier_qualifier_list->atomic_type_specifier))
        {
            /* _Atomic ( type-name ) is type-name with the _Atomic qualifier */
            struct atomic_type_specifier* p_atomic_type_specifier =
                pdeclarator->declaration_specifiers ?
                pdeclarator->declaration_specifiers->atomic_type_specifier :
                pdeclarator->specifier_qualifier_list->atomic_type_specifier;

            struct type* _Owner p_nt = calloc(1, sizeof(struct type));
            if (p_nt == NULL || p_atomic_type_specifier == NULL)
            {
                free(p_nt);
                type_list_destroy(&list);
                throw;
            }

            *p_nt = type_dup(&p_atomic_type_specifier->type);

            free(p_nt->name_opt);
            p_nt->name_opt = NULL;
            if (pdeclarator->name_opt)
            {
                p_nt->name_opt = strdup(pdeclarator->name_opt->lexeme);
            }

            type_merge_qualifiers_using_declarator(p_nt, pdeclarator);
            p_nt->type_qualifier_flags |= TYPE_QUALIFIER__ATOMIC;

            if (list.tail)
            {
                assert(list.tail->next == NULL);
                list.tail->next = p_nt; //lint 26
            }
            else
            {
                type_list_push_back(&list, p_nt);
            }
        }
        else if (declarator_get_typedef_declarator(pdeclarator))
        {
            struct declarator* p_typedef_declarator =
                declarator_get_typedef_declarator(pdeclarator);

            if (p_typedef_declarator == NULL)
            {
                type_list_destroy(&list);
                throw;
            }

            struct type nt =
                type_dup(&p_typedef_declarator->object.type);

            /* the typedef storage belongs to the typedef name, not to this declarator */
            nt.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_TYPEDEF;
            nt.storage_class_specifier_flags |= STORAGE_SPECIFIER_CAKE_FROM_TYPEDEF;

            free(nt.name_opt);
            nt.name_opt = NULL;
            if (pdeclarator->name_opt)
            {
                nt.name_opt = strdup(pdeclarator->name_opt->lexeme);
            }

            struct type* _Owner p_nt = calloc(1, sizeof(struct type));
            if (p_nt == NULL)
            {
                type_list_destroy(&list);
                type_destroy(&nt);
                throw;
            }

            *p_nt = nt;


            /*
              maybe typedef already has const qualifier
              so we cannot override
            */
            type_merge_qualifiers_using_declarator(p_nt, pdeclarator);

            if (list.tail)
            {
                assert(list.tail->next == 0);
                list.tail->next = p_nt; //lint 26
            }
            else
            {
                type_list_push_back(&list, p_nt);
            }
        }
        else
        {
            struct type* _Owner p = calloc(1, sizeof(struct type));
            if (p == NULL)
            {
                type_list_destroy(&list);
                throw;
            }

            p->category = TYPE_CATEGORY_ITSELF;


            type_set_specifiers_using_declarator(p, pdeclarator);
            type_set_attributes_using_declarator(p, pdeclarator);

            if (pdeclarator->declaration_specifiers &&
                pdeclarator->declaration_specifiers->alignment_specifier_flags != 0)
            {
                const int requested_align =
                    alignment_flags_to_value(pdeclarator->declaration_specifiers->alignment_specifier_flags);
                const size_t natural_align = type_get_alignof(p, &ctx->options.platform);

                if (requested_align != 0 && (long long)natural_align > 0 && (size_t)requested_align < natural_align)
                {
                    diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_LESS_STRICT,
                        ctx,
                        pdeclarator->first_token_opt,
                        NULL,
                        "requested alignment %d is less than minimum alignment %zu",
                        requested_align, natural_align);
                }

                if (pdeclarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_REGISTER)
                {
                    diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_WITH_REGISTER,
                        ctx,
                        pdeclarator->first_token_opt,
                        NULL,
                        "alignment specifier cannot be used with 'register'");
                }

                if (pdeclarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF)
                {
                    diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_WITH_TYPEDEF,
                        ctx,
                        pdeclarator->first_token_opt,
                        NULL,
                        "alignment specifier cannot be used with 'typedef'");
                }
            }

            type_set_alignment_specifier_flags_using_declarator(p, pdeclarator);

            type_set_qualifiers_using_declarator(p, pdeclarator);

            if (list.tail &&
                list.tail->category == TYPE_CATEGORY_FUNCTION)
            {
                p->storage_class_specifier_flags |= STORAGE_SPECIFIER_FUNCTION_RETURN;

                if (pdeclarator->declaration_specifiers &&
                    pdeclarator->declaration_specifiers->alignment_specifier_flags != 0)
                {
                    diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_ON_FUNCTION,
                        ctx,
                        pdeclarator->first_token_opt,
                        NULL,
                        "alignment specifier cannot be used in function declaration");
                }
            }

            type_list_push_back(&list, p);

            if (list.head)
                type_set_storage_specifiers_using_declarator(list.head, pdeclarator);
        }


        if (list.head == NULL) throw;

        if (pdeclarator->name_opt)
        {
            char* _Owner temp = strdup(pdeclarator->name_opt->lexeme);
            if (temp == NULL)
            {
                type_list_destroy(&list);
                throw;
            }

            free(list.head->name_opt);
            list.head->name_opt = temp;
        }

        struct type r = *list.head;
        /*
          we moved the contents of head
          but we also need to delete the memory
        */
        free(list.head);

        type_set_storage_specifiers_using_declarator(&r, pdeclarator);
        type_set_msvc_declspec_using_declarator(&r, pdeclarator);
        type_set_alignment_specifier_flags_using_declarator(&r, pdeclarator);

        if (r.storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR)
        {
            /*
              constexpr implies const. For an array, the const applies to the
              (possibly nested) element type, not to the array type itself.
            */
            struct type* p_item_type = &r;
            while (type_is_array(p_item_type) && p_item_type->next)
            {
                p_item_type = p_item_type->next;
            }
            p_item_type->type_qualifier_flags |= TYPE_QUALIFIER_CONST;
        }

        if (!is_valid_type(ctx, pdeclarator->first_token_opt, &r))
        {
            type_destroy(&r);
            struct type empty = { 0 };
            return empty;
        }
        return r;
    }
    catch
    {

    }

    struct type empty = { 0 };
    return empty;
}

void type_remove_names(struct type* p_type)
{
    /*
      function parameters names are preserved
    */
    struct type* p = p_type;

    while (p)
    {
        if (p->name_opt)
        {
            free(p->name_opt);
            p->name_opt = NULL;
        }
        p = p->next;
    }
}

