/*
*  This file is part of cake compiler
*  https://github.com/thradams/cake
*/

#pragma safety enable


#include "cake_compat.h"
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <assert.h>
#include "expressions.h"
#include "error.h"
#include <string.h>
#include <errno.h>
#include "parser.h"
#include "type.h"
#include "defer.h"
#include <math.h>
#include <float.h>

#ifdef _WIN32
#include <Windows.h>
#endif

#if defined _MSC_VER && !defined __POCC__
#include <crtdbg.h>
#include <debugapi.h>
#endif

#if defined(_WIN32) && defined(__TINYC__)
/* msvcrt strtod does not read hexadecimal floating constants (0x1.8p3) */
static double literal_strtod(const char* s)
{
    if (!(s[0] == '0' && (s[1] == 'x' || s[1] == 'X')))
        return strtod(s, NULL);

    const char* p = s + 2;
    double mantissa = 0;
    int exponent = 0;
    int after_point = 0;
    for (;; p++)
    {
        int d;
        if (*p >= '0' && *p <= '9') d = *p - '0';
        else if (*p >= 'a' && *p <= 'f') d = *p - 'a' + 10;
        else if (*p >= 'A' && *p <= 'F') d = *p - 'A' + 10;
        else if (*p == '.' && !after_point) { after_point = 1; continue; }
        else break;
        mantissa = mantissa * 16 + d;
        if (after_point)
            exponent -= 4;
    }

    if (*p == 'p' || *p == 'P')
        exponent += (int)strtol(p + 1, NULL, 10);

    return ldexp(mantissa, exponent);
}

static long double literal_strtold(const char* s)
{
    if (!(s[0] == '0' && (s[1] == 'x' || s[1] == 'X')))
        return strtold(s, NULL);
    return literal_strtod(s);
}
#else
static double literal_strtod(const char* s)
{
    return strtod(s, NULL);
}

static long double literal_strtold(const char* s)
{
    return strtold(s, NULL);
}
#endif

// TODO i am doing this to same stack on expressoins TODO
static char warning_message[200] = { 0 };


struct expression* _Owner postfix_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner cast_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner multiplicative_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner unary_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner additive_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner shift_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner relational_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner equality_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner and_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner exclusive_or_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner inclusive_or_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner logical_and_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner logical_or_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner conditional_expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner expression(struct parser_ctx* ctx, bool is_discarded);
struct expression* _Owner checked_expression(struct parser_ctx* ctx, bool is_discarded);

struct marker expression_to_marker(const struct expression* p_expression)
{
    struct marker m = {
        .p_token_begin = p_expression->first_token,
        .p_token_end = p_expression->last_token
    };
    return m;
}

static struct declarator* expression_pointee_owner(const struct expression* _Opt e);
static struct declarator* expression_named_declarator(const struct expression* _Opt e)
{
    if (e == NULL)
    {
        return NULL;
    }

    if (e->expression_type == EXPR_PRIMARY_DECLARATOR)
    {
        return (struct declarator*)e->declarator; /* like strchr: the caller decides */
    }

    if (e->expression_type == EXPR_PRIMARY_PARENTHESIS)
    {
        return expression_named_declarator(e->right);
    }

    if (e->expression_type == EXPR_CAST)
    {
        return expression_named_declarator(e->left);
    }

    return NULL;
}

static struct declarator* expression_deref_owner(const struct expression* _Opt base)
{
    if (base == NULL)
    {
        return NULL;
    }

    if (type_is_array(&base->object.type))
    {
        struct declarator* p_inner = expression_pointee_owner(base);
        if (p_inner != NULL)
        {
            return p_inner;               /* p->arr[i] */
        }

        return expression_named_declarator(base); /* array parameter: buf[i] */
    }

    return expression_named_declarator(base); /* *p, p->m, p[i] */
}

static struct declarator* expression_pointee_owner(const struct expression* _Opt e)
{
    if (e == NULL)
    {
        return NULL;
    }

    switch (e->expression_type)
    {
        case EXPR_PRIMARY_PARENTHESIS:
            return expression_pointee_owner(e->right);

        case EXPR_CAST:
            return expression_pointee_owner(e->left);

        case EXPR_POSTFIX_DOT:
            /* `.` never crosses an indirection: X.m is wherever X already was. */
            return expression_pointee_owner(e->left);

        case EXPR_UNARY_CONTENT:
            return expression_deref_owner(e->right);

        case EXPR_POSTFIX_ARROW:
        case EXPR_POSTFIX_ARRAY:
            return expression_deref_owner(e->left);

        default:
        break;
    }
    return NULL;
}

/*
    The variable an lvalue is reached from and how many indirections are crossed:
    x->p->v is x with 2. A cast stops the walk, as in expression_reached_through_const.
*/
static struct declarator* expression_reachable_root(const struct expression* _Opt e, int* derefs)
{
    while (e != NULL)
    {
        switch (e->expression_type)
        {
            case EXPR_PRIMARY_PARENTHESIS:
                e = e->right;
                continue;

            case EXPR_POSTFIX_DOT:
                e = e->left;
                continue;

            case EXPR_POSTFIX_ARROW:
                (*derefs)++;
                e = e->left;
                continue;

            case EXPR_POSTFIX_ARRAY:
                if (e->left && type_is_pointer(&e->left->object.type))
                    (*derefs)++;
                e = e->left;
                continue;

            case EXPR_UNARY_CONTENT:
                (*derefs)++;
                e = e->right;
                continue;

            case EXPR_PRIMARY_DECLARATOR:
                return expression_named_declarator(e);

            default:
                return NULL;
        }
    }
    return NULL;
}

/* p->q->v = 1: if p were const, this would break what callers assume (warning 120) */
static void mark_pointee_reachable_written(const struct expression* _Opt p, int min_derefs)
{
    int derefs = 0;
    struct declarator* p_root = expression_reachable_root(p, &derefs);
    if (p_root != NULL && derefs >= min_derefs)
    {
        p_root->pointee_reachable_written = true;
    }
}

static void mark_pointee_written(const struct expression* _Opt p_lvalue, bool counts_as_set)
{
    mark_pointee_reachable_written(p_lvalue, 2);

    struct declarator* p_declarator = expression_pointee_owner(p_lvalue);
    if (p_declarator != NULL)
    {
        p_declarator->pointee_written = true;
    }

    if (counts_as_set)
    {
        struct declarator* p_named = expression_named_declarator(p_lvalue);
        if (p_named != NULL)
        {
            p_named->num_writes++;
        }
    }
}

void expression_mark_discarded_write(const struct expression* _Opt p_expression)
{
    if (p_expression == NULL)
    {
        return;
    }

    switch (p_expression->expression_type)
    {
        case EXPR_EXPRESSION:
            /* comma -- a statement's own value is discarded too, so both halves */
            expression_mark_discarded_write(p_expression->left);
            expression_mark_discarded_write(p_expression->right);
            return;

        case EXPR_POSTFIX_INCREMENT:
        case EXPR_POSTFIX_DECREMENT:
        case EXPR_UNARY_INCREMENT:
        case EXPR_UNARY_DECREMENT:
        case EXPR_ASSIGNMENT_PLUS_ASSIGN:
        case EXPR_ASSIGNMENT_MINUS_ASSIGN:
        case EXPR_ASSIGNMENT_MULTI_ASSIGN:
        case EXPR_ASSIGNMENT_DIV_ASSIGN:
        case EXPR_ASSIGNMENT_MOD_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN:
        case EXPR_ASSIGNMENT_AND_ASSIGN:
        case EXPR_ASSIGNMENT_NOT_ASSIGN:
        case EXPR_ASSIGNMENT_OR_ASSIGN:
        {
            /*
                prefix ++/-- keep the operand on `right`; postfix and compound
                assignment keep the destination on `left`.
            */
            const bool is_prefix =
            p_expression->expression_type == EXPR_UNARY_INCREMENT ||
            p_expression->expression_type == EXPR_UNARY_DECREMENT;

            struct declarator* p_named =
            expression_named_declarator(is_prefix ? p_expression->right : p_expression->left);

            if (p_named != NULL)
            {
                p_named->num_writes++;
            }
            return;
        }

        default:
        break;
    }
}

static void mark_pointee_used(const struct parser_ctx* ctx, const struct expression* _Opt p_expression)
{
    /*
    * Inside sizeof / _Countof / _Alignof / traits the operand names the
    * pointee's TYPE and never touches the object, so it is not a use --
    * exactly as `(void)p` is not one. Without this,
    * flow3/unevaluated-contexts.c, a file whose whole point is that p is
    * never dereferenced, was told to make p const.
    */
    if (ctx->unevaluated_operand_depth > 0)
    {
        return;
    }

    struct declarator* p_declarator = expression_pointee_owner(p_expression);
    if (p_declarator != NULL)
    {
        p_declarator->pointee_used = true;
    }
}

static bool dest_pointee_is_const(const struct type* p_type)
{
    if (type_is_array(p_type))
    {
        struct type item = get_array_item_type(p_type);
        const bool is_const = type_is_const(&item);
        type_destroy(&item);
        return is_const;
    }
    return type_is_pointed_const(p_type);
}

static void mark_pointee_escaped(const struct type* _Opt p_dest_type_opt,
                                 const struct expression* _Opt p_source)
{
    if (p_source == NULL)
    {
        return;
    }

    if (p_dest_type_opt != NULL)
    {
        if (!type_is_pointer_or_array(p_dest_type_opt))
        {
            return;
        }

        if (dest_pointee_is_const(p_dest_type_opt))
        {
            /*
                `gc(p)` with `void gc(const struct X*)` is not an escape -- but
                it IS a use, and one that already proves const would work.
            */
            struct declarator* p_used = expression_named_declarator(p_source);
            if (p_used != NULL && type_is_pointer_or_array(&p_source->object.type))
            {
                p_used->pointee_used = true;
            }

            return;
        }
    }

    const struct expression* p_e = p_source;
    bool cast_drops_const = false;

    while (p_e != NULL &&
        (p_e->expression_type == EXPR_PRIMARY_PARENTHESIS ||
         p_e->expression_type == EXPR_CAST))
    {
        if (p_e->expression_type == EXPR_CAST && p_e->left &&
            type_is_pointer(&p_e->object.type) && !type_is_pointed_const(&p_e->object.type) &&
            type_is_pointer(&p_e->left->object.type) && type_is_pointed_const(&p_e->left->object.type))
        {
            cast_drops_const = true;
        }
        p_e = (p_e->expression_type == EXPR_CAST) ? p_e->left : p_e->right;
    }

    if (p_e == NULL)
    {
        return;
    }

    if (cast_drops_const && p_e->expression_type == EXPR_POSTFIX_FUNCTION_CALL)
    {
        /*
            `return (T*) f_const(p);` -- the non-const twin of a const lookup:
            the result points into *p and leaves without const, so p escapes
            and must not be suggested const.
        */
        for (const struct argument_expression* p_arg = p_e->argument_expression_list.head;
             p_arg != NULL;
             p_arg = p_arg->next)
        {
            mark_pointee_escaped(NULL, p_arg->expression);
        }
        return;
    }

    if (p_e->expression_type == EXPR_CONDITIONAL)
    {
        /*
            `q = c ? p : other` hands out whichever arm is taken, so BOTH escape.
            (The composite type is const-correct since the 6.5.15p6 fix, but the
            suggestion has to hold even when the destination is what makes it
            legal.) For elvis (`c ?: x`) the true arm is the condition itself.
        */
        mark_pointee_escaped(p_dest_type_opt,
                             p_e->left != NULL ? p_e->left : p_e->condition_expr);
        mark_pointee_escaped(p_dest_type_opt, p_e->right);
        return;
    }

    if (p_e->expression_type == EXPR_EXPRESSION)
    {
        /* comma: the value is the right operand. */
        mark_pointee_escaped(p_dest_type_opt, p_e->right);
        return;
    }

    if (p_e->expression_type == EXPR_UNARY_ADDRESSOF)
    {
        /*
            `&p->m` hands out a pointer into *p; `&p` hands out p itself, and
            through it anything reachable from p -- both are escapes.
        */
        struct declarator* p_declarator = expression_pointee_owner(p_e->right);
        if (p_declarator == NULL)
        {
            p_declarator = expression_named_declarator(p_e->right);
        }

        if (p_declarator != NULL)
        {
            p_declarator->pointee_escaped = true;
        }

        return;
    }

    if ((p_e->expression_type == EXPR_ADDITIVE_PLUS ||
         p_e->expression_type == EXPR_ADDITIVE_MINUS) &&
        type_is_pointer_or_array(&p_e->object.type))
    {
        /* `s + n` points into the same object as `s`: whichever operand is the pointer escapes. */
        if (p_e->left != NULL && type_is_pointer_or_array(&p_e->left->object.type))
        {
            mark_pointee_escaped(p_dest_type_opt, p_e->left);
        }

        if (p_e->right != NULL && type_is_pointer_or_array(&p_e->right->object.type))
        {
            mark_pointee_escaped(p_dest_type_opt, p_e->right);
        }
        return;
    }

    if (!type_is_pointer_or_array(&p_e->object.type))
    {
        return;
    }

    /* `p->arr` decays to a pointer into *p; a plain `p` is the pointer itself. */
    struct declarator* p_declarator = expression_pointee_owner(p_e);
    if (p_declarator == NULL)
    {
        p_declarator = expression_named_declarator(p_e);
    }

    if (p_declarator != NULL)
    {
        p_declarator->pointee_escaped = true;
    }
}

static void check_binary_operator_space_style(const struct parser_ctx* ctx,
                                              const struct token* op_token,
                                              const struct token* next_token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (op_token->level != 0)
        return;

    if ((op_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        (next_token->flags & TK_FLAG_MACRO_EXPANDED))
        return;

    if (!ctx->options.style.space_around_binary_operators)
        return;

    if (format_active_for(ctx, op_token))
    {
        /*
            op_token->next, not the next_token parameter: at some call sites
            next_token is passed before parser_match() runs, while it still
            equals op_token itself - it is only ever used as a diagnostic
            location, never as "the token after the operator"
        */
        format_ensure_one_space_before((struct token*)op_token);
        struct token* after = format_next_real((struct token*)op_token);
        if (after)
            format_ensure_one_space_before(after);
        return;
    }

    if (!(token_is_one_space(op_token->prev) || token_is_newline(op_token->prev)))
    {
        diagnostic(W_STYLE, ctx, op_token, NULL,
                   "expected one space before binary operator");
    }

    if (!(token_is_one_space(op_token->next) || token_is_newline(op_token->next)))
    {
        diagnostic(W_STYLE, ctx, next_token, NULL,
                   "expected one space after binary operator");
    }
}

static void check_expr_space_after_comma_style(const struct parser_ctx* ctx,
                                               const struct token* token)
{
    assert(token->type == ',');

    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0)
        return;

    if (token->flags & TK_FLAG_MACRO_EXPANDED)
        return;

    if (!ctx->options.style.space_after_comma)
        return;

    if (token->next && token_is_blank(token->next) && token->next->next)
    {
        if (token->next->next->type == TK_LINE_COMMENT ||
            token->next->next->type == TK_COMMENT)
        {
            /*
            * f(a,  //comment
            * b)
            * a, comment
            */
            return;
        }
    }

    if (format_active_for(ctx, token))
    {
        struct token* after = format_next_real((struct token*)token);
        if (after)
            format_ensure_one_space_before(after);
        return;
    }

    if (!(token_is_one_space(token->next) || token_is_newline(token->next)))
    {
        diagnostic(W_STYLE, ctx, token, NULL, "expected one space after ','");
    }
}

static void check_no_space_before_paren_call_style(const struct parser_ctx* ctx,
                                                   const struct token* token)
{
    assert(token->type == '(');

    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0)
        return;

    if (token->flags & TK_FLAG_MACRO_EXPANDED)
        return;

    if (!ctx->options.style.no_space_before_call_paren)
        return;

    if (format_active_for(ctx, token))
    {
        format_ensure_no_space_before((struct token*)token);
        return;
    }

    if (token_is_blank(token->prev))
    {
        diagnostic(W_STYLE, ctx, token, NULL,
                   "no space between function name and '('");
    }
}

bool is_primary_expression(enum expression_type t)
{
    switch (t)
    {
        case EXPR_PRIMARY_ENUMERATOR:
        case EXPR_PRIMARY_DECLARATOR:
        case EXPR_PRIMARY_STRING_LITERAL:
        case EXPR_PRIMARY__FUNC__:
        case EXPR_PRIMARY_CHAR_LITERAL:
        case EXPR_PRIMARY_PREDEFINED_CONSTANT:
        case EXPR_PRIMARY_GENERIC:
        case EXPR_PRIMARY_NUMBER:
        case EXPR_PRIMARY_PARENTHESIS:
        case EXPR_PRIMARY_STATEMENT_EXPRESSION:
            return true;

        default:
        break;
    }
    return false;
}

/*
* primary_expression() already decoded the string literal (concatenation,
* prefix, and escape sequences included) into a char-per-object list
* terminated by an appended '\0' -- see EXPR_PRIMARY_STRING_LITERAL in
* primary_expression(). Reuse that instead of re-parsing token text.
* Caller must ss_close the result.
*/
static struct osstream build_printf_format_text(const struct expression* p_fmt_expression)
{
    struct osstream ss = { 0 };

    const struct object* it = p_fmt_expression->object.members.head;
    while (it != NULL)
    {
        const unsigned char c = (unsigned char)integer128_to_ll(it->value.host_integer128);
        if (c == '\0')
            break; // the appended terminator, not part of the format text

        ss_putc((char)c, &ss);
        it = it->next;
    }

    return ss;
}

/*
* The typedef the argument was written with, or NULL.
*
* struct type carries no typedef: types are fully expanded, so by the time a
* format check runs, size_t is indistinguishable from the unsigned long it
* resolves to. The name survives only in the declaration the expression came
* from -- declaration_specifiers/specifier_qualifier_list keep a shortcut to
* the declarator of the typedef that was named. Recovering it is what lets
* the suggestion say "%zu" instead of the equally valid but less portable
* "%lu".
*/
/*
    The typedef one step further in: `typedef size_t my_size;` declares
    my_size THROUGH size_t, so a my_size argument still deserves "%zu" even
    though the name the declaration mentions is my_size.
*/
static const struct declarator* printf_next_typedef_declarator(const struct declarator* p_declarator)
{
    if (p_declarator->declaration_specifiers != NULL)
    {
        return p_declarator->declaration_specifiers->typedef_declarator;
    }

    if (p_declarator->specifier_qualifier_list != NULL)
    {
        return p_declarator->specifier_qualifier_list->typedef_declarator;
    }

    return NULL;
}

static const struct declarator* printf_typedef_declarator(const struct expression* p_expression)
{
    const struct declarator* p_typedef_declarator = NULL;

    /*
        A member access carries no declarator of its own; the member's own
        declaration is where its typedef was written (`struct s { size_t n; }`
        printed as `p->n`).
    */
    if (p_expression->expression_type == EXPR_POSTFIX_DOT ||
        p_expression->expression_type == EXPR_POSTFIX_ARROW)
    {
        if (p_expression->left != NULL)
        {
            struct type owner_type = type_dup(&p_expression->left->object.type);

            if (p_expression->expression_type == EXPR_POSTFIX_ARROW &&
                type_is_pointer(&owner_type))
            {
                struct type pointee = type_remove_pointer(&owner_type);
                type_swap(&owner_type, &pointee);
                type_destroy(&pointee);
            }

            if (owner_type.struct_or_union_specifier != NULL)
            {
                struct struct_or_union_specifier* p_complete =
                    get_complete_struct_or_union_specifier(owner_type.struct_or_union_specifier);

                if (p_complete != NULL)
                {
                    const struct member_declarator* p_member_declarator =
                        find_member_declarator_by_index(&p_complete->member_declaration_list,
                                                        p_expression->member_index);

                    if (p_member_declarator != NULL && p_member_declarator->declarator != NULL)
                    {
                        p_typedef_declarator =
                            printf_next_typedef_declarator(p_member_declarator->declarator);
                    }
                }
            }

            type_destroy(&owner_type);
        }

        return p_typedef_declarator;
    }

    /* A cast or compound literal names its type right there. */
    if (p_expression->type_name != NULL &&
        p_expression->type_name->specifier_qualifier_list != NULL)
    {
        p_typedef_declarator = p_expression->type_name->specifier_qualifier_list->typedef_declarator;
    }

    /* An identifier: go back to how it was declared. */
    if (p_typedef_declarator == NULL && p_expression->declarator != NULL)
    {
        if (p_expression->declarator->declaration_specifiers != NULL)
        {
            p_typedef_declarator = p_expression->declarator->declaration_specifiers->typedef_declarator;
        }
        else if (p_expression->declarator->specifier_qualifier_list != NULL)
        {
            p_typedef_declarator = p_expression->declarator->specifier_qualifier_list->typedef_declarator;
        }
    }

    return p_typedef_declarator;
}

/*
* What a standard typedef should be printed with, when the argument was
* written with one.
*
* Two shapes, because the standard provides two: the typedefs with a length
* modifier of their own (size_t -> "%zu", ptrdiff_t -> "%td", intmax_t ->
* "%jd") are written inline, while the fixed-width ones have no modifier and
* are printed through the <inttypes.h> macros (int32_t -> PRId32). For those
* the macro name is returned on its own and the caller words the message
* differently -- writing "%d" for an int32_t is right on this target and
* wrong on the next one, which is the whole point of the macro.
*
* The conversion letter the user reached for is kept where it is meaningful:
* an unsigned fixed-width type printed with %x is pointed at PRIx32, not
* PRIu32. Returns NULL for a typedef with no single right answer
* (max_align_t) or one this does not know.
*/
struct printf_typedef_entry
{
    const char* _Notnull name;
    const char* _Notnull suffix;  /* the PRI macro's tail: "32", "LEAST8", "MAX" */
    bool is_unsigned;
};

static const char* printf_specifier_for_typedef(const char* name,
                                                     char conv,
                                                     char* buffer,
                                                     size_t buffer_size,
                                                     bool* p_is_macro)
{
    *p_is_macro = false;

    /* Typedefs that have a length modifier of their own. */
    if (strcmp(name, "size_t") == 0)
    {
        return "%zu"; /* unsigned whatever conversion was reached for */
    }
    if (strcmp(name, "ssize_t") == 0)
    {
        return "%zd";
    }
    if (strcmp(name, "ptrdiff_t") == 0)
    {
        return "%td";
    }
    if (strcmp(name, "nullptr_t") == 0)
    {
        return "%p";
    }
    static const struct printf_typedef_entry known[] = {
    {"int8_t", "8", false},
    {"int16_t", "16", false},
    {"int32_t", "32", false},
    {"int64_t", "64", false},
    {"uint8_t", "8", true},
    {"uint16_t", "16", true},
    {"uint32_t", "32", true},
    {"uint64_t", "64", true},
    {"int_least8_t", "LEAST8", false},
    {"int_least16_t", "LEAST16", false},
    {"int_least32_t", "LEAST32", false},
    {"int_least64_t", "LEAST64", false},
    {"uint_least8_t", "LEAST8", true},
    {"uint_least16_t", "LEAST16", true},
    {"uint_least32_t", "LEAST32", true},
    {"uint_least64_t", "LEAST64", true},
    {"int_fast8_t", "FAST8", false},
    {"int_fast16_t", "FAST16", false},
    {"int_fast32_t", "FAST32", false},
    {"int_fast64_t", "FAST64", false},
    {"uint_fast8_t", "FAST8", true},
    {"uint_fast16_t", "FAST16", true},
    {"uint_fast32_t", "FAST32", true},
    {"uint_fast64_t", "FAST64", true},
    {"intmax_t", "MAX", false},
    {"uintmax_t", "MAX", true},
    {"intptr_t", "PTR", false},
    {"uintptr_t", "PTR", true},
    };

    for (int i = 0; i < (int)(sizeof(known) / sizeof(known[0])); i++)
    {
        if (strcmp(name, known[i].name) != 0)
        {
            continue;
        }

        char letter = known[i].is_unsigned ? 'u' : 'd';

        if (known[i].is_unsigned &&
            (conv == 'o' || conv == 'x' || conv == 'X' || conv == 'u'))
        {
            letter = conv; /* PRIx32 rather than PRIu32 */
        }

        snprintf(buffer, buffer_size, "PRI%c%s", letter, known[i].suffix);
        *p_is_macro = true;
        return buffer;
    }

    return NULL;
}

/*
* The conversion this argument's type actually calls for, written out as it
* would appear in the format string. Reported as a suggestion next to a
* mismatch, so the message says what to write instead of only what is wrong.
*
* The default argument promotions a variadic call applies are already folded
* in: char and short arrive as int, float arrives as double, so those get the
* specifier for what actually reaches printf. Returns NULL when the type has
* no single obvious answer (a struct, a bitfield, void).
*/
static const char* printf_specifier_for_type(const struct type* p_type, const struct platform* target)
{
    if (type_is_array(p_type) || type_is_pointer(p_type))
    {
        struct type item = type_is_array(p_type) ? get_array_item_type(p_type) : type_remove_pointer(p_type);
        const char* r = "%p";
        if (type_is_char(&item))
        {
            r = "%s";
        }
        else if (type_is_wchar(&item, target))
        {
            r = "%ls";
        }
        type_destroy(&item);
        return r;
    }

    if (type_is_bool(p_type) || type_is_enum(p_type) || type_is_enumerator(p_type))
    {
        return "%d";
    }

    if (type_is_long_double(p_type))
    {
        return "%Lf";
    }

    if (type_is_floating_point(p_type))
    {
        return "%f"; /* float is promoted to double */
    }

    if (!type_is_integer(p_type))
    {
        return NULL;
    }

    switch (type_to_object_type(p_type, target))
    {
        case TYPE_SIGNED_CHAR:
        case TYPE_UNSIGNED_CHAR:
            return "%c";

        case TYPE_SIGNED_SHORT:
        case TYPE_SIGNED_INT:
            return "%d";

        case TYPE_UNSIGNED_SHORT:
        case TYPE_UNSIGNED_INT:
            return "%u";

        case TYPE_SIGNED_LONG:
            return "%ld";

        case TYPE_UNSIGNED_LONG:
            return "%lu";

        case TYPE_SIGNED_LONG_LONG:
            return "%lld";

        case TYPE_UNSIGNED_LONG_LONG:
            return "%llu";

        default:
        break;
    }

    return NULL;
}

/* Name of the type a conversion reads off the va_list, for the message. */
static const char* _Notnull object_type_to_name(enum object_type t)
{
    switch (t)
    {
        case TYPE_SIGNED_CHAR: return "signed char";
        case TYPE_UNSIGNED_CHAR: return "unsigned char";
        case TYPE_SIGNED_SHORT: return "short";
        case TYPE_UNSIGNED_SHORT: return "unsigned short";
        case TYPE_SIGNED_INT: return "int";
        case TYPE_UNSIGNED_INT: return "unsigned int";
        case TYPE_SIGNED_LONG: return "long";
        case TYPE_UNSIGNED_LONG: return "unsigned long";
        case TYPE_SIGNED_LONG_LONG: return "long long";
        case TYPE_UNSIGNED_LONG_LONG: return "unsigned long long";
        case TYPE_SIGNED_INT128: return "__int128";
        case TYPE_UNSIGNED_INT128: return "unsigned __int128";
        case TYPE_FLOAT: return "float";
        case TYPE_DOUBLE: return "double";
        case TYPE_LONG_DOUBLE: return "long double";
        default: break;
    }
    return "";
}

/* "an int", "a long long" -- the name with the article the message needs. */
static void object_type_to_phrase(enum object_type t, char* buffer, size_t buffer_size)
{
    const char* name = object_type_to_name(t);
    const char* article = (name[0] == 'i' || name[0] == 'u') ? "an" : "a";
    snprintf(buffer, buffer_size, "%s %s", article, name);
}

/*
* Both sides being integers is not enough: printf reads a fixed number of
* bytes off the va_list, chosen by the length modifier alone, so the length
* modifier has to name the type that is actually passed.
*
* What is compared is the TYPE, not the width it happens to have on this
* target: `%d` with a long is right on i686-pc-windows-msvc and wrong on aarch64-apple-darwin-clang, and
* a check that only compared widths would report it on one target and stay
* silent on the other. The type the ARGUMENT arrives with is the promoted
* one: a char or short is passed as an int, so `%d` is right for both.
* Signedness is not compared -- `%x` with an int is idiomatic and would
* drown the useful reports. Returns the object type the conversion expects,
* or -1 when this conversion is not type-checked ('w'/'wf', which are
* bit-precise, and the non-integer conversions).
*/
static int printf_expected_object_type(char conv, const char* length_text, const struct platform* target)
{
    const bool is_signed_conv = (conv == 'd' || conv == 'i');

    switch (conv)
    {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
        break;

        default:
            return -1;
    }

    /*
        'hh' and 'h' tell printf to narrow the value it prints; the argument
        still arrives promoted to int, so int is what is expected here.
    */
    if (length_text[0] == '\0' ||
        strcmp(length_text, "hh") == 0 ||
        strcmp(length_text, "h") == 0)
    {
        return is_signed_conv ? TYPE_SIGNED_INT : TYPE_UNSIGNED_INT;
    }

    if (strcmp(length_text, "l") == 0)
    {
        return is_signed_conv ? TYPE_SIGNED_LONG : TYPE_UNSIGNED_LONG;
    }

    /*
        intmax_t is the widest integer the target has: long long on the Windows
        targets, but the LP64 ones make long just as wide and typedef intmax_t
        to it. Either spelling is the widest integer there, so 'j' names long
        long here and the comparison lets long stand in for it when the two
        have the same width -- see printf_object_type_matches.
    */
    if (strcmp(length_text, "ll") == 0 || strcmp(length_text, "j") == 0)
    {
        return is_signed_conv ? TYPE_SIGNED_LONG_LONG : TYPE_UNSIGNED_LONG_LONG;
    }

    const struct platform* p_platform = target;

    if (strcmp(length_text, "z") == 0)
    {
        return p_platform->size_t_type; /* %zd is the signed counterpart, same width */
    }

    if (strcmp(length_text, "t") == 0)
    {
        return p_platform->ptrdiff_type;
    }

    return -1;
}

/*
* Does the argument's type match the one the conversion names? The signed and
* unsigned members of each pair are adjacent in enum object_type, the signed
* one first, so clearing the low bit compares the two types while leaving
* signedness out of it ("%x" with an int is idiomatic).
*/
static bool printf_object_type_matches(const struct platform* target,
                                       enum object_type actual,
                                       enum object_type expected,
                                       const char* length_text)
{
    if ((actual & ~1) == (expected & ~1))
        return true;

    /*
        'j' asked for the widest integer, spelled long long above. On a target
        where long is just as wide it is the same type, and that is the one
        intmax_t is a typedef for there.
    */
    if (strcmp(length_text, "j") == 0 &&
        (actual & ~1) == TYPE_SIGNED_LONG &&
        target_get_num_of_bits(target, TYPE_SIGNED_LONG) ==
        target_get_num_of_bits(target, TYPE_SIGNED_LONG_LONG))
    {
        return true;
    }

    return false;
}

/*
* The length modifier a typedef brings with it: size_t is printed with "%zu"
* whatever it resolves to, so writing "%d" for one is wrong even on a target
* where the two happen to be the same type. Returns NULL for a typedef that
* has no modifier of its own -- the fixed-width types are printed through
* their PRI macro, whose expansion is checked as an ordinary type.
*/
static const char* printf_length_modifier_for_typedef(const char* name)
{
    if (strcmp(name, "size_t") == 0 || strcmp(name, "ssize_t") == 0)
        return "z";

    if (strcmp(name, "ptrdiff_t") == 0)
        return "t";

    return NULL;
}

/*
* Checks one printf conversion (the part after '%', flags/width/precision
* already skipped) against the type of the matching argument. `length_text`
* is the length modifier that preceded the conversion as written ("l", "hh",
* "w32", ... or "" when there was none); only a lone 'l' changes what a
* conversion expects ("%ls" takes a wchar_t * rather than a char *). The rest
* is carried for the diagnostic alone, so it echoes the specifier the source
* actually wrote.
*/
static void check_printf_conversion(const struct parser_ctx* ctx,
                                    char conv,
                                    const char* length_text,
                                    const struct argument_expression* p_arg)
{
    const struct type* p_type = &p_arg->expression->object.type;

    bool ok = true;
    const char* expected = NULL;
    char expected_phrase[64] = { 0 };

    switch (conv)
    {
        case 'd':
        case 'i':
        case 'u':
        case 'o':
        case 'x':
        case 'X':
            ok = type_is_integer(p_type);
            expected = "an integer";
        break;

        case 'c':
            ok = type_is_integer(p_type) || type_is_char(p_type);
            expected = "an int";
        break;

        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
        case 'a':
        case 'A':
            ok = type_is_floating_point(p_type);
            expected = (strcmp(length_text, "L") == 0) ? "a long double" : "a double";
        break;

        case 's':
        {
            const bool wide = (strcmp(length_text, "l") == 0);

            if (type_is_array(p_type))
            {
                struct type item = get_array_item_type(p_type);
                ok = wide ? type_is_wchar(&item, &ctx->options.platform) : type_is_char(&item);
                type_destroy(&item);
            }
            else if (type_is_pointer(p_type))
            {
                struct type item = type_remove_pointer(p_type);
                ok = wide ? type_is_wchar(&item, &ctx->options.platform) : type_is_char(&item);
                type_destroy(&item);
            }
            else
            {
                ok = false;
            }
            expected = wide ? "a wchar_t *" : "a char *";
        }
        break;

        case 'p':
            /*
                An array argument decays to a pointer, exactly as it does for '%s'
                just above -- checking type_is_pointer alone reported
                `printf("%p", buffer)` for `char buffer[10]` as a type mismatch.
                A function designator decays too, but to a function pointer, which
                %p is not defined for; that one is still reported.
            */
            ok = type_is_pointer_or_array(p_type);
            expected = "a pointer";
        break;

        case 'n':
            ok = type_is_pointer(p_type);
            expected = "an int *";
        break;

        default:
            // unknown/unsupported conversion, nothing to check
            return;
    }

    if (ok)
    {
        /*
            Right kind of argument, but possibly not the type the length
            modifier names -- see printf_expected_object_type. Reported with
            the same wording, since for the caller it is the same mistake.
        */
        const int expected_object_type =
            printf_expected_object_type(conv, length_text, &ctx->options.platform);

        if (expected_object_type != -1)
        {
            struct type promoted = type_dup(p_type);
            type_integer_promotion(&promoted);
            const enum object_type actual_object_type =
                type_to_object_type(&promoted, &ctx->options.platform);
            type_destroy(&promoted);

            /*
                A bitfield arrives promoted to int like everything narrower;
                its own declared width says nothing about the va_list.
            */
            if (actual_object_type < TYPE_UNSIGNED_BITFIELD_1 &&
                !printf_object_type_matches(&ctx->options.platform,
                                            actual_object_type,
                                            (enum object_type)expected_object_type,
                                            length_text))
            {
                ok = false;
                object_type_to_phrase((enum object_type)expected_object_type,
                                      expected_phrase, sizeof expected_phrase);
                expected = expected_phrase;
            }

            /*
                A typedef that owns a length modifier has to be printed with
                it. This is what the type comparison above cannot see: on a
                target where size_t is unsigned int, "%d" names the very type
                the argument has and is still the wrong way to print it.
            */
            if (ok && !type_is_pointer(p_type) && !type_is_array(p_type))
            {
                const struct declarator* p_typedef =
                    printf_typedef_declarator(p_arg->expression);

                for (int level = 0; p_typedef != NULL && level < 8; level++)
                {
                    if (p_typedef->name_opt != NULL)
                    {
                        const char* required =
                            printf_length_modifier_for_typedef(p_typedef->name_opt->lexeme);

                        if (required != NULL)
                        {
                            if (strcmp(length_text, required) != 0)
                            {
                                ok = false;
                            }
                            break;
                        }
                    }

                    p_typedef = printf_next_typedef_declarator(p_typedef);
                }
            }
        }
        else if (type_is_floating_point(p_type))
        {
            /*
                Only 'L' selects long double; passing one to '%f' (or a double
                to '%Lf') reads the wrong number of bytes just the same.
            */
            const bool expects_long_double = (strcmp(length_text, "L") == 0);

            if (expects_long_double != type_is_long_double(p_type))
            {
                ok = false;
                expected = expects_long_double ? "a long double" : "a double";
            }
        }
    }

    if (!ok)
    {
        struct osstream ss = { 0 };
        print_type_no_names(&ss, p_type, &ctx->options.platform);

        /*
            print_type_no_names spells a type in flag order ("unsigned int long
            long"), which reads badly right next to the typedef it explains.
            For an arithmetic type the object type has the ordinary name.
        */
        const char* resolved_name = NULL;

        if (type_is_integer(p_type) || type_is_floating_point(p_type))
        {
            const enum object_type resolved_object_type = type_to_object_type(p_type, &ctx->options.platform);

            if (resolved_object_type < TYPE_UNSIGNED_BITFIELD_1)
            {
                resolved_name = object_type_to_name(resolved_object_type);
            }
        }

        if (resolved_name == NULL || resolved_name[0] == '\0')
        {
            resolved_name = ss.c_str;
        }

        const char* suggestion = NULL;

        /*
            Prefer the typedef's own conversion when the argument was written
            with one -- "%zu" says size_t, "%lu" only says "as wide as this
            target's size_t happens to be".
        */
        char macro_buffer[32] = { 0 };
        bool suggestion_is_macro = false;
        bool no_direct_format = false;

        /*
            Follow the typedef chain the argument was declared through, and take
            the first name the standard gives a conversion for. A pointer or an
            array is left out of this: the typedef found there names the base
            type, not what is being passed.
        */
        const char* written_typedef_name = NULL;
        const char* matched_typedef_name = NULL;

        if (!type_is_pointer(p_type) && !type_is_array(p_type) && !type_is_function(p_type))
        {
            const struct declarator* p_typedef = printf_typedef_declarator(p_arg->expression);

            for (int level = 0; p_typedef != NULL && level < 8; level++)
            {
                if (p_typedef->name_opt != NULL)
                {
                    if (written_typedef_name == NULL)
                    {
                        written_typedef_name = p_typedef->name_opt->lexeme;
                    }

                    if (strcmp(p_typedef->name_opt->lexeme, "max_align_t") == 0)
                    {
                        no_direct_format = true;
                        break;
                    }

                    suggestion = printf_specifier_for_typedef(p_typedef->name_opt->lexeme, conv,
                                                              macro_buffer, sizeof macro_buffer, &suggestion_is_macro);

                    if (suggestion != NULL)
                    {
                        matched_typedef_name = p_typedef->name_opt->lexeme;
                        break;
                    }
                }

                p_typedef = printf_next_typedef_declarator(p_typedef);
            }
        }

        if (suggestion == NULL && !no_direct_format)
        {
            suggestion = printf_specifier_for_type(p_type, &ctx->options.platform);
        }

        /*
            Name the type the way the call site writes it. A typedef that is
            only reported by what it resolves to ("unsigned long") tells the
            reader nothing about why %zu is the answer, so the typedef is named
            and then explained: 'size_t' (unsigned long). When the conversion
            was found further down a chain of typedefs, the link that carries
            it is named too: 'my_size' (size_t = unsigned long).
        */
        struct osstream type_ss = { 0 };

        if (written_typedef_name != NULL &&
                matched_typedef_name != NULL &&
                strcmp(written_typedef_name, matched_typedef_name) != 0)
        {
            ss_fprintf(&type_ss, "'%s' (%s = %s)", written_typedef_name, matched_typedef_name, resolved_name);
        }
        else if (written_typedef_name != NULL)
        {
            ss_fprintf(&type_ss, "'%s' (%s)", written_typedef_name, resolved_name);
        }
        else
        {
            ss_fprintf(&type_ss, "'%s'", empty_if_null(ss.c_str));
        }

        const char* type_text = type_ss.c_str ? type_ss.c_str : "";

        if (suggestion != NULL && suggestion_is_macro)
        {
            /*
                The fixed-width types have no portable conversion of their own,
                so the answer is the macro, not a specifier.
            */
            const struct marker expr_marker = expression_to_marker(p_arg->expression);
            diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                       "format for %s is \"%%\" %s, not '%%%s%c'",
                       type_text, suggestion, length_text, conv);
        }
        else if (suggestion != NULL)
        {
            const struct marker expr_marker = expression_to_marker(p_arg->expression);
            diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                       "format for %s is '%s', not '%%%s%c'",
                       type_text, suggestion, length_text, conv);
        }
        else
        {
            const struct marker expr_marker = expression_to_marker(p_arg->expression);
            diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                       "'%%%s%c' expects %s, not %s",
                       length_text, conv, expected, type_text);
        }

        ss_close(&type_ss);
        ss_close(&ss);
    }
}

/*
* Walks fmt looking for '%' conversions and matches each one against the
* corresponding argument in p_first_var_arg's list, reporting a type
* mismatch or an argument count mismatch through the diagnostic system.
*/
static void check_fmt(const struct parser_ctx* ctx,
                      const struct token* p_fmt_token,
                      const char* fmt,
                      struct argument_expression* _Opt p_first_var_arg)
{
    struct argument_expression* p_arg = p_first_var_arg;
    int n_specifiers = 0;

    const char* p = fmt;
    while (*p != '\0')
    {
        if (*p != '%')
        {
            p++;
            continue;
        }

        p++; // skip '%'

        if (*p == '%')
        {
            // literal '%%', no argument consumed
            p++;
            continue;
        }

        // flags
        while (*p == '-' || *p == '+' || *p == ' ' || *p == '0' || *p == '#')
            p++;

        // width
        if (*p == '*')
        {
            /*
                A '*' takes an argument of its own, so it counts for the
                numbering the "missing argument N" message uses -- and running
                out of arguments here is the same error as running out at the
                conversion, not something to pass over in silence.
            */
            n_specifiers++;
            if (p_arg == NULL)
            {
                diagnostic(W_FORMAT, ctx, p_fmt_token, NULL,
                           "too few arguments for format string (missing argument %d)", n_specifiers);
                return;
            }
            if (!type_is_integer(&p_arg->expression->object.type))
            {
                const struct marker expr_marker = expression_to_marker(p_arg->expression);
                diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                           "field width should have type int");
            }
            p_arg = p_arg->next;
            p++;
        }
        else
        {
            while (*p >= '0' && *p <= '9')
                p++;
        }

        // precision
        if (*p == '.')
        {
            p++;
            if (*p == '*')
            {
                n_specifiers++;
                if (p_arg == NULL)
                {
                    diagnostic(W_FORMAT, ctx, p_fmt_token, NULL,
                               "too few arguments for format string (missing argument %d)", n_specifiers);
                    return;
                }
                if (!type_is_integer(&p_arg->expression->object.type))
                {
                    const struct marker expr_marker = expression_to_marker(p_arg->expression);
                    diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                               "field precision should have type int");
                }
                p_arg = p_arg->next;
                p++;
            }
            else
            {
                while (*p >= '0' && *p <= '9')
                    p++;
            }
        }

        /*
            Length modifier. Only a lone 'l' changes what the conversion expects
            ("%ls" takes a wchar_t *); the others are kept as text so the
            diagnostic echoes what was written -- "%lld" used to be reported as
            "%d". C23's wN / wfN (%w32d, %wf16d) are consumed here as well:
            left unparsed, 'w' was taken for the conversion itself and the
            argument went unchecked.
        */
        char length_text[8] = { 0 };
        int length_len = 0;

        if (*p == 'w')
        {
            length_text[length_len++] = *p;
            p++;
            if (*p == 'f')
            {
                length_text[length_len++] = *p;
                p++;
            }
            while (*p >= '0' && *p <= '9')
            {
                if (length_len < (int)sizeof(length_text) - 1)
                {
                    length_text[length_len++] = *p;
                }
                p++;
            }
        }
        else if ((*p == 'h' && *(p + 1) == 'h') || (*p == 'l' && *(p + 1) == 'l'))
        {
            length_text[length_len++] = *p;
            p++;
            length_text[length_len++] = *p;
            p++;
        }
        else if (*p == 'h' || *p == 'l' || *p == 'j' || *p == 'z' || *p == 't' || *p == 'L')
        {
            length_text[length_len++] = *p;
            p++;
        }

        if (*p == '\0')
        {
            diagnostic(W_FORMAT, ctx, p_fmt_token, NULL, "incomplete format specifier");
            break;
        }

        const char conv = *p;
        p++;

        n_specifiers++;

        if (p_arg == NULL)
        {
            diagnostic(W_FORMAT, ctx, p_fmt_token, NULL,
                       "too few arguments for format string (missing argument %d)", n_specifiers);
            return;
        }

        check_printf_conversion(ctx, conv, length_text, p_arg);
        p_arg = p_arg->next;
    }

    if (p_arg != NULL)
    {
        const struct marker expr_marker = expression_to_marker(p_arg->expression);
        diagnostic(W_FORMAT, ctx, NULL, &expr_marker,
                   "too many arguments for format string");
    }
}

struct printf_like_function
{
    const char* _Notnull name;
    int fmt_arg_index; // 0-based index of the format string parameter
};

static const struct expression* find_resolved_string_literal(const struct expression* p_expression)
{
    for (;;)
    {
        if (p_expression->expression_type == EXPR_PRIMARY_GENERIC)
        {
            if (p_expression->generic_selection == NULL ||
                p_expression->generic_selection->p_view_selected_expression == NULL)
            {
                return NULL;
            }
            p_expression = p_expression->generic_selection->p_view_selected_expression;
            continue;
        }

        if (p_expression->expression_type == EXPR_CONDITIONAL)
        {
            if (!object_has_constant_value(&p_expression->condition_expr->object)) //lint 33 not null
                return NULL; // condition not a constant expression

            const struct expression* p_selected =
                object_is_true(&p_expression->condition_expr->object) ? 
                    (p_expression->left ? p_expression->left : p_expression->condition_expr) :
                    p_expression->right; //lint 33 not null

            if (p_selected == NULL)
                return NULL;

            p_expression = p_selected;
            continue;
        }

        if (p_expression->expression_type == EXPR_PRIMARY_DECLARATOR)
        {
            /*
            * accepts constexpr/const variables initialized with a literal
            * (e.g. constexpr char *fmt = "..."; constexpr char fmt[] = "...";
            * const char *fmt = "...";)
            */
            if (p_expression->declarator == NULL ||
                !(type_is_const_or_constexpr(&p_expression->declarator->object.type) ||
                  type_is_pointer_to_const(&p_expression->declarator->object.type)) ||
                p_expression->p_init_declarator == NULL ||
                p_expression->p_init_declarator->initializer == NULL ||
                p_expression->p_init_declarator->initializer->assignment_expression == NULL)
            {
                return NULL; // not a const/constexpr variable initialized with a literal
            }

            p_expression = p_expression->p_init_declarator->initializer->assignment_expression;
            continue;
        }

        break;
    }

    if (p_expression->expression_type != EXPR_PRIMARY_STRING_LITERAL)
        return NULL;

    return p_expression;
}

static void check_printf_like_call(const struct parser_ctx* ctx,
                                   const struct type* p_type,
                                   struct argument_expression_list* p_argument_expression_list)
{
    if (!is_diagnostic_enabled(&ctx->options, W_FORMAT))
        return;

    if (p_type->name_opt == NULL)
        return;

    static const struct printf_like_function printf_like_functions[] = {
    {"printf", 0},
    {"fprintf", 1},
    {"sprintf", 1},
    {"snprintf", 2},
    };

    const struct printf_like_function* p_info = NULL;
    for (int i = 0; i < (int)(sizeof(printf_like_functions) / sizeof(printf_like_functions[0])); i++)
    {
        if (strcmp(p_type->name_opt, printf_like_functions[i].name) == 0)
        {
            p_info = &printf_like_functions[i];
            break;
        }
    }

    if (p_info == NULL)
        return;

    struct argument_expression* p_fmt_arg = p_argument_expression_list->head;
    for (int i = 0; i < p_info->fmt_arg_index && p_fmt_arg != NULL; i++)
        p_fmt_arg = p_fmt_arg->next;

    if (p_fmt_arg == NULL)
        return;

    const struct expression* p_resolved_fmt = find_resolved_string_literal(p_fmt_arg->expression);
    if (p_resolved_fmt == NULL)
        return; // not a literal (or a statically resolvable _Generic/?: selecting one)

    if (!type_is_array_of_char(&p_resolved_fmt->object.type))
        return; // wide/L,u,u16,u32 string, decoded objects are not single bytes

    struct argument_expression* p_first_var_arg = p_fmt_arg->next;

    struct osstream ss = build_printf_format_text(p_resolved_fmt);

    check_fmt(ctx, p_fmt_arg->expression->first_token, ss.c_str != NULL ? ss.c_str : "", p_first_var_arg);

    ss_close(&ss);
}

/*
    flow.md 6.3: the flow analysis assumes a call through `const T* p`
    changes nothing reachable from *p. The const object an lvalue (or
    pointer) is reached through, below its own level: x for x->p->v, ...
    A cast stops the walk: an explicit cast is the programmer dropping const.
*/
static const struct expression* expression_reached_through_const(const struct expression* p_expression)
{
    const struct expression* p = p_expression;
    while (p != NULL)
    {
        switch (p->expression_type)
        {
            case EXPR_PRIMARY_PARENTHESIS:
                p = p->right;
                continue;

            case EXPR_POSTFIX_DOT:
                p = p->left;
                if (p && p != p_expression && type_is_const(&p->object.type))
                    return p;
                continue;

            case EXPR_POSTFIX_ARROW:
            case EXPR_POSTFIX_ARRAY:
                p = p->left;
                if (p && type_is_pointer(&p->object.type) && type_is_pointed_const(&p->object.type))
                    return p;
                continue;

            case EXPR_UNARY_CONTENT:
                p = p->right;
                if (p && type_is_pointer(&p->object.type) && type_is_pointed_const(&p->object.type))
                    return p;
                continue;

            default:
                return NULL;
        }
    }
    return NULL;
}

/*
    True when the const reaching p comes through a pointer (x->m, x[i], *x with x pointing to const):
    that object belongs to someone else. A const object of our own (f(const struct X x)) still has
    to move its owners at the end of its lifetime.
*/
static bool expression_const_through_pointer(const struct expression* p_expression)
{
    const struct expression* p = p_expression;
    while (p != NULL)
    {
        switch (p->expression_type)
        {
            case EXPR_PRIMARY_PARENTHESIS:
                p = p->right;
                continue;

            case EXPR_POSTFIX_DOT:
                p = p->left;
                continue;

            case EXPR_POSTFIX_ARROW:
            case EXPR_POSTFIX_ARRAY:
                p = p->left;
                if (p && type_is_pointer(&p->object.type) && type_is_pointed_const(&p->object.type))
                    return true;
                continue;

            case EXPR_UNARY_CONTENT:
                p = p->right;
                if (p && type_is_pointer(&p->object.type) && type_is_pointed_const(&p->object.type))
                    return true;
                continue;

            default:
                return false;
        }
    }
    return false;
}

/* the const object of warning 120: x for x, (x) or (*x); otherwise the expression (r->listener) */
static void expression_const_name(const struct expression* p_const, struct osstream* ss)
{
    const struct expression* p = p_const;
    while ((p->expression_type == EXPR_PRIMARY_PARENTHESIS || p->expression_type == EXPR_UNARY_CONTENT) &&
           p->right != NULL)
    {
        p = p->right;
    }

    if (p->expression_type == EXPR_PRIMARY_DECLARATOR)
        flow_expression_to_string(p, ss);
    else
        flow_expression_to_string(p_const, ss);

    /* a struct member (x->members) prints with a trailing '.' */
    if (ss->c_str && ss->size > 0 && ss->c_str[ss->size - 1] == '.')
    {
        ss->size--;
        ss->c_str[ss->size] = '\0';
    }
}

/* a write to what is reachable from a const object: the analysis assumes it does not change */
static void check_const_reachable_write(const struct parser_ctx* ctx, const struct expression* p_lvalue)
{
    if (type_is_const_recursive(&p_lvalue->object.type))
        return; /* C reports it (error 920) */

    const struct expression* p_const = expression_reached_through_const(p_lvalue);
    if (p_const == NULL)
        return;

    struct osstream ss_name = { 0 };
    struct osstream ss_const = { 0 };
    flow_expression_to_string(p_lvalue, &ss_name);
    expression_const_name(p_const, &ss_const);
    /* a postfix ++/-- operand ends at the operator: name the operand alone */
    if (ss_name.c_str && ss_name.size >= 2 &&
        (strcmp(ss_name.c_str + ss_name.size - 2, "++") == 0 || strcmp(ss_name.c_str + ss_name.size - 2, "--") == 0))
    {
        ss_name.size -= 2;
        ss_name.c_str[ss_name.size] = '\0';
    }
    const struct marker expr_marker = expression_to_marker(p_lvalue);
    diagnostic(W_CONST_REACHABLE_MODIFIED, ctx, NULL, &expr_marker,
               "'const' qualifier on '%s' does not propagate to '%s'",
               ss_const.c_str ? ss_const.c_str : "", ss_name.c_str ? ss_name.c_str : "");
    ss_close(&ss_name);
    ss_close(&ss_const);
}

/*
    A pointer reachable from a const parameter passed to a non-const pointer
    parameter: the callee may change it. To a const parameter it is fine:
    that function assumes the same and is checked the same way.
*/
const struct expression* _Notnull skip_parenthesis(const struct expression* expr)
{
    while (expr->expression_type == EXPR_PRIMARY_PARENTHESIS)
    {
        if (expr->right == NULL)
        {
           assert(0);
           break;
        }
        expr = expr->right;
    }
    return expr;
}

/* x->q or &x->q->v: the const object the pointer value lets out, as non-const; &x->v is C's error */
static const struct expression* pointer_value_reached_through_const(const struct expression* p_value)
{
    const struct expression* p = skip_parenthesis(p_value);

    if (p->expression_type == EXPR_UNARY_ADDRESSOF && p->right != NULL)
    {
        if (type_is_const(&p->right->object.type))
            return NULL;
        return expression_reached_through_const(p->right);
    }
    return expression_reached_through_const(p);
}

/* &x->q->v lets out what x reaches, like x->q: mark it for 82 */
static void mark_pointer_value_reachable_written(const struct expression* p_value)
{
    const struct expression* p = skip_parenthesis(p_value);

    if (p->expression_type == EXPR_UNARY_ADDRESSOF && p->right != NULL)
        mark_pointee_reachable_written(p->right, 2);
    else
        mark_pointee_reachable_written(p, 1);
}

static void check_const_reachable_argument(const struct parser_ctx* ctx,
                                           const struct type* p_param_type,
                                           const struct expression* p_argument)
{
    /* a non-const void* says it may write (memset); one that does not takes const void* */
    if (!type_is_pointer(p_param_type) || type_is_pointed_const(p_param_type))
        return;
    /* free(x->p): a move, checked by extended_check_assigment (99/120) */
    if (ctx->options.enable_cake_contracts && type_is_owner(p_param_type) &&
        (p_argument->object.type.type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER))
        return;
    if (!type_is_pointer_or_array(&p_argument->object.type))
        return;

    /* f(p->q): if p were const, this would be warning 120 */
    mark_pointer_value_reachable_written(p_argument);

    const struct expression* p_const = pointer_value_reached_through_const(p_argument);
    if (p_const == NULL)
        return;

    struct osstream ss_name = { 0 };
    struct osstream ss_const = { 0 };
    flow_expression_to_string(p_argument, &ss_name);
    expression_const_name(p_const, &ss_const);
    const struct marker expr_marker = expression_to_marker(p_argument);
    diagnostic(W_CONST_REACHABLE_MODIFIED, ctx, NULL, &expr_marker,
               "'const' qualifier on '%s' does not propagate to '%s', passed to a non-const parameter",
               ss_const.c_str ? ss_const.c_str : "", ss_name.c_str ? ss_name.c_str : "");
    ss_close(&ss_name);
    ss_close(&ss_const);
}

/* y = *x, return *x, f(*x): a struct copied by value carries its pointers without the const of x */
static void check_const_reachable_struct_copy(const struct parser_ctx* ctx,
                                              const struct type* p_dest_type,
                                              const struct expression* p_src,
                                              enum assigment_type assignment_type)
{
    if (!type_is_struct_or_union(p_dest_type) || !type_has_pointer_to_non_const_member(p_dest_type))
        return;

    /* f(struct X* p) { struct X y = *p; }: if p were const, this would be warning 120 */
    mark_pointee_reachable_written(p_src, 1);

    const struct expression* p_const = expression_reached_through_const(p_src);
    if (p_const == NULL)
        return;

    struct osstream ss_name = { 0 };
    struct osstream ss_const = { 0 };
    flow_expression_to_string(p_src, &ss_name);
    expression_const_name(p_const, &ss_const);
    const struct marker expr_marker = expression_to_marker(p_src);
    diagnostic(W_CONST_REACHABLE_MODIFIED, ctx, NULL, &expr_marker,
               assignment_type == ASSIGMENT_TYPE_RETURN ? "'const' qualifier on '%s' does not propagate to the pointers in '%s', returned by value" :
               assignment_type == ASSIGMENT_TYPE_PARAMETER ? "'const' qualifier on '%s' does not propagate to the pointers in '%s', passed by value" :
               "'const' qualifier on '%s' does not propagate to the pointers in '%s', copied by value",
               ss_const.c_str ? ss_const.c_str : "", ss_name.c_str ? ss_name.c_str : "");
    ss_close(&ss_name);
    ss_close(&ss_const);
}

/* p = x->p or return x->p: the non-const copy can change what const x reaches */
static void check_const_reachable_copy(const struct parser_ctx* ctx,
                                       const struct type* p_dest_type,
                                       const struct expression* p_src,
                                       enum assigment_type assignment_type)
{
    if (!type_is_pointer(p_dest_type) || type_is_pointed_const(p_dest_type))
        return;
    if (!type_is_pointer_or_array(&p_src->object.type))
        return;

    /* p = x->q: if x were const, this would be warning 120 */
    mark_pointer_value_reachable_written(p_src);

    const struct expression* p_const = pointer_value_reached_through_const(p_src);
    if (p_const == NULL)
        return;

    struct osstream ss_name = { 0 };
    struct osstream ss_const = { 0 };
    flow_expression_to_string(p_src, &ss_name);
    expression_const_name(p_const, &ss_const);
    const struct marker expr_marker = expression_to_marker(p_src);
    diagnostic(W_CONST_REACHABLE_MODIFIED, ctx, NULL, &expr_marker,
               assignment_type == ASSIGMENT_TYPE_RETURN ?
                   "'const' qualifier on '%s' does not propagate to '%s', returned as a non-const pointer" :
                   "'const' qualifier on '%s' does not propagate to '%s', copied to a non-const pointer",
               ss_const.c_str ? ss_const.c_str : "", ss_name.c_str ? ss_name.c_str : "");
    ss_close(&ss_name);
    ss_close(&ss_const);
}

static int compare_function_arguments(const struct parser_ctx* ctx,
                                      const struct type* p_type,
                                      struct argument_expression_list* p_argument_expression_list)
{
    try
    {
        const struct param* p_current_parameter_type = NULL;

        const struct param_list* p_param_list = type_get_func_or_func_ptr_params(p_type);
        if (p_param_list == NULL) throw;

        p_current_parameter_type = p_param_list->head;

        struct argument_expression* p_current_argument = p_argument_expression_list->head;

        if (p_current_parameter_type && type_is_void(&p_current_parameter_type->type))
        {
            // (void) function
            p_current_parameter_type = NULL;
        }

        while (p_current_argument && p_current_parameter_type)
        {
            check_assigment(ctx, &p_current_parameter_type->type, p_current_argument->expression, ASSIGMENT_TYPE_PARAMETER);
            check_const_reachable_argument(ctx, &p_current_parameter_type->type, p_current_argument->expression);
            p_current_argument = p_current_argument->next;
            p_current_parameter_type = p_current_parameter_type->next;
        }

        for (struct argument_expression* p_va_argument = p_current_argument;
             p_va_argument;
             p_va_argument = p_va_argument->next)
        {
            mark_pointee_escaped(NULL, p_va_argument->expression);
        }

        if (p_param_list->is_var_args)
        {
            check_printf_like_call(ctx, p_type, p_argument_expression_list);
        }

        if (p_current_parameter_type == NULL &&
            p_type->name_opt &&
            (strncmp(p_type->name_opt, "__builtin", sizeof("__builtin") - 1) == 0 ||
             strncmp(p_type->name_opt, "__c11_atomic_", sizeof("__c11_atomic_") - 1) == 0 ||
             strncmp(p_type->name_opt, "__atomic_", sizeof("__atomic_") - 1) == 0))
        {
            // some builtin function are like templates
            // For instance :
            // bool __builtin_add_overflow(type1 a, type2 b, type3 * res)
            // Then we declare as bool __builtin_add_overflow()
            // and we dont check  arguments
            return 0;
        }

        if (p_current_argument != NULL && !p_param_list->is_var_args)
        {
            diagnostic(C_ERROR_TOO_MANY_ARGUMENTS, ctx,
                       p_current_argument->expression->first_token, NULL,
                       "too many arguments in call to '%s'", p_type->name_opt ? p_type->name_opt : "function");
            throw;
        }

        if (p_current_parameter_type != NULL && !p_param_list->is_void)
        {
            if (p_argument_expression_list->tail)
            {
                diagnostic(C_ERROR_TOO_FEW_ARGUMENTS, ctx,
                           p_argument_expression_list->tail->expression->first_token,
                    NULL,
                           "too few arguments in call to '%s'", p_type->name_opt ? p_type->name_opt : "function");
            }
            else
            {
                diagnostic(C_ERROR_TOO_FEW_ARGUMENTS, ctx, ctx->current, NULL, "too few arguments in call to '%s'", p_type->name_opt ? p_type->name_opt : "function");
            }
            throw;
        }
    }
    catch
    {
        return 1; /* error */
    }

    return 0;
}

bool is_enumeration_constant(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (ctx->current->type != TK_IDENTIFIER)
    {
        return false;
    }

    if (ctx->current->flags & TK_FLAG_IDENTIFIER_IS_ENUMERATOR)
        return true;

    if (ctx->current->flags & TK_FLAG_IDENTIFIER_IS_NOT_ENUMERATOR)
        return false;

    const bool is_enumerator = find_enumerator(ctx, ctx->current->lexeme, NULL) != NULL;

    if (is_enumerator)
    {
        ctx->current->flags |= TK_FLAG_IDENTIFIER_IS_ENUMERATOR; //lint 120 (mutable)
    }
    else
    {
        ctx->current->flags |= TK_FLAG_IDENTIFIER_IS_NOT_ENUMERATOR; //lint 120 (mutable)
    }

    return is_enumerator;
}

bool is_first_of_floating_constant(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    /*
    * floating-constant:
    * decimal-floating-constant
    * hexadecimal-floating-constan
    */
    return ctx->current->type == TK_COMPILER_DECIMAL_FLOATING_CONSTANT ||
        ctx->current->type == TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT;
}

bool is_first_of_integer_constant(const struct parser_ctx* ctx)
{
    /*
    * integer-constant:
    * decimal-constant integer-suffixopt
    * octal-constant integer-suffixopt
    * hexadecimal-constant integer-suffixopt
    * binary-constant integer-suffixop
    */

    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_COMPILER_DECIMAL_CONSTANT ||
        ctx->current->type == TK_COMPILER_OCTAL_CONSTANT ||
        ctx->current->type == TK_COMPILER_HEXADECIMAL_CONSTANT ||
        ctx->current->type == TK_COMPILER_BINARY_CONSTANT;
}

bool is_predefined_constant(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_TRUE ||
        ctx->current->type == TK_KEYWORD_FALSE ||
        ctx->current->type == TK_KEYWORD_NULLPTR;
}

bool is_first_of_constant(const struct parser_ctx* ctx)
{
    /*
    * constant:
    * integer-constant
    * floating-constant
    * enumeration-constant
    * character-constant
    * predefined-constant
    */
    if (ctx->current == NULL)
        return false;

    return is_first_of_integer_constant(ctx) ||
        is_first_of_floating_constant(ctx) ||
        is_enumeration_constant(ctx) ||
        (ctx->current->type == TK_CHAR_CONSTANT) ||
        is_predefined_constant(ctx);
}

bool is_first_of_primary_expression(const struct parser_ctx* ctx)
{
    /*
    * primary-expression:
    * identifier
    * constant
    * string-literal
    * ( expression )
    * generic-selection
    * typeid (expression )
    */
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_IDENTIFIER ||
           is_first_of_constant(ctx) ||
           ctx->current->type == TK_STRING_LITERAL ||
           ctx->current->type == '(' ||
           ctx->current->type == TK_KEYWORD__GENERIC;
}

struct generic_association* _Owner generic_association(struct parser_ctx* ctx, const struct type* p_selection_type, bool is_discarded, bool* p_selected)
{
    *p_selected = false;

    struct generic_association* _Owner p_generic_association = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_generic_association = calloc(1, sizeof * p_generic_association);
        if (p_generic_association == NULL)
            throw;

        p_generic_association->first_token = ctx->current;

        /*
            generic - association:
            type-name : assignment-expression
            default : assignment-expression
        */
        if (ctx->current->type == TK_KEYWORD_DEFAULT)
        {
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
        else if (first_of_type_name(ctx))
        {
            bool old = ctx->inside_generic_association;
            ctx->inside_generic_association = true;

            p_generic_association->p_type_name = type_name(ctx);
            if (p_generic_association->p_type_name == NULL) throw;

            assert(p_generic_association->p_type_name->abstract_declarator != NULL);

            ctx->inside_generic_association = old;
            p_generic_association->type = make_type_using_declarator(ctx, p_generic_association->p_type_name->abstract_declarator);

            if (type_is_same(p_selection_type, &p_generic_association->type, false))
            {
                *p_selected = true;
            }
            else
            {
                /* not the same then it will be discarded */
                is_discarded = true;
            }
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "expected a type name or 'default' in generic association, got '%s'", get_diagnostic_token_text(ctx->current));
        }

        if (parser_match_tk(ctx, ':') != 0)
            throw;

        struct expression* _Owner p_expression_temp = checked_expression(ctx, is_discarded);
        if (p_expression_temp == NULL)
        {
            throw;
        }

        p_generic_association->expression = p_expression_temp;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }
        p_generic_association->last_token = ctx->current;
    }
    catch
    {
        generic_association_delete(p_generic_association);
        p_generic_association = NULL;
    }

    return p_generic_association;
}

struct generic_assoc_list generic_association_list(struct parser_ctx* ctx, struct generic_selection* p_generic_selection, bool is_discarded)
{
    struct generic_assoc_list list = { 0 };
    struct type lvalue_type = { 0 };
    struct type* p_selection_type = NULL;

    try
    {
        if (p_generic_selection->expression)
        {
            p_selection_type = &p_generic_selection->expression->object.type;

            if (expression_is_subjected_to_lvalue_conversion(p_generic_selection->expression))
            {
                lvalue_type = type_lvalue_conversion(&p_generic_selection->expression->object.type, &ctx->options.platform);
                p_selection_type = &lvalue_type;
            }
        }
        else if (p_generic_selection->type_name)
        {
            p_selection_type = &p_generic_selection->type_name->abstract_declarator->object.type;
        }
        else
        {
            throw;
        }

        struct token* p_default_generic_association_first_token = NULL;
        struct expression* p_default_generic_association_expression = NULL;

        bool selected = false;
        struct generic_association* _Owner p_generic_association = generic_association(ctx, p_selection_type, is_discarded, &selected);

        if (p_generic_association == NULL)
            throw;

        if (selected)
        {
            assert(p_generic_selection->p_view_selected_expression == NULL);
            p_generic_selection->p_view_selected_expression = p_generic_association->expression;
        }

        if (p_generic_association->first_token->type == TK_KEYWORD_DEFAULT)
        {
            p_default_generic_association_first_token = p_generic_association->first_token;
            p_default_generic_association_expression = p_generic_association->expression;
        }

        generic_assoc_list_add(&list, p_generic_association);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        while (ctx->current->type == ',')
        {
            check_expr_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (p_generic_selection->p_view_selected_expression)
            {
                /* we already have a selection, others will be discarded */
                is_discarded = true;
            }

            selected = false;
            struct generic_association* _Owner p_generic_association2 = generic_association(ctx, p_selection_type, is_discarded, &selected);
            if (p_generic_association2 == NULL)
                throw;

            if (selected)
            {
                if (p_generic_selection->p_view_selected_expression)
                {
                    if (diagnostic(C_ERROR_DUPLICATE_DEFAULT_GENERIC_ASSOCIATION,
                                   ctx,
                                   p_generic_association2->first_token,
                        NULL,
                                   "type is compatible with a previous generic association"))
                    {

                        diagnostic(W_LOCATION,
                                   ctx,
                                   p_generic_selection->p_view_selected_expression->first_token,
                            NULL,
                                   "previous association");
                    }
                }
                else
                {
                    p_generic_selection->p_view_selected_expression = p_generic_association2->expression;
                }
            }

            if (p_generic_association2->first_token->type == TK_KEYWORD_DEFAULT)
            {
                if (p_default_generic_association_first_token != NULL)
                {
                    if (diagnostic(C_ERROR_DUPLICATE_DEFAULT_GENERIC_ASSOCIATION,
                                   ctx,
                                   p_generic_association2->first_token,
                        NULL,
                                   "duplicate default generic association"))
                    {
                        diagnostic(W_LOCATION,
                                   ctx,
                                   p_default_generic_association_first_token,
                            NULL,
                                   "previous default generic association");
                    }
                }
                else
                {
                    p_default_generic_association_first_token = p_generic_association2->first_token;
                    p_default_generic_association_expression = p_generic_association2->expression;
                }
            }

            generic_assoc_list_add(&list, p_generic_association2);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }

        if (p_generic_selection->p_view_selected_expression == NULL &&
            p_default_generic_association_expression != NULL)
        {
            p_generic_selection->p_view_selected_expression = p_default_generic_association_expression;
        }
    }
    catch
    {
    }
    type_destroy(&lvalue_type);
    return list;
}

void generic_association_delete(struct generic_association* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        type_name_delete(p->p_type_name);
        expression_delete(p->expression);
        type_destroy(&p->type);
        free(p); //lint 29 assert line 2247
    }
}

void generic_assoc_list_add(struct generic_assoc_list* list, struct generic_association* _Owner pitem)
{
    if (list->head == NULL)
    {
        list->head = pitem;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);
        list->tail->next = pitem; //lint 26 33
    }
    list->tail = pitem;
}

void generic_assoc_list_destroy(_Dtor struct generic_assoc_list* p)
{
    struct generic_association* _Owner item = p->head;
    while (item)
    {
        struct generic_association* _Owner next = item->next;
        item->next = NULL;
        generic_association_delete(item);
        item = next;
    }
}

void generic_assoc_list_swap(struct generic_assoc_list* a, struct generic_assoc_list* b)
{
    struct generic_assoc_list temp = *a;
    *a = *b;
    *b = temp;
}

void generic_selection_delete(struct generic_selection* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->expression);
        type_name_delete(p->type_name);
        generic_assoc_list_destroy(&p->generic_assoc_list);
        free(p);
    }
}

struct generic_selection* _Owner generic_selection(struct parser_ctx* ctx, bool is_discarded)
{
    /*
        C23
        generic-selection:
        _Generic ( assignment-expression , generic-assoc-ctx )
    */

    /*
    * Extension
    * generic-selection:
    * "_Generic" ( generic-argument, generic-assoc-list )
    *
    * generic-argument:
    * assignment-expression
    * type-name
    */

    struct generic_selection* _Owner p_generic_selection = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_generic_selection = calloc(1, sizeof * p_generic_selection);
        if (p_generic_selection == NULL)
            throw;

        p_generic_selection->first_token = ctx->current;
        p_generic_selection->last_token = ctx->current;

        if (parser_match_tk(ctx, TK_KEYWORD__GENERIC) != 0)
            throw;
        if (parser_match_tk(ctx, '(') != 0)
            throw;

        if (first_of_type_name(ctx))
        {
            /* extension */
            p_generic_selection->type_name = type_name(ctx);
            if (p_generic_selection->type_name == NULL)
                throw;
        }
        else
        {
            p_generic_selection->expression = checked_expression(ctx, is_discarded);
            if (p_generic_selection->expression == NULL)
                throw;
        }

        if (parser_match_tk(ctx, ',') != 0)
            throw;

        struct generic_assoc_list list = generic_association_list(ctx, p_generic_selection, is_discarded);
        generic_assoc_list_swap(&p_generic_selection->generic_assoc_list, &list);
        generic_assoc_list_destroy(&list);

        if (p_generic_selection->generic_assoc_list.head == NULL) throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_generic_selection->last_token = ctx->current;

        if (parser_match_tk(ctx, ')') != 0)
        {
            throw;
        }
    }
    catch
    {
        generic_selection_delete(p_generic_selection);
        p_generic_selection = NULL;
    }
    return p_generic_selection;
}

struct expression* _Owner character_constant_expression(struct parser_ctx* ctx)
{
    struct expression* _Owner p_expression_node = NULL;

    const unsigned long long
        wchar_max_value = integer128_to_ull(target_unsigned_max(&ctx->options.platform, ctx->options.platform.wchar_t_type));

    const unsigned long long
        int_max_value = integer128_to_ull(target_signed_max(&ctx->options.platform, TYPE_SIGNED_INT));

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_expression_node = calloc(1, sizeof * p_expression_node);
        if (p_expression_node == NULL)
            throw;

        p_expression_node->expression_type = EXPR_PRIMARY_CHAR_LITERAL;
        p_expression_node->first_token = ctx->current;
        p_expression_node->last_token = p_expression_node->first_token;
        p_expression_node->object.type.attributes_flags |= CAKE_HIDDEN_ATTRIBUTE_INT_LIKE_CHAR;
        p_expression_node->object.type.category = TYPE_CATEGORY_ITSELF;

        const unsigned char* p = (const unsigned char*)ctx->current->lexeme;

        if (p[0] == 'u' && p[1] == '8')
        {
            p++;
            p++;
            p++;

            // A UTF-8 character constant has type char8_t.
            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_CHAR;

            unsigned int c = 0;
            p = str_utf8_decode(p, &c);
            if (p == NULL)
            {
                throw;
            }

            /*
               an octal or hexadecimal escape is the value of the code unit,
               any value of char8_t (6.4.4.5): u8'\xff' is 255
            */
            bool numeric_escape = false;

            if (c == '\\')
            {
                numeric_escape = *p == 'x' || (*p >= '0' && *p <= '7');
                p = escape_sequences_decode_opt(p, &c);
                if (p == NULL)
                {
                    diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                    throw;
                }
            }

            if (*p != '\'')
            {
                diagnostic(C_MULTICHAR_ERROR, ctx, ctx->current, NULL, "Unicode character literals may not contain multiple characters");
            }

            if (numeric_escape ? c > 0xff : c > 0x7f)
            {
                diagnostic(C_CHARACTER_NOT_ENCODABLE_IN_A_SINGLE_CODE_UNIT, ctx, ctx->current, NULL, "character not encodable in a single code unit");
            }

            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &p_expression_node->object.type);
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_unsigned_char(&ctx->options.platform, (unsigned char)c); // , ctx->evaluation_is_disabled);
                type_swap(&p_expression_node->object.type, &t);
                type_destroy(&t);
            }
        }
        else if (p[0] == 'u')
        {
            p++;
            p++;

            // A UTF-16 character constant has type char16_t which is an unsigned integer types defined in the <uchar.h> header
            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_SHORT;

            unsigned int c = 0;
            p = str_utf8_decode(p, &c);
            if (p == NULL)
            {
                throw;
            }

            if (c == '\\')
            {
                p = escape_sequences_decode_opt(p, &c);
                if (p == NULL)
                {
                    diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                    throw;
                }
            }

            if (*p != '\'')
            {
                diagnostic(W_MULTICHAR_ERROR, ctx, ctx->current, NULL, "Unicode character literals may not contain multiple characters");
            }

            if (c > UINT16_MAX)
            {
                diagnostic(W_MULTICHAR_ERROR, ctx, ctx->current, NULL, "character too large for enclosing character literal type");
            }


            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &p_expression_node->object.type);
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_uint16(&ctx->options.platform, (uint16_t)c);
                type_swap(&p_expression_node->object.type, &t);
                type_destroy(&t);
            }
        }
        else if (p[0] == 'U')
        {
            p++;
            p++;

            // A UTF-32 character constant has type char16_t which is an unsigned integer types defined in the <uchar.h> header
            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_INT;

            unsigned int c = 0;
            p = str_utf8_decode(p, &c);
            if (p == NULL)
            {
                throw;
            }

            if (c == '\\')
            {
                p = escape_sequences_decode_opt(p, &c);
                if (p == NULL)
                {
                    diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                    throw;
                }
            }

            if (*p != '\'')
            {
                diagnostic(W_MULTICHAR_ERROR, ctx, ctx->current, NULL, "Unicode character literals may not contain multiple characters");
            }

            // Official definition (ISO/IEC 10646)
            // CS codespace — the finite set of code points from 0 to 0x10FFFF (inclusive).
            if (c > 0x10FFFF || c > UINT32_MAX)
            {
                diagnostic(W_MULTICHAR_ERROR, ctx, ctx->current, NULL, "character too large for enclosing character literal type");
            }

            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &p_expression_node->object.type);
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_uint32(&ctx->options.platform, c);
                type_swap(&p_expression_node->object.type, &t);
                type_destroy(&t);
            }
        }
        else if (p[0] == 'L')
        {
            // A wchar_t character constant is prefixed by the letter L
            p++;
            p++;

            p_expression_node->object.type.type_specifier_flags =
                object_type_to_type_specifier(ctx->options.platform.wchar_t_type);

            /*
            * wchar_t character constant prefixed by the letter L has type wchar_t, an integer type defined in
            * the <stddef.h> header. The value of a wchar_t character constant containing a single multibyte
            * character that maps to a single member of the extended execution character set is the wide character
            * corresponding to that multibyte character in the implementation-defined wide literal encoding
            * (6.2.9). The value of a wchar_t character constant containing more than one multibyte character or a
            * single multibyte character that maps to multiple members of the extended execution character set,
            * or containing a multibyte character or escape sequence not represented in the extended execution
            * character set, is implementation-defined.
            */
            long long value = 0;
            while (*p != '\'')
            {
                unsigned int c = 0;
                p = str_utf8_decode(p, &c);
                if (p == NULL)
                {
                    throw;
                }

                if (c == '\\')
                {
                    p = escape_sequences_decode_opt(p, &c);
                    if (p == NULL)
                    {
                        diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                        throw;
                    }
                }

                if (c < 0x80)
                {
                    value = value * 256 + c;
                }
                else
                {
                    // decoded
                    value = c;
                }

                if (value > (long long)wchar_max_value)
                {
                    diagnostic(W_OUT_OF_BOUNDS, ctx, ctx->current, NULL, "character constant too long for its type", ctx->current->lexeme);
                    break;
                }
            }

            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &p_expression_node->object.type);
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_wchar_t(&ctx->options.platform, (unsigned int)value);
                type_swap(&p_expression_node->object.type, &t);
                type_destroy(&t);
            }
        }
        else
        {
            p++;
            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_INT;

            /*
            * An integer character constant has type int. The value of an integer character constant containing
            * a single character that maps to a single value in the literal encoding (6.2.9) is the numerical value
            * of the representation of the mapped character in the literal encoding interpreted as an integer.
            * The value of an integer character constant containing more than one character (e.g., ’ab’), or
            * containing a character or escape sequence that does not map to a single value in the literal encoding,
            * is implementation-defined. If an integer character constant contains a single character or escape
            * sequence, its value is the one that results when an object with type char whose value is that of the
            * single character or escape sequence is converted to type int.
            */
            bool multi_character_literal = false;
            long long value = 0;
            while (*p != '\'')
            {
                unsigned int c = 0;
                p = str_utf8_decode(p, &c);
                if (p == NULL)
                {
                    throw;
                }

                if (c == '\\')
                {
                    p = escape_sequences_decode_opt(p, &c);
                    if (p == NULL)
                    {
                        diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                        throw;
                    }
                }
                if (multi_character_literal)
                {
                    value = ((unsigned long long) value) * 256 + c;
                }
                else
                {
                    struct object obj = object_make_char(&ctx->options.platform, (int)c);
                    value = integer128_to_ll(obj.value.host_integer128);
                    object_destroy(&obj);
                }

                if (value > (long long)int_max_value)
                {
                    diagnostic(W_OUT_OF_BOUNDS, ctx, ctx->current, NULL, "character constant too long for its type", ctx->current->lexeme);
                    break;
                }
                multi_character_literal = true;
            }
            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &p_expression_node->object.type);
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_signed_int(&ctx->options.platform, value);
                type_swap(&p_expression_node->object.type, &t);
                type_destroy(&t);
            }
        }

        parser_match(ctx);
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        // warning: character constant too long for its type
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }
    return p_expression_node;
}

int convert_to_number(struct parser_ctx* ctx, struct expression* p_expression_node, const struct platform* target)
{
    const unsigned long long unsigned_int_max_value =
        integer128_to_ull(target_unsigned_max(&ctx->options.platform, TYPE_UNSIGNED_INT));

    const unsigned long long signed_int_max_value =
        integer128_to_ull(target_signed_max(&ctx->options.platform, TYPE_SIGNED_INT));

    const unsigned long long signed_long_max_value =
        integer128_to_ull(target_signed_max(&ctx->options.platform, TYPE_SIGNED_LONG));

    const unsigned long long unsigned_long_max_value =
        integer128_to_ull(target_unsigned_max(&ctx->options.platform, TYPE_UNSIGNED_LONG));

    const unsigned long long signed_long_long_max_value =
        integer128_to_ull(target_signed_max(&ctx->options.platform, TYPE_SIGNED_LONG_LONG));

    const unsigned long long unsigned_long_long_max_value =
        integer128_to_ull(target_unsigned_max(&ctx->options.platform, TYPE_UNSIGNED_LONG_LONG));

    errno = 0;

    if (ctx->current == NULL)
    {
        unexpected_end_of_file(ctx);
        return 1;
    }

    struct token* token = ctx->current;

    /* copy removing separators */
    // one of the largest buffers needed would be 128 bits binary...
    // 0xb1'1'1....
    int c = 0;
    char buffer[128 * 2 + 4] = { 0 };
    const char* s = token->lexeme;
    while (*s)
    {
        if (*s != '\'')
        {
            buffer[c] = *s;
            c++;
        }
        s++;
    }

    char errormsg[100] = { 0 };
    char suffix[4] = { 0 };
    enum token_type r = parse_number(buffer, suffix, errormsg);

    if (r == TK_NONE)
    {
        diagnostic(
            C_INVALID_TOKEN,
            ctx,
            token,
            NULL,
            errormsg);
        return 0;
    }

    switch (token->type)
    {
        case TK_COMPILER_DECIMAL_CONSTANT:
        case TK_COMPILER_OCTAL_CONSTANT:
        case TK_COMPILER_HEXADECIMAL_CONSTANT:
        case TK_COMPILER_BINARY_CONSTANT:
        {
            unsigned long long value = 0;
            switch (token->type)
            {
                case TK_COMPILER_DECIMAL_CONSTANT:
                    value = strtoull(buffer, NULL, 10);
                break;
                case TK_COMPILER_OCTAL_CONSTANT:
                    if (buffer[1] == 'o' || buffer[1] == 'O')
                    {
                        // C2Y
                        // https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3319.htm
                        value = strtoull(buffer + 2, NULL, 8);
                    }
                    else
                    {
                        value = strtoull(buffer + 1, NULL, 8);
                    }
                break;
                case TK_COMPILER_HEXADECIMAL_CONSTANT:
                    value = strtoull(buffer + 2, NULL, 16);
                break;
                case TK_COMPILER_BINARY_CONSTANT:
                    value = strtoull(buffer + 2, NULL, 2);
                break;
                default:
                break;
            }

            /* a _BitInt literal (wb, uwb) can be wider than an unsigned long long, it is checked below */
            const bool suffix_is_bitint = suffix[0] == 'W' || (suffix[0] == 'U' && suffix[1] == 'W');

            /* the host strtoull stops at its own unsigned long long; the target one can be narrower */
            if (((value == ULLONG_MAX && errno == ERANGE) || value > unsigned_long_long_max_value) && !suffix_is_bitint)
            {
                diagnostic(
                C_ERROR_LITERAL_OVERFLOW,
                ctx,
                token,
                NULL,
                "integer literal is too large to be represented in any integer type");
            }

            // This code follows the table in the standard.

            const bool is_msvc = target->dialect_msvc_like_decimal_literal_type;

            const bool is_decimal_constant = (token->type == TK_COMPILER_DECIMAL_CONSTANT);
            const bool suffix_none = (suffix[0] == '\0');
            const bool suffix_u = (suffix[0] == 'U' && suffix[1] == '\0');

            const bool suffix_l = ((suffix[0] == 'L' && suffix[1] == '\0')) ||
            ((suffix[0] == 'i' && suffix[1] == '3' && suffix[2] == '2' && suffix[3] == '\0'));

            const bool suffix_ul = (suffix[0] == 'U' && suffix[1] == 'L' && suffix[2] == '\0');

            const bool suffix_ll = (suffix[0] == 'L' && suffix[1] == 'L' && suffix[2] == '\0') ||
            (suffix[0] == 'i' && suffix[1] == '6' && suffix[2] == '4' && suffix[3] == '\0');

            const bool suffix_ull = (suffix[0] == 'U' && suffix[1] == 'L' && suffix[2] == 'L' && suffix[3] == '\0');

            const bool suffix_wb = (suffix[0] == 'W' && suffix[1] == 'B' && suffix[2] == '\0');
            const bool suffix_uwb = (suffix[0] == 'U' && suffix[1] == 'W' && suffix[2] == 'B' && suffix[3] == '\0');

            object_destroy(&p_expression_node->object);
            p_expression_node->object = (struct object){ 0 };

            if (suffix_wb || suffix_uwb)
            {
                /*
                  6.4.4.1: the type is the bit-precise integer with the
                  smallest width that holds the value; the signed one keeps
                  one extra bit for the sign.
                */
                /* read again, the value can be wider than an unsigned long long */
                const char* digits = buffer;
                int base = 10;
                switch (token->type)
                {
                    case TK_COMPILER_OCTAL_CONSTANT:
                        digits = (buffer[1] == 'o' || buffer[1] == 'O') ? buffer + 2 : buffer + 1;
                        base = 8;
                        break;
                    case TK_COMPILER_HEXADECIMAL_CONSTANT:
                        digits = buffer + 2;
                        base = 16;
                        break;
                    case TK_COMPILER_BINARY_CONSTANT:
                        digits = buffer + 2;
                        base = 2;
                        break;
                    default:
                        break;
                }

                bool too_wide = false;
                const struct integer128 value128 = integer128_from_digits(digits, base, &too_wide);

                int width = 0;
                struct integer128 v = value128;
                while (!integer128_is_zero(v))
                {
                    width++;
                    v = integer128_shr_u(v, 1);
                }

                const int maxwidth = target_bitint_maxwidth(&ctx->options.platform);

                if (suffix_uwb)
                {
                    if (width < 1)
                    {
                        width = 1;
                    }

                    if (too_wide || width > maxwidth)
                    {
                        diagnostic(C_ERROR_LITERAL_OVERFLOW,
                                   ctx,
                                   token,
                                   NULL,
                                   "integer literal is too large to be represented in an unsigned _BitInt of the supported width");
                        width = maxwidth;
                    }
                    p_expression_node->object = object_make_unsigned_bitint(width, 0);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_BITINT;
                }
                else
                {
                    width++; /* sign bit */
                    if (width < 2)
                    {
                        width = 2;
                    }

                    if (too_wide || width > maxwidth)
                    {
                        diagnostic(C_ERROR_LITERAL_OVERFLOW,
                                   ctx,
                                   token,
                                   NULL,
                                   "integer literal is too large to be represented in a signed _BitInt of the supported width");
                        width = maxwidth;
                    }
                    p_expression_node->object = object_make_signed_bitint(width, 0);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_BITINT;
                }

                /* the value fits in width bits (the sign bit is 0 for wb), unless it was reported above */
                p_expression_node->object.value.host_integer128 = suffix_uwb ?
                    integer128_wrap_u(value128, width) :
                    integer128_wrap_s(value128, width);
                p_expression_node->object.type.bitint_width = width;
            }
            else if (suffix_none)
            {
                if (value <= signed_int_max_value)
                {
                    p_expression_node->object = object_make_signed_int(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_INT;
                }
                else if (value <= unsigned_int_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_int(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_INT;
                }
                else if (value <= signed_long_max_value)
                {
                    p_expression_node->object = object_make_signed_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG;
                }
                else if (value <= unsigned_long_max_value && (!is_decimal_constant || is_msvc))
                {
                    p_expression_node->object = object_make_unsigned_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG;
                }
                else if (value <= signed_long_long_max_value)
                {
                    p_expression_node->object = object_make_signed_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG;
                }
                else if (value <= unsigned_long_long_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
                else
                {
                    diagnostic(W_IMPLICITLY_UNSIGNED_LITERAL,
                               ctx,
                               token,
                    NULL,
                               "integer literal is too large to be represented in a signed integer type, interpreting as unsigned");

                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_UNSIGNED;
                }
            }
            else if (suffix_u)
            {
                if (value <= unsigned_int_max_value)
                {
                    p_expression_node->object = object_make_unsigned_int(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_INT;
                }
                else if (value <= unsigned_long_max_value)
                {
                    p_expression_node->object = object_make_unsigned_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG;
                }
                else // if (value <= unsigned_long_long_max_value)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
            }
            else if (suffix_l)
            {
                if (value <= signed_long_max_value)
                {
                    p_expression_node->object = object_make_signed_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG;
                }
                else if (value <= unsigned_long_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG;
                }
                else if (value <= signed_long_long_max_value)
                {
                    p_expression_node->object = object_make_signed_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG;
                }
                else if (value <= unsigned_long_long_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
                else
                {
                    diagnostic(W_IMPLICITLY_UNSIGNED_LITERAL,
                               ctx,
                               token,
                    NULL,
                               "integer literal is too large to be represented in a signed integer type, interpreting as unsigned");

                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_UNSIGNED;
                }
            }
            else if (suffix_ul)
            {
                if (value <= unsigned_long_max_value)
                {
                    p_expression_node->object = object_make_unsigned_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG;
                }
                else // if (value <= unsigned_long_long_max_value)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
            }
            else if (suffix_ll)
            {
                if (value <= signed_long_long_max_value)
                {
                    p_expression_node->object = object_make_signed_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG;
                }
                else if (value <= unsigned_long_long_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
                else
                {
                    diagnostic(W_IMPLICITLY_UNSIGNED_LITERAL,
                               ctx,
                               token,
                    NULL,
                               "integer literal is too large to be represented in a signed integer type, interpreting as unsigned");

                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_UNSIGNED;
                }
            }
            else if (suffix_ull)
            {
                // if (value <= unsigned_long_long_max_value && !is_decimal_constant)
                {
                    p_expression_node->object = object_make_unsigned_long_long(&ctx->options.platform, value);
                    p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG;
                }
            }
        }
        break;

        case TK_COMPILER_DECIMAL_FLOATING_CONSTANT:
        case TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT:
        {
            errno = 0;
            if (suffix[0] == 'F')
            {
                const double value = literal_strtod(buffer);
                if (errno == ERANGE)
                {
                    if (isinf(value))
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant exceeds range of float");
                    }
                    else if (value == 0)
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant truncated to zero");
                    }
                }
                else if ((value > 0 && value > (double)FLT_MAX) ||
                (value < 0 && value < -(double)FLT_MAX))
                {
                    diagnostic(W_FLOAT_RANGE,
                               ctx,
                               token,
                    NULL,
                               "floating constant exceeds range of float");
                }
                else if (value > 0 && value < (double)FLT_MIN)
                {
                    /* Minimum positive */
                    diagnostic(W_FLOAT_RANGE,
                               ctx,
                               token,
                               NULL,
                               "floating constant is too small for float");
                }
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_float(&ctx->options.platform, value);
                p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_FLOAT;
            }
            else if (suffix[0] == 'L')
            {
                const long double value = literal_strtold(buffer);

                if (errno == ERANGE)
                {
                    if (isinf(value))
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant exceeds range of long double");
                    }
                    else if (value == 0)
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant truncated to zero");
                    }
                }

                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_long_double(&ctx->options.platform, value);
                p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_DOUBLE | TYPE_SPECIFIER_LONG;                                
            }
            else
            {
                const double value = literal_strtod(buffer);
                if (errno == ERANGE)
                {
                    if (isinf(value))
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant exceeds range of double");
                    }
                    else if (value == 0)
                    {
                        diagnostic(W_FLOAT_RANGE,
                                   ctx,
                                   token,
                        NULL,
                                   "floating constant truncated to zero");
                    }
                }
                object_destroy(&p_expression_node->object);
                p_expression_node->object = object_make_double(&ctx->options.platform, value);
                p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_DOUBLE;
            }
        }
        break;

        default:
            assert(false);
        break;
    }

    return 0;
}

static bool is_integer_or_floating_constant(enum token_type type)
{
    return type == TK_COMPILER_DECIMAL_CONSTANT ||
        type == TK_COMPILER_OCTAL_CONSTANT ||
        type == TK_COMPILER_HEXADECIMAL_CONSTANT ||
        type == TK_COMPILER_BINARY_CONSTANT ||
        type == TK_COMPILER_DECIMAL_FLOATING_CONSTANT ||
        type == TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT;
}

/* the file scope (or enclosing function static) objects a function uses: its parameters may point to them (see flow_create_parameter_same_objects) */
static void record_used_global(struct declarator* _Opt p_function, const struct declarator* _Opt p_declarator)
{
    if (p_function == NULL)
        return;

    for (int i = 0; i < p_function->used_globals_count; i++)
    {
        if (p_function->used_globals[i] == p_declarator) //lint 33
        {
            return; /* already recorded */
        }
    }

    if (p_function->used_globals_count == p_function->used_globals_capacity)
    {
        const int new_capacity = grow_int(p_function->used_globals_capacity, 4, sizeof(p_function->used_globals[0]));
        const struct declarator** _Owner p_new = NULL;
        if (new_capacity != p_function->used_globals_capacity)
            p_new = realloc(p_function->used_globals, new_capacity * sizeof(p_function->used_globals[0]));
        if (p_new != NULL)
        {
            p_function->used_globals = p_new; //lint 26  (realloc semantics)
            p_function->used_globals_capacity = new_capacity;
        }
    }
    if (p_function->used_globals_count < p_function->used_globals_capacity)
    {
        p_function->used_globals[p_function->used_globals_count] = p_declarator; //lint 33
        p_function->used_globals_count++;
    }
}

struct expression* _Owner primary_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * primary-expression:
    * identifier
    * constant
    * string-literal
    * ( expression )
    * generic-selection
    */

    if (ctx->current == NULL)
    {
        unexpected_end_of_file(ctx);
        return NULL;
    }

    struct expression* _Owner p_expression_node = NULL;
    try
    {
        if (complete_is_cursor(ctx, ctx->current))
        {
            complete_print_scopes(ctx);
            throw; /* answered: leave the parser like an error */
        }

        if (ctx->current->type == TK_IDENTIFIER)
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);

            if (p_expression_node == NULL)
                throw;

            p_expression_node->first_token = ctx->current;
            p_expression_node->last_token = ctx->current;

            struct scope* p_scope = NULL;
            struct map_entry* p_entry = find_variables(ctx, ctx->current->lexeme, &p_scope);

            if (p_entry && p_entry->type == TAG_TYPE_ENUMERATOR)
            {
                assert(p_entry->data.p_enumerator != NULL);
                struct enumerator* p_enumerator = p_entry->data.p_enumerator;
                p_enumerator->used = true; //lint 33 assert line 3182
                p_expression_node->expression_type = EXPR_PRIMARY_ENUMERATOR;
                p_expression_node->object = object_dup(&p_enumerator->value); //lint 33 assert line 3182

                type_destroy(&p_expression_node->object.type);
                p_expression_node->object.type = type_make_enumerator(p_enumerator); //lint 35 assert line 3182

                rename_record(&ctx->options, ctx->current, p_enumerator->token); //lint 33 assert line 3182

                if (find_definition_is_cursor(ctx, ctx->current))
                {
                    find_definition_set(ctx, p_enumerator->token); //lint 33 assert line 3182
                    throw; /* found: leave the parser like an error */
                }
            }
            else if (p_entry &&
                (p_entry->type == TAG_TYPE_DECLARATOR || p_entry->type == TAG_TYPE_INIT_DECLARATOR))
            {
                struct declarator* p_declarator = NULL;
                struct init_declarator* p_init_declarator = NULL;
                if (p_entry->type == TAG_TYPE_INIT_DECLARATOR)
                {
                    assert(p_entry->data.p_init_declarator != NULL);
                    p_init_declarator = p_entry->data.p_init_declarator;
                    p_declarator = p_init_declarator->p_declarator; //lint 33 assert line 3206
                }
                else
                {
                    p_declarator = p_entry->data.p_declarator;
                }

                assert(p_declarator != NULL);

                rename_record(&ctx->options, ctx->current, p_declarator->name_opt); //lint 33 assert line 3215

                if (find_definition_is_cursor(ctx, ctx->current))
                {
                    find_definition_set_declarator(ctx, p_declarator); //lint 35 assert line 3215
                    throw; /* found: leave the parser like an error */
                }

                if (p_declarator->declaration_specifiers &&
                    p_declarator->declaration_specifiers->attributes_flags & STD_ATTRIBUTE_DEPRECATED) //lint 33 33 assert line 3215
                {
                    diagnostic(W_DEPRECATED, ctx, ctx->current, NULL, "'%s' is deprecated", ctx->current->lexeme);
                }

                if (type_is_deprecated(&p_declarator->object.type)) //lint 33 assert line 3215
                {
                    diagnostic(W_DEPRECATED, ctx, ctx->current, NULL, "'%s' is deprecated", ctx->current->lexeme);
                }

                assert(p_scope != NULL);
                if (ctx->p_current_function_scope_opt)
                {
                    bool b_type_is_function = type_is_function(&p_declarator->object.type); //lint 33 assert line 3215
                    bool declarator_is_from_enclosing_function = false;

                    if (p_scope->scope_level == 0)
                    {
                        /* it is from file scope */
                        declarator_is_from_enclosing_function = false;

                        if (!b_type_is_function)
                        {
                            record_used_global(ctx->p_current_function_opt, p_declarator);
                        }
                    }
                    else
                    {
                        declarator_is_from_enclosing_function = false;
                        while (p_scope)
                        {
                            if (ctx->p_current_function_scope_opt == p_scope)
                            {
                                /* it is from current function */
                                declarator_is_from_enclosing_function = false;
                                break;
                            }

                            if (p_scope->scope_level < ctx->p_current_function_scope_opt->scope_level)
                            {
                                declarator_is_from_enclosing_function = true;
                                break;
                            }
                            p_scope = p_scope->previous;
                        }

                        /* a static object of the enclosing function is used like a file scope one */
                        if (!b_type_is_function &&
                            declarator_is_from_enclosing_function &&
                            (p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC))
                        {
                            record_used_global(ctx->p_current_function_opt, p_declarator);
                        }
                    }

                    if (is_discarded &&
                        !b_type_is_function &&
                        declarator_is_from_enclosing_function)
                    {
                        if (type_is_vm(&p_declarator->object.type)) //lint 33 assert line 3215
                        {
                            diagnostic(C_ERROR_OUTER_SCOPE,
                                       ctx,
                                       p_expression_node->first_token,
                                NULL,
                                       "cannot use a variably modified type from the enclosing function");
                        }
                    }

                    if (!is_discarded &&
                        !b_type_is_function &&
                        declarator_is_from_enclosing_function &&
                        !(p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                        !(p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL)) //lint 33 33 33 33 assert line 3215
                    {
                        if (diagnostic(C_ERROR_OUTER_SCOPE,
                                       ctx,
                                       p_expression_node->first_token,
                                NULL,
                                       "local function cannot use '%s' from the enclosing function", ctx->current->lexeme))
                        {
                            if (p_declarator->name_opt) //lint 33 33 33 assert line 3215
                            {
                                const bool is_constant =
                                    type_is_constexpr(&p_declarator->object.type) ||
                                    (type_is_const(&p_declarator->object.type) &&
                                     !type_is_volatile_recursive(&p_declarator->object.type) &&
                                     object_has_all_members_constants(&p_declarator->object)); //lint 33 assert line 3215

                                diagnostic(W_LOCATION,
                                           ctx,
                                           p_declarator->name_opt,
                                    NULL,
                                           is_constant ?
                                           "declared here (use 'static' to share it with local functions)" :
                                           "declared here");
                            }
                        }
                    }
                }

                p_declarator->num_uses++; //lint 33 assert line 3215
                if (!type_is_arithmetic(&p_declarator->object.type) ||
                    (p_declarator->object.type.type_qualifier_flags & (TYPE_QUALIFIER_VOLATILE | TYPE_QUALIFIER__ATOMIC)) ||
                    !object_has_constant_value(&p_declarator->object))
                {
                    /* codegen cannot replace this use by the value */
                    p_declarator->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_ODR_USED;
                }
                if (ctx->unevaluated_operand_depth == 0)
                    p_declarator->num_evaluated_uses++; //lint 33 assert line 3215
                p_expression_node->declarator = p_declarator;
                p_expression_node->p_init_declarator = p_init_declarator;

                p_expression_node->expression_type = EXPR_PRIMARY_DECLARATOR;

                p_expression_node->object = object_make_reference(&p_declarator->object); //lint 33 assert line 3215
                type_destroy(&p_expression_node->object.type);
                p_expression_node->object.type = type_dup(&p_declarator->object.type); //lint 33 assert line 3215

            }
            else if (ctx->p_current_function_opt &&
                (strcmp(ctx->current->lexeme, "__func__") == 0 ||
                 strcmp(ctx->current->lexeme, "__FUNCTION__") == 0 ||
                 strcmp(ctx->current->lexeme, "__PRETTY_FUNCTION__") == 0))
            {
                const char* func_name = ctx->p_current_function_opt->name_opt ?
                    ctx->p_current_function_opt->name_opt->lexeme :
                "unnamed";

                p_expression_node->expression_type = EXPR_PRIMARY__FUNC__;
                p_expression_node->first_token = ctx->current;
                p_expression_node->last_token = ctx->current;

                p_expression_node->object.type = type_make_literal_string((int)strlen(func_name) + 1, TYPE_SPECIFIER_CHAR, TYPE_QUALIFIER_CONST);
            }
            else
            {
                diagnostic(C_ERROR_NOT_FOUND, ctx, p_expression_node->first_token, NULL, "identifier '%s' not declared", ctx->current->lexeme);
                throw;
            }
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
        else if (ctx->current->type == TK_STRING_LITERAL)
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;

            p_expression_node->expression_type = EXPR_PRIMARY_STRING_LITERAL;
            p_expression_node->first_token = ctx->current;
            p_expression_node->last_token = ctx->current;

            enum type_specifier_flags char_type_specifiers = TYPE_SPECIFIER_CHAR;

            bool is_bigger_than_char = false;
            bool is_wide = false;
            bool is_u8 = false;
            bool is_u32 = false;
            bool is_u16 = false;

            /*
            * C23 6.4.5: if any of the literals has an encoding prefix,
            * the concatenated result has that prefix
            */
            const struct token* prefix_token = ctx->current;
            for (const struct token* p = ctx->current; p; p = p->next)
            {
                if (!(p->flags & TK_FLAG_FINAL))
                    continue;
                if (p->type != TK_STRING_LITERAL)
                    break;
                if (p->lexeme[0] != '"')
                {
                    prefix_token = p;
                    break;
                }
            }

            if (prefix_token->lexeme[0] == 'L')
            {
                is_wide = true;
                is_bigger_than_char = true;
                char_type_specifiers =
                    object_type_to_type_specifier(ctx->options.platform.wchar_t_type);
            }
            else if (prefix_token->lexeme[0] == 'u' &&
                prefix_token->lexeme[1] == '8')
            {
                is_u8 = true;
                char_type_specifiers = TYPE_SPECIFIER_CHAR;
            }
            else if (prefix_token->lexeme[0] == 'u')
            {
                is_u16 = true;
                is_bigger_than_char = true;
                char_type_specifiers = (enum type_specifier_flags) (TYPE_SPECIFIER_UNSIGNED | object_type_to_type_specifier(ctx->options.platform.int16_type));
            }
            else if (prefix_token->lexeme[0] == 'U')
            {
                is_u32 = true;
                is_bigger_than_char = true;
                char_type_specifiers = (enum type_specifier_flags) (TYPE_SPECIFIER_UNSIGNED | object_type_to_type_specifier(ctx->options.platform.int32_type));
            }
            else
            {
                char_type_specifiers = TYPE_SPECIFIER_CHAR;
            }
            /*
            * string concatenation should have been done in a previous phase
            * but since we keep the source format here it was an alternative
            */

            while (ctx->current->type == TK_STRING_LITERAL)
            {
                if (ctx->current != prefix_token &&
                    ctx->current->lexeme[0] != '"' &&
                    prefix_token->lexeme[0] != '"')
                {
                    // check that prefixes match (e.g. don't mix L"" with u""), unprefixed is fine
                    const char* p1 = prefix_token->lexeme;
                    const char* p2 = ctx->current->lexeme;
                    
                    int len1 = 0;
                    int len2 = 0;
                    
                    while (p1[len1] != '"') len1++;
                    while (p2[len2] != '"') len2++;
                    if (len1 != len2 || strncmp(p1, p2, len1) != 0)
                    {
                        diagnostic(W_WARNING_LIT_STRING, ctx, ctx->current, NULL,
                                   "concatenation of string literals with different encoding prefixes");
                    }
                }

                const unsigned char* it = (unsigned char*)ctx->current->lexeme;

                // skip string literal prefix u8, L etc
                while (*it != '"')
                    it++;

                assert(*it == '"');
                it++; // skip "

                unsigned int value = 0;
                while (it && *it != '"')
                {
                    unsigned int c = 0;

                    if (is_bigger_than_char)
                    {
                        it = str_utf8_decode(it, &c);
                        if (it == NULL)
                        {
                            throw;
                        }
                    }
                    else
                    {
                        c = *it;
                        it++;
                    }

                    if (c == '\\')
                    {
                        it = escape_sequences_decode_opt(it, &value);
                        if (it == NULL)
                        {
                            diagnostic(C_INVALID_TOKEN, ctx, ctx->current, NULL, "invalid escape sequence");
                            throw;
                        }
                    }
                    else
                    {
                        value = c;
                    }

                    struct object* _Owner p_new = calloc(1, sizeof * p_new);
                    if (p_new == NULL) throw;
                    if (is_wide)
                    {
                        *p_new = object_make_wchar_t(&ctx->options.platform, value);
                    }
                    else if (is_u8)
                    {
                        // C11 u8 is sigend, C23 it is unsigned
                        *p_new = object_make_uint8(&ctx->options.platform, (uint8_t)value);
                    }
                    else if (is_u16)
                    {
                        *p_new = object_make_uint16(&ctx->options.platform, (uint16_t)value);
                    }
                    else if (is_u32)
                    {
                        *p_new = object_make_uint32(&ctx->options.platform, (uint32_t)value);
                    }
                    else
                    {
                        // u8"" also are char not (char8_t)
                        *p_new = object_make_char(&ctx->options.platform, value);
                    }
                    p_new->my_index_on_array = p_expression_node->object.members.count;
                    object_list_push(&p_expression_node->object.members, p_new);
                }

                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }
            }

            /*
            * Appending the last \0
            */
            struct object* _Owner p_new = calloc(1, sizeof * p_new);
            if (p_new == NULL)
            {
                throw;
            }

            if (is_wide)
            {
                *p_new = object_make_wchar_t(&ctx->options.platform, 0);
            }
            else if (is_u8)
            {
                // C11 u8 is sigend, C23 it is unsigned
                *p_new = object_make_uint8(&ctx->options.platform, (uint8_t)0);
            }
            else if (is_u16)
            {
                *p_new = object_make_uint16(&ctx->options.platform, 0);
            }
            else if (is_u32)
            {
                *p_new = object_make_uint32(&ctx->options.platform, 0);
            }
            else
            {
                // u8"" also are char not (char8_t)
                *p_new = object_make_char(&ctx->options.platform, 0);
            }

            p_new->my_index_on_array = p_expression_node->object.members.count;
            object_list_push(&p_expression_node->object.members, p_new);

            enum type_qualifier_flags lit_flags = ctx->options.const_literal ? TYPE_QUALIFIER_CONST : TYPE_QUALIFIER_NONE;
            p_expression_node->object.type = type_make_literal_string((int)p_expression_node->object.members.count, char_type_specifiers, lit_flags);
        }
        else if (ctx->current->type == TK_CHAR_CONSTANT)
        {
            p_expression_node = character_constant_expression(ctx);
        }

        else if (ctx->current->type == TK_KEYWORD_TRUE ||
            ctx->current->type == TK_KEYWORD_FALSE)
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;

            p_expression_node->expression_type = EXPR_PRIMARY_PREDEFINED_CONSTANT;
            p_expression_node->first_token = ctx->current;
            p_expression_node->last_token = ctx->current;

            p_expression_node->object = object_make_bool(&ctx->options.platform, ctx->current->type == TK_KEYWORD_TRUE);

            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_BOOL;
            p_expression_node->object.type.type_qualifier_flags = TYPE_QUALIFIER_NONE;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
        else if (ctx->current->type == TK_KEYWORD_NULLPTR)
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;

            p_expression_node->expression_type = EXPR_PRIMARY_PREDEFINED_CONSTANT;
            p_expression_node->first_token = ctx->current;
            p_expression_node->last_token = ctx->current;

            p_expression_node->object = object_make_nullptr(&ctx->options.platform);

            /* TODO nullptr type */
            p_expression_node->object.type.type_specifier_flags = TYPE_SPECIFIER_NULLPTR_T;
            p_expression_node->object.type.type_qualifier_flags = TYPE_QUALIFIER_NONE;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
        else if (is_integer_or_floating_constant(ctx->current->type))
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;

            p_expression_node->first_token = ctx->current;
            p_expression_node->last_token = ctx->current;
            p_expression_node->expression_type = EXPR_PRIMARY_NUMBER;

            convert_to_number(ctx, p_expression_node, &ctx->options.platform);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
        else if (ctx->current->type == TK_KEYWORD__GENERIC)
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;
            p_expression_node->first_token = ctx->current;

            p_expression_node->expression_type = EXPR_PRIMARY_GENERIC;

            p_expression_node->generic_selection = generic_selection(ctx, is_discarded);
            if (p_expression_node->generic_selection == NULL)
                throw;

            p_expression_node->last_token = p_expression_node->generic_selection->last_token;

            if (p_expression_node->generic_selection->p_view_selected_expression)
            {
    
                p_expression_node->object = object_dup(&p_expression_node->generic_selection->p_view_selected_expression->object);
            }
            else
            {
                {
                    struct type controlling = { 0 };
                    if (p_expression_node->generic_selection->expression)
                        controlling = type_lvalue_conversion(&p_expression_node->generic_selection->expression->object.type, &ctx->options.platform);
                    else if (p_expression_node->generic_selection->type_name)
                        controlling = type_dup(&p_expression_node->generic_selection->type_name->type);
                    struct osstream ss = { 0 };
                    print_type_no_names(&ss, &controlling, &ctx->options.platform);
                    diagnostic(C_ERROR_NO_MATCH_FOR_GENERIC, ctx, ctx->current, NULL, "no match for type '%s' in generic selection", ss.c_str ? ss.c_str : "");
                    ss_close(&ss);
                    type_destroy(&controlling);
                }
            }
        }
        else if (ctx->current->type == '(')
        {
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL) throw;

            p_expression_node->expression_type = EXPR_PRIMARY_PARENTHESIS;
            p_expression_node->first_token = ctx->current;
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '{')
            {
                /*
                * GCC statement expression extension
                * https://gcc.gnu.org/onlinedocs/gcc-12.2.0/gcc/Statement-Exprs.html#Statement-Exprs
                *
                * See
                * https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3643.htm
                */

                p_expression_node->expression_type = EXPR_PRIMARY_STATEMENT_EXPRESSION;

                bool e = is_diagnostic_enabled(&ctx->options, W_EXPRESSION_RESULT_NOT_USED);
                options_set_warning(&ctx->options, W_EXPRESSION_RESULT_NOT_USED, false);
                p_expression_node->compound_statement = compound_statement(ctx, false);
                options_set_warning(&ctx->options, W_EXPRESSION_RESULT_NOT_USED, e);

                if (p_expression_node->compound_statement == NULL)
                {
                    throw;
                }

                /*
                * The last thing in the compound statement should be an expression followed
                * by a semicolon; the value of this subexpression serves as the value of
                * the entire construct. (If you use some other kind of statement last within
                * the braces, the construct has type void, and thus effectively no value.)
                */
                struct expression* p_last_expression = NULL;
                struct block_item* p = p_expression_node->compound_statement->block_item_list.head;
                while (p)
                {
                    if (p->next == NULL &&
                        p->unlabeled_statement &&
                        p->unlabeled_statement->expression_statement &&
                        p->unlabeled_statement->expression_statement->expression_opt)
                    {
                        p_last_expression = p->unlabeled_statement->expression_statement->expression_opt;
                    }
                    p = p->next;
                }

                if (p_last_expression)
                {
                                p_expression_node->object = object_dup(&p_last_expression->object);
                }
                else
                {
                    p_expression_node->object.type = make_void_type();
                }
            }
            else
            {
                p_expression_node->right = expression(ctx, is_discarded);
                if (p_expression_node->right == NULL)
                    throw;

                        p_expression_node->object = object_dup(&p_expression_node->right->object);
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_expression_node->last_token = ctx->current;
            if (parser_match_tk(ctx, ')') != 0)
                throw;
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "expected an expression, got '%s'", get_diagnostic_token_text(ctx->current));
            throw;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    assert(p_expression_node == NULL || (p_expression_node->first_token && p_expression_node->last_token));

    return p_expression_node;
}

void argument_expression_delete(_Dtor struct argument_expression* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->expression);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 3772
    }
}

struct argument_expression_list argument_expression_list(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * argument-expression-list:
    * assignment-expression
    * argument-expression-ctx , assignment-expression
    */

    struct argument_expression_list list = { 0 };
    struct argument_expression* _Owner p_argument_expression = NULL;

    try
    {
        p_argument_expression = calloc(1, sizeof(struct argument_expression));
        if (p_argument_expression == NULL)
            throw;

        struct expression* _Owner p_assignment_expression = checked_expression(ctx, is_discarded);
        if (p_assignment_expression == NULL)
        {
            argument_expression_delete(p_argument_expression);
            throw;
        }

        p_argument_expression->expression = p_assignment_expression;
        argument_expression_list_push(&list, p_argument_expression);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }
        
        const struct token* p_first_arg_token = p_assignment_expression->first_token;

        while (ctx->current->type == ',')
        {
            check_expr_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (p_first_arg_token != NULL && format_active_for(ctx, ctx->current))
            {
                format_align_to_column_if_already_wrapped(ctx->current, p_first_arg_token->col);
            }

            struct argument_expression* _Owner p_argument_expression_2 = calloc(1, sizeof * p_argument_expression_2);
            if (p_argument_expression_2 == NULL)
                throw;
            struct expression* _Owner p_assignment_expression_2 = checked_expression(ctx, is_discarded);
            if (p_assignment_expression_2 == NULL)
            {
                argument_expression_delete(p_argument_expression_2);
                throw;
            }
            p_argument_expression_2->expression = p_assignment_expression_2;

            argument_expression_list_push(&list, p_argument_expression_2);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
    }
    catch
    {
    }
    return list;
}

bool first_of_postfix_expression(const struct parser_ctx* ctx)
{
    /* ( type-name ) confusable with (expression) primary — need to distinguish */
    if (first_of_type_name_ahead(ctx))
        return true; // I don't think it's necessary because primary also works for postfix
    return is_first_of_primary_expression(ctx);
}

static void fix_member_type(struct type* p_type, const struct type* struct_type)
{
    if (struct_type->type_qualifier_flags & TYPE_QUALIFIER_CONST)
    {
        /*
        * struct X { int i; };
        * const struct X x;
        * x.i ;//x.i is const
        */
        p_type->type_qualifier_flags |= TYPE_QUALIFIER_CONST;
    }

    /*
    * struct X { int i; };
    * const struct X x;
    * x.i ;//x.i is also local, or parameter etc.
    */
    p_type->storage_class_specifier_flags |= struct_type->storage_class_specifier_flags;

    if (struct_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_VIEW)
    {
        /*
        * struct X { _Owner int i; };
        * _View struct X x;
        * x.i ;//is is not _Owner
        */
        p_type->type_qualifier_flags &= ~TYPE_QUALIFIER_CAKE_OWNER;
    }
}

static void fix_arrow_member_type(struct type* p_type, const struct type* left)
{
    struct type t = type_remove_pointer(left);

    if (t.type_qualifier_flags & TYPE_QUALIFIER_CONST)
    {
        /*
        * const struct X * p;
        */

        p_type->type_qualifier_flags |= TYPE_QUALIFIER_CONST;
    }


    if (t.type_qualifier_flags & TYPE_QUALIFIER_CAKE_VIEW)
    {
        /*
        * _View struct X * p;
        */
        p_type->type_qualifier_flags &= ~TYPE_QUALIFIER_CAKE_OWNER;
    }

    type_destroy(&t);
}

/* pointer arithmetic (+, -, [], ++, --, +=, -=) needs a pointer to a complete object type; void* is accepted as an extension */
static void check_pointer_arithmetic_operand(struct parser_ctx* ctx, const struct type* p_type, const struct token* p_token)
{
    if (type_is_pointer(p_type))
    {
        struct type pointed = type_remove_pointer(p_type);
        struct osstream ss = { 0 };
        if (type_is_incomplete(&pointed) || type_is_array_of_unknown_size(&pointed))
        {
            print_type_no_names(&ss, &pointed, &ctx->options.platform);
            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_token, NULL, "arithmetic on a pointer to incomplete type '%s'", empty_if_null(ss.c_str));
        }
        else if (type_is_abstract_struct(&pointed, &ss, &ctx->options.platform))
        {
            diagnostic(C_ERROR_ABSTRACT_STRUCT_OBJECT, ctx, p_token, NULL, "'%s' is abstract, pointer arithmetic is not allowed", empty_if_null(ss.c_str));
        }
        ss_close(&ss);
        type_destroy(&pointed);
    }
}

struct expression* _Owner postfix_expression_tail(struct parser_ctx* ctx, struct expression* _Owner p_expression_node_param, bool is_discarded)
{

    /*
    * argument cannot be null, but here p_expression_node can be null
    */
    struct expression* _Owner p_expression_node = p_expression_node_param;

    try
    {
        while (ctx->current != NULL)
        {
            if (ctx->current->type == '[')
            {
                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;
                p_expression_node_new->first_token = p_expression_node->first_token;
                p_expression_node_new->expression_type = EXPR_POSTFIX_ARRAY;
                /* result of the subscript operator [] */

                const struct token* const p_bracket_token = ctx->current;

                parser_match(ctx);
                if (ctx->current == NULL)
                {

                    unexpected_end_of_file(ctx);

                    expression_delete(p_expression_node_new);
                    throw;
                }

                /* contains the expression inside [ ] */
                p_expression_node_new->right = expression(ctx, is_discarded);
                if (p_expression_node_new->right == NULL)
                {
                    expression_delete(p_expression_node_new);
                    throw;
                }

                if (!type_is_pointer_or_array(&p_expression_node->object.type) &&
                    type_is_pointer_or_array(&p_expression_node_new->right->object.type))
                {
                    /*
                       E1[E2] is *((E1)+(E2)) (6.5.3.2), so the pointer can be
                       the one inside the brackets: 1[p] is kept as p[1]
                    */
                    struct expression* _Owner p_inside = p_expression_node_new->right;
                    p_expression_node_new->right = p_expression_node;
                    p_expression_node = p_inside;
                }

                if (!type_is_pointer_or_array(&p_expression_node->object.type))
                {
                    diagnostic(C_ERROR_SUBSCRIPTED_VALUE_IS_NEITHER_ARRAY_NOR_POINTER,
                               ctx,
                               p_bracket_token, NULL,
                               "subscripted value is neither array nor pointer");
                }

                if (type_is_pointer(&p_expression_node->object.type))
                {
                    check_pointer_arithmetic_operand(ctx, &p_expression_node->object.type, p_bracket_token);
                    p_expression_node_new->object.type = type_remove_pointer(&p_expression_node->object.type);
                }
                else if (type_is_array(&p_expression_node->object.type))
                {
                    p_expression_node_new->object.type = get_array_item_type(&p_expression_node->object.type);
                }

                if (!type_is_integer(&p_expression_node_new->right->object.type))
                {
                    diagnostic(C_ERROR_SUBSCRIPT_IS_NOT_AN_INTEGER,
                               ctx,
                               p_expression_node_new->right->first_token,
                        NULL,
                               "array subscript is not an integer");

                }

                if (object_has_constant_value(&p_expression_node_new->right->object))
                {
                    unsigned long long index =
                        object_to_unsigned_long_long(&p_expression_node_new->right->object);
                    if (type_is_array(&p_expression_node->object.type))
                    {
                        if (p_expression_node->object.type.array_num_elements > 0)
                        {
                            if (type_is_signed_integer(&p_expression_node_new->right->object.type) &&
                                object_to_signed_long_long(&p_expression_node_new->right->object) < 0)
                            {
                                diagnostic(W_OUT_OF_BOUNDS,
                                           ctx,
                                           ctx->current, NULL,
                                           "array index %lld is negative", object_to_signed_long_long(&p_expression_node_new->right->object));
                            }
                            else if (index >= (unsigned long long)p_expression_node->object.type.array_num_elements)
                            {
                                diagnostic(W_OUT_OF_BOUNDS,
                                           ctx,
                                           ctx->current, NULL,
                                           "array index %llu is past the end of the array (size %zu)", index, p_expression_node->object.type.array_num_elements);
                            }

                            /* an element that was not set has the array's state (made on demand) */
                            int errnoarg = 0;
                            struct object* it = object_array_get_or_add(&p_expression_node->object, (size_t)index, &errnoarg, &ctx->options.platform);

                            if (it != NULL)
                                {
                                    /* the value is built without a type; keep the one already computed */
                                    struct type t = { 0 };
                                    type_swap(&t, &p_expression_node_new->object.type);
                                    object_destroy(&p_expression_node_new->object);
                                    p_expression_node_new->object = object_make_reference(it);
                                    type_swap(&p_expression_node_new->object.type, &t);
                                    type_destroy(&t);
                                }
                        }
                    }
                }
                if (parser_match_tk(ctx, ']') != 0)
                {
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                
                p_expression_node_new->last_token = previous_parser_token(ctx->current);
                p_expression_node_new->left = p_expression_node;
                p_expression_node = p_expression_node_new;
            }
            else if (ctx->current->type == '(')
            {
                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;
                p_expression_node_new->first_token = p_expression_node->first_token;
                p_expression_node_new->expression_type = EXPR_POSTFIX_FUNCTION_CALL;

                check_no_space_before_paren_call_style(ctx, ctx->current);

                if (!type_is_function_or_function_pointer(&p_expression_node->object.type))
                {
                    diagnostic(C_ERROR_CALLED_OBJECT_IS_NOT_FUNCTION_OR_FUNCTION_POINTER,
                               ctx,
                               ctx->current,
                        NULL,
                               "called object is not a function or function pointer");
                }

                p_expression_node_new->object.type = get_function_return_type(&p_expression_node->object.type);
                /* also when called through a function pointer, whose declarator does not mark the return type */
                p_expression_node_new->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_FUNCTION_RETURN;

                parser_match(ctx);
                if (ctx->current == NULL)
                {

                    unexpected_end_of_file(ctx);

                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                if (ctx->current->type != ')')
                {
                    p_expression_node_new->argument_expression_list = argument_expression_list(ctx, is_discarded);
                }
                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                compare_function_arguments(ctx, &p_expression_node->object.type, &p_expression_node_new->argument_expression_list);

                if (p_expression_node->object.type.name_opt &&
                    p_expression_node_new->argument_expression_list.head)
                {
                    /* type-generic atomic builtins return the type pointed by the first argument */
                    static const char* const atomic_value_builtins[] = {
                        "__c11_atomic_load", "__c11_atomic_exchange",
                        "__c11_atomic_fetch_add", "__c11_atomic_fetch_sub", "__c11_atomic_fetch_and",
                        "__c11_atomic_fetch_or", "__c11_atomic_fetch_xor", "__c11_atomic_fetch_nand",
                        "__c11_atomic_fetch_max", "__c11_atomic_fetch_min",
                        "__atomic_load_n", "__atomic_exchange_n",
                        "__atomic_fetch_add", "__atomic_fetch_sub", "__atomic_fetch_and",
                        "__atomic_fetch_or", "__atomic_fetch_xor", "__atomic_fetch_nand",
                        "__atomic_fetch_max", "__atomic_fetch_min",
                        "__atomic_add_fetch", "__atomic_sub_fetch", "__atomic_and_fetch",
                        "__atomic_or_fetch", "__atomic_xor_fetch", "__atomic_nand_fetch",
                        "__atomic_max_fetch", "__atomic_min_fetch",
                    };

                    const struct type* p_first_argument_type =
                        &p_expression_node_new->argument_expression_list.head->expression->object.type;

                    for (int i = 0; i < (int)(sizeof atomic_value_builtins / sizeof atomic_value_builtins[0]); i++)
                    {
                        if (strcmp(p_expression_node->object.type.name_opt, atomic_value_builtins[i]) == 0 &&
                            type_is_pointer(p_first_argument_type))
                        {
                            struct type pointee = type_remove_pointer(p_first_argument_type);
                            type_destroy(&p_expression_node_new->object.type);
                            p_expression_node_new->object.type = type_lvalue_conversion(&pointee, &ctx->options.platform);
                            type_destroy(&pointee);
                            break;
                        }
                    }
                }

                
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                make_object(&p_expression_node_new->object.type, &p_expression_node_new->object, MAKE_STATE_UNITIALIZED, &ctx->options.platform);
                p_expression_node_new->last_token = previous_parser_token(ctx->current);
                p_expression_node_new->left = p_expression_node;
                p_expression_node = p_expression_node_new;
            }
            else if (ctx->current->type == '.')
            {
                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;
                p_expression_node->last_token = ctx->current;
                /*
                    Inherit the left operand's first token (matching EXPR_POSTFIX_ARROW
                    just below), not the '.' token itself -- otherwise
                    flow_expression_to_string() renders only the tail of the
                    expression starting at the dot (e.g. ".head->p_declarator"
                    instead of "list.head->p_declarator"), since it walks the
                    node's own [first_token, last_token] range verbatim.
                */
                p_expression_node_new->first_token = p_expression_node->first_token;
                p_expression_node_new->expression_type = EXPR_POSTFIX_DOT;
                p_expression_node_new->left = p_expression_node;
                p_expression_node = NULL; /* MOVED */

                p_expression_node_new->declarator = p_expression_node_new->left->declarator;

                parser_match(ctx);
                if (ctx->current == NULL)
                {

                    unexpected_end_of_file(ctx);

                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                if (p_expression_node_new->left->object.type.type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION)
                {
                    assert(p_expression_node_new->left->object.type.struct_or_union_specifier != NULL);

                    struct struct_or_union_specifier* p_complete =
                        find_struct_or_union_specifier(ctx, p_expression_node_new->left->object.type.struct_or_union_specifier->tag_name); //lint 33 assert line 4196

                    if (p_complete)
                        p_complete = get_complete_struct_or_union_specifier(p_complete);

                    if (p_complete && complete_is_cursor(ctx, ctx->current))
                    {
                        complete_print_members(ctx, p_complete);
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw; /* answered: leave the parser like an error */
                    }

                    /* abstract struct: the members are the common ones, looked up in the first listed struct */
                    int short_struct_common_count = -1;
                    if (p_complete && struct_or_union_specifier_is_short(p_complete))
                    {
                        short_struct_common_count = short_struct_common_member_count(p_complete, &ctx->options.platform);
                        p_complete = get_short_struct_first_struct(p_complete);
                    }

                    if (p_complete)
                    {
                        assert(ctx->current != NULL);

                        int member_index = 0;
                        struct member_declarator* p_member_declarator =
                            find_member_declarator(&p_complete->member_declaration_list, ctx->current->lexeme, &member_index);

                        if (short_struct_common_count >= 0 && member_index >= short_struct_common_count)
                        {
                            /* not a common member */
                            p_member_declarator = NULL;
                        }

                        if (p_member_declarator)
                        {
                            if (p_member_declarator->declarator)
                            {
                                rename_record(&ctx->options, ctx->current, p_member_declarator->declarator->name_opt);
                            }

                            if (p_member_declarator->declarator && find_definition_is_cursor(ctx, ctx->current))
                            {
                                find_definition_set(ctx, p_member_declarator->declarator->name_opt);
                                expression_delete(p_expression_node_new);
                                p_expression_node_new = NULL;
                                throw; /* found: leave the parser like an error */
                            }

                            p_expression_node_new->member_index = member_index;

                            if (p_member_declarator->declarator)
                            {
                                p_expression_node_new->object.type = make_type_using_declarator(ctx, p_member_declarator->declarator);
                                /*
                                * Propagate bitfield info from the declarator's type so
                                * that subsequent checks (&, sizeof, offsetof) can see it.
                                */
                                if (type_is_bitfield(&p_member_declarator->declarator->object.type))
                                {
                                    p_expression_node_new->object.type.array_num_elements =
                                        p_member_declarator->declarator->object.type.array_num_elements;
                                    p_expression_node_new->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_BITFIELD;
                                }
                            }
                            else
                            {
                                /*
                                * struct X {
                                * int : 1;
                                * };
                                */
                            }

                            if (p_member_declarator->declarator != NULL)
                            {
                                fix_member_type(&p_expression_node_new->object.type,
                                                &p_expression_node_new->left->object.type);
                            }

                            struct object* object = find_object_declarator_by_index(&p_expression_node_new->left->object, &p_complete->member_declaration_list, member_index);

                            if (object)
                            {
                                {
                                    /* the value is built without a type; keep the one already computed */
                                    struct type t = { 0 };
                                    type_swap(&t, &p_expression_node_new->object.type);
                                    object_destroy(&p_expression_node_new->object);
                                    p_expression_node_new->object = object_make_reference(object);
                                    type_swap(&p_expression_node_new->object.type, &t);
                                    type_destroy(&t);
                                }
                            }
                            else
                            {
                                /* not fixed yet */
                                /* _Assert(false); */
                            }
                        }
                        else
                        {
                            {
                                struct osstream ss = { 0 };
                                print_type_no_names(&ss, &p_expression_node_new->left->object.type, &ctx->options.platform);
                                if (ctx->current->type != TK_IDENTIFIER)
                                    diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND, ctx, ctx->current, NULL, "expected a member name, got '%s'", ctx->current->lexeme);
                                else
                                    diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND, ctx, ctx->current, NULL, "member '%s' not found in '%s'", ctx->current->lexeme, ss.c_str ? ss.c_str : "");
                                ss_close(&ss);
                            }
                        }
                    }
                    else
                    {
                        diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND,
                                   ctx,
                                   ctx->current, NULL,
                                   "incomplete struct type '%s'",
                                   p_expression_node_new->left->object.type.struct_or_union_specifier->tag_name); //lint 33 assert line 4196
                        /* print_scope(&ctx->scopes); */
                    }

                    if (ctx->current == NULL)
                    {
                        unexpected_end_of_file(ctx);
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw;
                    }

                    p_expression_node_new->last_token = ctx->current;

                    if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                    {
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw;
                    }
                }
                else
                {
                    /* -complete after 'p.' where p points to a struct: its members, and '->' to fix the operator */
                    if (complete_is_cursor(ctx, ctx->current) && type_is_pointer(&p_expression_node_new->left->object.type))
                    {
                        struct type pointed = type_remove_pointer(&p_expression_node_new->left->object.type);
                        struct struct_or_union_specifier* p_complete =
                            type_is_struct_or_union(&pointed) && pointed.struct_or_union_specifier ?
                            get_complete_struct_or_union_specifier(pointed.struct_or_union_specifier) : NULL;
                        if (p_complete)
                        {
                            ctx_print(ctx, "->\toperator\t\n");
                            complete_print_members(ctx, p_complete);
                        }
                        type_destroy(&pointed);
                        if (p_complete)
                        {
                            expression_delete(p_expression_node_new);
                            p_expression_node_new = NULL;
                            throw; /* answered: leave the parser like an error */
                        }
                    }

                    {
                        struct osstream ss = { 0 };
                        const struct type* p_left_type = &p_expression_node_new->left->object.type;
                        print_type_no_names(&ss, p_left_type, &ctx->options.platform);
                        bool pointer_to_struct = false;
                        if (type_is_pointer(p_left_type))
                        {
                            struct type pointed = type_remove_pointer(p_left_type);
                            pointer_to_struct = type_is_struct_or_union(&pointed);
                            type_destroy(&pointed);
                        }
                        if (pointer_to_struct)
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, ctx->current, NULL, "'%s' is a pointer; use '->' instead of '.' to access member '%s'", ss.c_str ? ss.c_str : "", ctx->current->lexeme);
                        else
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, ctx->current, NULL, "member reference requires a structure or union, but the type is '%s'", ss.c_str ? ss.c_str : "");
                        ss_close(&ss);
                    }

                    if (ctx->current != NULL)
                        p_expression_node_new->last_token = ctx->current;

                    if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                    {
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw;
                    }
                }
                /* TODO: point to the name? */
                p_expression_node = p_expression_node_new;
            }
            else if (ctx->current->type == '->')
            {
                /*
                * p_expression_node_new
                * (left)   /  \  (right)
                * /    \
                * p_expression_node      NULL
                */

                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;

                p_expression_node_new->first_token = p_expression_node->first_token;
                p_expression_node_new->last_token = ctx->current;
                p_expression_node_new->expression_type = EXPR_POSTFIX_ARROW;

                /* result of a member access via -> operator is an lvalue */

                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                if (type_is_pointer_or_array(&p_expression_node->object.type))
                {
                    struct type item_type = { 0 };
                    if (type_is_array(&p_expression_node->object.type))
                    {
                        diagnostic(W_ARRAY_INDIRECTION, ctx, ctx->current, NULL, "using indirection '->' in array");
                        item_type = get_array_item_type(&p_expression_node->object.type);
                    }
                    else
                    {
                        item_type = type_remove_pointer(&p_expression_node->object.type);
                    }

                    if (type_is_struct_or_union(&item_type))
                    {
                        struct struct_or_union_specifier* p_complete =
                            p_expression_node->object.type.next && 
                            p_expression_node->object.type.next->struct_or_union_specifier ?
                            get_complete_struct_or_union_specifier(p_expression_node->object.type.next->struct_or_union_specifier): NULL;

                        if (p_complete && complete_is_cursor(ctx, ctx->current))
                        {
                            complete_print_members(ctx, p_complete);
                            type_destroy(&item_type);
                            expression_delete(p_expression_node_new);
                            p_expression_node_new = NULL;
                            throw; /* answered: leave the parser like an error */
                        }

                        /* abstract struct: the members are the common ones, looked up in the first listed struct */
                        int short_struct_common_count = -1;
                        if (p_expression_node->object.type.next &&
                            p_expression_node->object.type.next->struct_or_union_specifier)
                        {
                            const struct struct_or_union_specifier* p_definition =
                                get_struct_or_union_definition(p_expression_node->object.type.next->struct_or_union_specifier);
                            if (p_definition && struct_or_union_specifier_is_short(p_definition))
                            {
                                short_struct_common_count = short_struct_common_member_count(p_definition, &ctx->options.platform);
                                p_complete = get_short_struct_first_struct(p_definition);
                            }
                        }

                        if (p_complete)
                        {
                            int member_index = 0;
                            struct member_declarator* p_member_declarator =
                                find_member_declarator(&p_complete->member_declaration_list, ctx->current->lexeme, &member_index);

                            if (short_struct_common_count >= 0 && member_index >= short_struct_common_count)
                            {
                                /* not a common member */
                                p_member_declarator = NULL;
                            }

                            if (p_member_declarator)
                            {
                                if (p_member_declarator->declarator)
                                {
                                    rename_record(&ctx->options, ctx->current, p_member_declarator->declarator->name_opt);
                                }

                                if (p_member_declarator->declarator && find_definition_is_cursor(ctx, ctx->current))
                                {
                                    find_definition_set(ctx, p_member_declarator->declarator->name_opt);
                                    type_destroy(&item_type);
                                    expression_delete(p_expression_node_new);
                                    p_expression_node_new = NULL;
                                    throw; /* found: leave the parser like an error */
                                }

                                if (p_member_declarator->declarator)
                                {
                                    p_expression_node_new->member_index = member_index;
                                    p_expression_node_new->object.type = make_type_using_declarator(ctx, p_member_declarator->declarator);
                                    fix_arrow_member_type(&p_expression_node_new->object.type, &p_expression_node->object.type);
                                    /*
                                    * Propagate bitfield info so & / sizeof / offsetof
                                    * checks can see it on the expression type.
                                    */
                                    if (type_is_bitfield(&p_member_declarator->declarator->object.type))
                                    {
                                        p_expression_node_new->object.type.array_num_elements =
                                            p_member_declarator->declarator->object.type.array_num_elements;
                                        p_expression_node_new->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_BITFIELD;
                                    }

                                    /*
                                    * Propagate the object for the selected member, mirroring
                                    * what EXPR_POSTFIX_DOT does for direct struct access.
                                    */
                                    struct object* object =
                                        find_object_declarator_by_index(
                                            &p_expression_node->object,
                                            &p_complete->member_declaration_list,
                                            member_index);
                                    if (object)
                                    {
                                        {
                                            /* the value is built without a type; keep the one already computed */
                                            struct type t = { 0 };
                                            type_swap(&t, &p_expression_node_new->object.type);
                                            object_destroy(&p_expression_node_new->object);
                                            p_expression_node_new->object = object_make_reference(object);
                                            type_swap(&p_expression_node_new->object.type, &t);
                                            type_destroy(&t);
                                        }
                                    }
                                }
                                else
                                {
                                    assert(false); // TODO
                                }
                            }
                            else
                            {
                                {
                                    struct osstream ss = { 0 };
                                    print_type_no_names(&ss, &item_type, &ctx->options.platform);
                                    if (ctx->current->type != TK_IDENTIFIER)
                                        diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND, ctx, ctx->current, NULL, "expected a member name, got '%s'", ctx->current->lexeme);
                                    else
                                        diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND, ctx, ctx->current, NULL, "member '%s' not found in '%s'", ctx->current->lexeme, ss.c_str ? ss.c_str : "");
                                    ss_close(&ss);
                                }
                            }
                        }
                        else
                        {
                            struct osstream ss = { 0 };
                            print_type_no_names(&ss, &item_type, &ctx->options.platform);
                            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, ctx->current, NULL, "member '%s' accessed through a pointer to incomplete type '%s'", ctx->current->lexeme, ss.c_str ? ss.c_str : "");
                            ss_close(&ss);
                        }
  
                        if (ctx->current != NULL)
                            p_expression_node_new->last_token = ctx->current;

                        if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                        {
                            type_destroy(&item_type);
                            expression_delete(p_expression_node_new);
                            p_expression_node_new = NULL;
                            throw;
                        }
                    }
                    else
                    {
                        {
                            struct osstream ss = { 0 };
                            print_type_no_names(&ss, &item_type, &ctx->options.platform);
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, ctx->current, NULL, "member reference requires a pointer to a structure or union, but the pointed type is '%s'", ss.c_str ? ss.c_str : "");
                            ss_close(&ss);
                        }

                        if (ctx->current != NULL)
                            p_expression_node_new->last_token = ctx->current;

                        if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                        {
                            type_destroy(&item_type);
                            expression_delete(p_expression_node_new);
                            p_expression_node_new = NULL;
                            throw;
                        }
                    }
                    type_destroy(&item_type);
                }
                else
                {
                    /* -complete after 'x->' where x is a struct: its members, and '.' to fix the operator */
                    if (type_is_struct_or_union(&p_expression_node->object.type) && complete_is_cursor(ctx, ctx->current))
                    {
                        struct struct_or_union_specifier* p_complete =
                            p_expression_node->object.type.struct_or_union_specifier ?
                            get_complete_struct_or_union_specifier(p_expression_node->object.type.struct_or_union_specifier) : NULL;
                        if (p_complete)
                        {
                            ctx_print(ctx, ".\toperator\t\n");
                            complete_print_members(ctx, p_complete);
                        }
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw; /* answered: leave the parser like an error */
                    }

                    {
                        struct osstream ss = { 0 };
                        print_type_no_names(&ss, &p_expression_node->object.type, &ctx->options.platform);
                        if (type_is_struct_or_union(&p_expression_node->object.type))
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, ctx->current, NULL, "'%s' is not a pointer; use '.' instead of '->' to access member '%s'", ss.c_str ? ss.c_str : "", ctx->current->lexeme);
                        else
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, ctx->current, NULL, "member reference requires a pointer to a structure or union, but the type is '%s'", ss.c_str ? ss.c_str : "");
                        ss_close(&ss);
                    }

                    if (ctx->current != NULL)
                        p_expression_node_new->last_token = ctx->current;

                    if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                    {
                        expression_delete(p_expression_node_new);
                        p_expression_node_new = NULL;
                        throw;
                    }
                }

                p_expression_node_new->left = p_expression_node;
                p_expression_node = p_expression_node_new;
            }
            else if (ctx->current->type == '++')
            {
                p_expression_node->last_token = ctx->current;
                check_pointer_arithmetic_operand(ctx, &p_expression_node->object.type, ctx->current);

                if (!expression_is_lvalue(p_expression_node))
                {
                    diagnostic(C_ERROR_OPERATOR_NEEDS_LVALUE,
                               ctx,
                               p_expression_node->first_token, NULL,
                               "lvalue required as increment operand");
                }

                check_const_reachable_write(ctx, p_expression_node);
                if (type_is_const_recursive(&p_expression_node->object.type))
                {
                    /*
                        C11 6.5.2.4p1: the operand of postfix ++ shall be a
                        modifiable lvalue. Only the assignment operators used to
                        check this, so `const int ci; ci++;` was accepted.
                    */
                    struct osstream ss_name = { 0 };
                    flow_expression_to_string(p_expression_node, &ss_name);
                    /* last_token already includes the postfix operator: name the operand alone */
                    if (ss_name.c_str && ss_name.size >= 2 && strcmp(ss_name.c_str + ss_name.size - 2, "++") == 0)
                    {
                        ss_name.size -= 2;
                        ss_name.c_str[ss_name.size] = '\0';
                    }
                    diagnostic(C_ERROR_ASSIGNMENT_OF_READ_ONLY_OBJECT,
                               ctx,
                               p_expression_node->first_token, NULL,
                               "increment of read-only object '%s'", ss_name.c_str ? ss_name.c_str : "");
                    ss_close(&ss_name);
                }

                mark_pointee_written(p_expression_node, false);

                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;

                p_expression_node->last_token = ctx->current;
                p_expression_node_new->first_token = ctx->current;
                p_expression_node_new->last_token = ctx->current;
                p_expression_node_new->expression_type = EXPR_POSTFIX_INCREMENT;

                p_expression_node_new->object = object_dup(&p_expression_node->object);
                /* postfix ++ yields the old value — not a bitfield designator */
                p_expression_node_new->object.type.array_num_elements = 0;
                p_expression_node_new->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;
                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                p_expression_node_new->left = p_expression_node;
                p_expression_node = p_expression_node_new;
            }
            else if (ctx->current->type == '--')
            {
                p_expression_node->last_token = ctx->current;
                check_pointer_arithmetic_operand(ctx, &p_expression_node->object.type, ctx->current);

                if (!expression_is_lvalue(p_expression_node))
                {
                    diagnostic(C_ERROR_OPERATOR_NEEDS_LVALUE,
                               ctx,
                               p_expression_node->first_token, NULL,
                               "lvalue required as decrement operand");
                }

                check_const_reachable_write(ctx, p_expression_node);
                if (type_is_const_recursive(&p_expression_node->object.type))
                {
                    struct osstream ss_name = { 0 };
                    flow_expression_to_string(p_expression_node, &ss_name);
                    /* last_token already includes the postfix operator: name the operand alone */
                    if (ss_name.c_str && ss_name.size >= 2 && strcmp(ss_name.c_str + ss_name.size - 2, "--") == 0)
                    {
                        ss_name.size -= 2;
                        ss_name.c_str[ss_name.size] = '\0';
                    }
                    diagnostic(C_ERROR_ASSIGNMENT_OF_READ_ONLY_OBJECT,
                               ctx,
                               p_expression_node->first_token, NULL,
                               "decrement of read-only object '%s'", ss_name.c_str ? ss_name.c_str : "");
                    ss_close(&ss_name);
                }

                mark_pointee_written(p_expression_node, false);

                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL) throw;

                p_expression_node_new->first_token = ctx->current;
                p_expression_node_new->last_token = ctx->current;
                p_expression_node_new->expression_type = EXPR_POSTFIX_DECREMENT;

                p_expression_node_new->object = object_dup(&p_expression_node->object);
                /* postfix -- yields the old value — not a bitfield designator */
                p_expression_node_new->object.type.array_num_elements = 0;
                p_expression_node_new->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;
                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(p_expression_node_new);
                    p_expression_node_new = NULL;
                    throw;
                }

                p_expression_node_new->left = p_expression_node;
                p_expression_node = p_expression_node_new;
            }
            else
            {
                p_expression_node->last_token = previous_parser_token(ctx->current);
                break;
            }

            /*
                One call covers `[]`, `.` and `->`: the helper only reacts to the
                shapes that actually reach into a pointee.
            */
            mark_pointee_used(ctx, p_expression_node);
        }
    }
    catch
    {
    }


    return p_expression_node;
}

struct expression* _Owner postfix_expression_compound_func_literal(struct parser_ctx* ctx,
                                                                        struct type_name* _Owner p_type_name_par,
                                                                        struct storage_class_specifiers* _Owner _Opt p_storage_class_specifiers_,
                                                                        struct token* p_first_token,
                                                                        bool is_discarded)
{
    /*
    * compound-literal:
    * ( storage-class-specifiers opt type-name ) braced-initializer
    *
    * storage-class-specifiers:
    * storage-class-specifier
    * storage-class-specifiers storage-class-specifier
    */
    struct type_name* _Owner p_type_name = p_type_name_par; // MOVED
    struct expression* _Owner p_expression_node = NULL;

    try
    {
        p_expression_node = calloc(1, sizeof * p_expression_node);
        if (p_expression_node == NULL)
            throw;

        assert(p_expression_node->type_name == NULL);
        p_expression_node->p_storage_class_specifiers = p_storage_class_specifiers_ /* moved */;
        p_storage_class_specifiers_ = NULL; /* MOVED */

        p_expression_node->first_token = p_first_token;

        p_expression_node->type_name = p_type_name; /* MOVED */
        p_type_name = NULL; /* MOVED */
        p_expression_node->object.type = make_type_using_declarator(ctx, p_expression_node->type_name->abstract_declarator);

        const struct direct_declarator* p_innermost_direct_declarator =
            p_expression_node->type_name->abstract_declarator ?
            get_innermost_direct_declarator(p_expression_node->type_name->abstract_declarator->direct_declarator) :
        NULL;

        // this keep the typedef out (by design)
        if (p_innermost_direct_declarator && p_innermost_direct_declarator->function_declarator)
        {

            if (p_expression_node->p_storage_class_specifiers)
            {
                if (p_expression_node->p_storage_class_specifiers->storage_class_specifier_flags != STORAGE_SPECIFIER_STATIC)
                {
                    diagnostic(C_ERROR_UNEXPECTED, ctx, p_expression_node->type_name->first_token, NULL, "function literals allow only the 'static' storage-class specifier");
                }
            }
            else
            {
                diagnostic(C_ERROR_UNEXPECTED,
                           ctx,
                           p_expression_node->type_name->first_token,
                    NULL,
                           "function literals must have the 'static' storage-class specifier");
            }

            p_expression_node->expression_type = EXPR_POSTFIX_FUNCTION_LITERAL;

            /* the parser enters the parameters scope of the declarator it is building */
            struct scope* parameters_scope = (struct scope*)&p_innermost_direct_declarator->function_declarator->parameters_scope;

            scope_list_push(&ctx->scopes, parameters_scope);

            struct declarator* p_current_function_opt = ctx->p_current_function_opt;
            ctx->p_current_function_opt = p_expression_node->type_name->abstract_declarator;

            struct scope* p_current_function_scope_opt = ctx->p_current_function_scope_opt;
            ctx->p_current_function_scope_opt = ctx->scopes.tail;

            p_expression_node->compound_statement = function_body(ctx);

            /* the same parameter checks as a function definition (see declaration_core) */
            check_function_parameters(ctx, p_innermost_direct_declarator->function_declarator);
            if (p_expression_node->compound_statement &&
                p_expression_node->compound_statement->lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_expression_node->compound_statement->lint_token);
            }

            if (p_expression_node->compound_statement && ctx->p_report->error_count == 0)
            {
                struct parameter_list* p_parameter_list =
                    p_innermost_direct_declarator->function_declarator->parameter_type_list_opt ?
                    p_innermost_direct_declarator->function_declarator->parameter_type_list_opt->parameter_list :
                NULL;

                struct defer_visit_ctx defer_ctx = { .ctx = ctx };
                defer_start_visit_compound_statement(&defer_ctx, p_expression_node->compound_statement, p_parameter_list);
                defer_visit_ctx_destroy(&defer_ctx);
            }

            scope_list_pop(&ctx->scopes);
            ctx->p_current_function_opt = p_current_function_opt; // restore
            ctx->p_current_function_scope_opt = p_current_function_scope_opt; // restore

        }
        else
        {
            p_expression_node->expression_type = EXPR_POSTFIX_COMPOUND_LITERAL;
            p_expression_node->braced_initializer = braced_initializer(ctx);

            type_destroy(&p_expression_node->object.type);
            p_expression_node->object.type = type_dup(&p_expression_node->type_name->type);

            if (type_is_vla(&p_expression_node->object.type))
            {
                /* void f(int n) { (int [n]){}; } */
                diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_expression_node->first_token, NULL, "compound literal cannot be of variable-length array type");
            }

            {
                struct osstream ss_abstract = { 0 };
                if (type_is_abstract_struct(&p_expression_node->object.type, &ss_abstract, &ctx->options.platform))
                {
                    diagnostic(C_ERROR_ABSTRACT_STRUCT_OBJECT, ctx, p_expression_node->first_token, NULL, "'%s' is abstract, it cannot have objects; use a pointer", empty_if_null(ss_abstract.c_str));
                }
                ss_close(&ss_abstract);
            }

            int er = make_object(&p_expression_node->object.type, &p_expression_node->object, MAKE_STATE_UNITIALIZED, &ctx->options.platform);
            if (er == ENOMEM)
            {
                diagnostic(C_ERROR_OUT_OF_MEM, ctx, p_expression_node->first_token, NULL, "out of memory creating compound literal");
            }
            else if (er != 0)
            {
                {
                    struct osstream ss = { 0 };
                    print_type_no_names(&ss, &p_expression_node->object.type, &ctx->options.platform);
                    diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_expression_node->first_token, NULL, "compound literal has incomplete type '%s'", ss.c_str ? ss.c_str : "");
                    ss_close(&ss);
                }
            }

            const bool is_constant = type_is_const_or_constexpr(&p_expression_node->object.type);

            object_default_initialization(&p_expression_node->object, is_constant);

            _View struct initializer initializer = { 0 };
            initializer.braced_initializer = p_expression_node->braced_initializer;
            initializer.first_token = p_expression_node->first_token;

            const bool requires_constant_initialization = false;

            initializer_init_new(ctx,
                                 &p_expression_node->object.type,
                                 &p_expression_node->object,
                                 &initializer,
                                 is_constant,
                                 requires_constant_initialization);

        }

        
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_expression_node->last_token = previous_parser_token(ctx->current);

        p_expression_node = postfix_expression_tail(ctx, p_expression_node, is_discarded);
        if (p_expression_node == NULL)
            throw;
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    storage_class_specifiers_delete(p_storage_class_specifiers_);
    type_name_delete(p_type_name);
    return p_expression_node;
}

struct expression* _Owner postfix_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * postfix-expression:
    * primary-expression
    * postfix-expression [ expression ]
    * postfix-expression ( argument-expression-list_opt)
    * postfix-expression . identifier
    * postfix-expression -> identifier
    * postfix-expression ++
    * postfix-expression --
    * ( type-name ) { initializer-ctx }
    * ( type-name ) { initializer-ctx , }
    *
    * //My extension : if type-name is function then follow is compound-statement
    * ( type-name ) compound-statement
    *
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {

        if (first_of_type_name_ahead(ctx)) /* need to check if this is not a primary expression */
        {
            assert(false); /* this case is handled inside cast_expression */
            p_expression_node = calloc(1, sizeof * p_expression_node);
            if (p_expression_node == NULL)
                throw;

            assert(ctx->current != NULL);
            p_expression_node->first_token = ctx->current; //lint 35 assert line 4921
            if (parser_match_tk(ctx, '(') != 0)
                throw;

            p_expression_node->type_name = type_name(ctx);
            if (p_expression_node->type_name == NULL)
                throw;

            p_expression_node->object.type = make_type_using_declarator(ctx, p_expression_node->type_name->abstract_declarator);

            if (parser_match_tk(ctx, ')') != 0)
                throw;
            // printf("\n");
            // print_type(&p_expression_node->type);

            if (type_is_function(&p_expression_node->object.type))
            {
                p_expression_node->expression_type = EXPR_POSTFIX_FUNCTION_LITERAL;
                p_expression_node->compound_statement = compound_statement(ctx, false);
                if (p_expression_node->compound_statement == NULL)
                    throw;

                p_expression_node->last_token = p_expression_node->compound_statement->last_token;
            }
            else
            {
                p_expression_node->expression_type = EXPR_POSTFIX_COMPOUND_LITERAL;
                p_expression_node->braced_initializer = braced_initializer(ctx);
                if (p_expression_node->braced_initializer == NULL) throw;
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                p_expression_node->last_token = ctx->current;
            }
        }
        else
        {
            p_expression_node = primary_expression(ctx, is_discarded);
            if (p_expression_node == NULL)
                throw;
        }

        p_expression_node = postfix_expression_tail(ctx, p_expression_node, is_discarded);
        if (p_expression_node == NULL)
            throw;
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }
    return p_expression_node;
}

bool is_first_of_compiler_function(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_IS_LVALUE ||
        ctx->current->type == TK_KEYWORD_IS_OWNER ||
        ctx->current->type == TK_KEYWORD_IS_CONST ||
        ctx->current->type == TK_KEYWORD_IS_POINTER ||
        ctx->current->type == TK_KEYWORD_IS_ARRAY ||
        ctx->current->type == TK_KEYWORD_IS_FUNCTION ||

        ctx->current->type == TK_KEYWORD_IS_SCALAR ||
        ctx->current->type == TK_KEYWORD_IS_ARITHMETIC ||
        ctx->current->type == TK_KEYWORD_IS_FLOATING_POINT ||
        ctx->current->type == TK_KEYWORD_IS_INTEGRAL;
}

bool is_first_of_unary_expression(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return first_of_postfix_expression(ctx) ||
        ctx->current->type == '++' ||
        ctx->current->type == '--' ||
        ctx->current->type == '&' ||
        ctx->current->type == '*' ||
        ctx->current->type == '+' ||
        ctx->current->type == '-' ||
        ctx->current->type == '~' ||
        ctx->current->type == '!' ||
        ctx->current->type == TK_KEYWORD_SIZEOF ||
        ctx->current->type == TK_KEYWORD__COUNTOF ||
        ctx->current->type == TK_KEYWORD__ALIGNOF ||

        ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_END ||
        ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_ARG ||
        ctx->current->type == TK_KEYWORD_GCC__BUILTIN_C23_VA_START ||
        ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_COPY ||
        ctx->current->type == TK_KEYWORD_GCC__BUILTIN_OFFSETOF ||

        is_first_of_compiler_function(ctx);
}

static int check_sizeof_argument(const struct parser_ctx* ctx,
                                 const struct expression* p_expression,
                                 const struct type* const p_type)
{
    enum type_category category = type_get_category(p_type);

    /*
    * C23 6.5.3.4p1: sizeof shall not be applied to a bit-field member.
    * Only a member access designates one: sizeof(+s.bits) and
    * sizeof(s.bits & 1) are values, whose type can still carry the mark.
    */
    const struct expression* p_operand = p_expression;
    while (p_operand->expression_type == EXPR_PRIMARY_PARENTHESIS && p_operand->right != NULL)
    {
        p_operand = p_operand->right;
    }

    if (type_is_bitfield(p_type) &&
        (p_operand->expression_type == EXPR_POSTFIX_DOT ||
         p_operand->expression_type == EXPR_POSTFIX_ARROW))
    {
        diagnostic(C_ERROR_INVALID_TYPE,
                   ctx,
                   p_expression->first_token,
            NULL,
                   "invalid application of 'sizeof' to a bit-field");
        return -1;
    }

    if (category == TYPE_CATEGORY_FUNCTION)
    {
        /* In GCC this returns 1 */

        /* The sizeof operator shall not be applied to an expression that has function type or an incomplete type */
    }
    else if (type_is_void(p_type))
    {
        /*
        * C11 6.5.3.4/1 — the sizeof operator shall not be applied to
        * an expression that has an incomplete type.  void is incomplete
        * and can never be completed.
        */
        diagnostic(C_ERROR_INVALID_TYPE,
                   ctx,
                   p_expression->first_token,
            NULL,
                   "invalid application of 'sizeof' to void type");
        return -1;
    }
    else if (category == TYPE_CATEGORY_ITSELF &&
        p_type->type_specifier_flags & TYPE_SPECIFIER_STRUCT_OR_UNION)
    {
        assert(p_type->struct_or_union_specifier);

        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier); //lint 35 assert line 5073
        if (p_complete == NULL)
        {
            /* The sizeof operator shall not be applied to an expression that has function type or an incomplete type */
            {
                struct osstream ss = { 0 };
                print_type_no_names(&ss, p_type, &ctx->options.platform);
                diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_expression->first_token, NULL, "sizeof applied to incomplete type '%s'", ss.c_str ? ss.c_str : "");
                ss_close(&ss);
            }
            return -1;
        }
    }
    else if (category == TYPE_CATEGORY_ARRAY)
    {
        if (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)
        {
            diagnostic(W_SIZEOF_ARRAY_ARGUMENT,
                       ctx,
                       p_expression->first_token,
                NULL,
                       "sizeof applied to an array function parameter");

        }
        else if (type_get_complete_array(p_type) == NULL)
        {
            /*
            * An array of unknown size is an incomplete type (6.2.5) unless
            * some later declaration completes it - same as a tag that is
            * never defined.
            */
            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE,
                       ctx,
                       p_expression->first_token,
                NULL,
                       "sizeof applied to an array of unknown size");
            return -1;
        }
    }
    else if (category == TYPE_CATEGORY_ITSELF && p_type->enum_specifier && get_complete_enum_specifier(p_type->enum_specifier) == NULL && !type_is_enumerator(p_type))
    {
        diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE,
                   ctx,
                   p_expression->first_token,
                   NULL,
                   "enum type is incomplete");
        return -1;
    }

    return 0; // ok
}

/*
* returns >= 0 if the expression is offset pattern
* This expression is an exeption for constant-expression rules
*/
static int is_offsetof_pattern(const struct parser_ctx* ctx, struct expression* p_expression)
{
    /*
    * offsetof pattern evaluated at compile time
    * If the pointer has a constant value, we compute the member's
    * offset and then add it to that constant value that is generally zero.
    */
    struct expression* right = p_expression;

    if (right && right->expression_type != EXPR_POSTFIX_ARROW)
    {
        /*
        * & (((type*)0)->i2)
        * ~~~~~~~~~~~~~~~~
        * p_expression
        */
        right = p_expression->right;

        /* skip extra parenthesis */
        while (right && right->expression_type == EXPR_PRIMARY_PARENTHESIS)
        {
            right = right->right;
        }
    }
    else
    {
        /*
        * & ((type *)0)->ident
        * ~~~~~~~~~~~~~~~~~~
        * p_expression
        */
    }

    if (right == NULL)
        return -1;

    if (right->left == NULL)
        return -1;

    if (right->expression_type != EXPR_POSTFIX_ARROW)
        return -1;

    if (!object_has_constant_value(&right->left->object))
        return -1;

    const unsigned long long pointer_value = object_to_unsigned_long_long(&right->left->object);

    struct type struct_type = type_remove_pointer(&right->left->object.type);
    if (!type_is_struct_or_union(&struct_type))
    {
        type_destroy(&struct_type);
        return -1;
    }

    size_t offset_of = 0;
    enum sizeof_result e = type_get_offsetof(&struct_type,
                                             right->last_token->lexeme /* member identifier */,
                                             &offset_of,
                                             NULL,
                                             &ctx->options.platform);
    if (e != SIZEOF_RESULT_OK)
    {
        type_destroy(&struct_type);
        return -1;
    }

    type_destroy(&struct_type);
    return (int)(pointer_value + offset_of);
}

struct expression* _Owner static_assertion_expr(struct parser_ctx* ctx)
{
    struct expression* _Owner p_new_expression = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }


        p_new_expression = calloc(1, sizeof * p_new_expression);
        if (p_new_expression == NULL) throw;

        p_new_expression->first_token = ctx->current;
        p_new_expression->static_assertion = static_assertion(ctx);
        if (p_new_expression->static_assertion == NULL)
        {
            throw;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_new_expression->expression_type = EXPR_UNARY_STATIC_ASSERTION;
        p_new_expression->object.type = make_void_type();
        
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }
        p_new_expression->last_token = previous_parser_token(ctx->current);
    }
    catch
    {
        expression_delete(p_new_expression);
        p_new_expression = NULL;
    }
    
    return p_new_expression;
}

struct expression* _Owner unary_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * unary-expression:
    * postfix-expression
    * ++ unary-expression
    * -- unary-expression
    * unary-operator cast-expression
    * sizeof unary-expression
    * sizeof ( type-name )
    * _Countof unary-expression   //C2Y
    * _Countof ( type-name )      //C2Y
    * alignof ( type-name )
    *
    * static-assertion //C2Y
    */

    struct expression* _Owner p_expression_node = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '++' || ctx->current->type == '--')
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;
            new_expression->last_token = ctx->current;
  
            if (ctx->current->type == '++')
                new_expression->expression_type = EXPR_UNARY_INCREMENT;
            else
                new_expression->expression_type = EXPR_UNARY_DECREMENT;
            parser_match(ctx);
            if (ctx->current == NULL)
            {

                unexpected_end_of_file(ctx);

                expression_delete(new_expression);
                throw;
            }
            new_expression->right = unary_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            check_pointer_arithmetic_operand(ctx, &new_expression->right->object.type, new_expression->first_token);

            check_const_reachable_write(ctx, new_expression->right);
            if (type_is_const_recursive(&new_expression->right->object.type))
            {
                /*
                    C11 6.5.3.1p1: same modifiable-lvalue requirement for the
                    prefix form.
                */
                struct osstream ss_name = { 0 };
                flow_expression_to_string(new_expression->right, &ss_name);
                diagnostic(C_ERROR_ASSIGNMENT_OF_READ_ONLY_OBJECT,
                           ctx,
                           new_expression->right->first_token, NULL,
                           new_expression->expression_type == EXPR_UNARY_INCREMENT
                    ? "increment of read-only object '%s'"
                    : "decrement of read-only object '%s'", ss_name.c_str ? ss_name.c_str : "");
                ss_close(&ss_name);
            }

            mark_pointee_written(new_expression->right, false);

            new_expression->last_token = new_expression->right->last_token;
            new_expression->object = object_dup(&new_expression->right->object);
            /* prefix ++/-- yields the new value — not a bitfield designator */
            new_expression->object.type.array_num_elements = 0;
            new_expression->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;
            p_expression_node = new_expression;
        }
        else if (ctx->current->type == '&' ||
            ctx->current->type == '*' ||
            ctx->current->type == '+' ||
            ctx->current->type == '-' ||
            ctx->current->type == '~' ||
            ctx->current->type == '!')
        {

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;
            new_expression->last_token = ctx->current;

            struct token* op_position = ctx->current; /* mark position */
            enum token_type op = ctx->current->type;
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }
#if 0
            /* Visual Studio formatter is adding spaces... */
            if (style_has_space(ctx->current))
            {
                diagnostic(W_STYLE, ctx, ctx->current, "don't use spaces");
            }
#endif

            new_expression->right = cast_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;
            if (op == '!')
            {
                new_expression->expression_type = EXPR_UNARY_NOT;
                if (!is_discarded &&
                    object_has_constant_value(&new_expression->right->object))
                {

                    new_expression->object = object_logical_not(&ctx->options.platform, &new_expression->right->object, warning_message);
                }
                
                type_destroy(&new_expression->object.type);
                new_expression->object.type = type_make_int_bool_like();
            }
            else if (op == '~')
            {
                if (!type_is_integer(&new_expression->right->object.type))
                {
                    struct osstream ss = { 0 };
                    print_type_no_names(&ss, &new_expression->right->object.type, &ctx->options.platform);
                    diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER,
                               ctx,
                               op_position,
                        NULL,
                               "operator '~' requires an integer operand, but the type is '%s'", ss.c_str ? ss.c_str : "");
                    ss_close(&ss);

                    expression_delete(new_expression);
                    throw;
                }

                new_expression->expression_type = EXPR_UNARY_BITNOT;

                /*
                * The result of the ~ operator is the bitwise complement of its (promoted) operand (that is, each bit in
                * the result is set if and only if the corresponding bit in the converted operand is not set). The integer
                * promotions are performed on the operand, and the result has the promoted type. If the promoted
                * type is an unsigned type, the expression ~E is equivalent to the maximum value representable in
                * that type minus E.
                */
                struct type promoted = type_dup(&new_expression->right->object.type);
                type_integer_promotion(&promoted);

                if (!is_discarded &&
                    object_has_constant_value(&new_expression->right->object))
                {

                    new_expression->object = object_bitwise_not(&ctx->options.platform, &new_expression->right->object, warning_message);
                }

                type_destroy(&new_expression->object.type);
                new_expression->object.type = promoted;
            }
            else if (op == '-' || op == '+')
            {
                if (op == '-')
                    new_expression->expression_type = EXPR_UNARY_NEG;
                else
                    new_expression->expression_type = EXPR_UNARY_PLUS;

                if (!type_is_arithmetic(&new_expression->right->object.type))
                {
                    {
                        struct osstream ss = { 0 };
                        print_type_no_names(&ss, &new_expression->right->object.type, &ctx->options.platform);
                        diagnostic(C_ERROR_OPERATOR_CANNOT_BE_APPLIED, ctx, op_position, NULL, "unary '%c' requires an arithmetic operand, but the type is '%s'", op, ss.c_str ? ss.c_str : "");
                        ss_close(&ss);
                    }

                    expression_delete(new_expression);
                    throw;
                }

                /* promote */
                struct type unary_promoted = type_common(&new_expression->right->object.type, &new_expression->right->object.type, &ctx->options.platform);

                if (op == '-' && type_is_unsigned_integer(&unary_promoted))
                {
                    diagnostic(W_UNARY_MINUS_ON_UNSIGNED,
                               ctx,
                               op_position,
                        NULL,
                               "unary minus operator applied to unsigned type, result still unsigned");
                }

                if (!is_discarded &&
                    object_has_constant_value(&new_expression->right->object))
                {

                    if (op == '-')
                    {
                        new_expression->object =
                            object_unary_minus(&ctx->options.platform, &new_expression->right->object, warning_message);
                    }
                    else
                    {
                        /* the enclosing `else if` already restricted op to '-' or '+' */
                        new_expression->object = object_unary_plus(&ctx->options.platform, &new_expression->right->object, warning_message);
                    }
                }

                type_destroy(&new_expression->object.type);
                new_expression->object.type = unary_promoted;
            }
            else if (op == '*')
            {
                new_expression->expression_type = EXPR_UNARY_CONTENT;
                mark_pointee_used(ctx, new_expression);
                /* result of the indirection (unary *) operator applied to a pointer to object */

                const bool operand_is_function = type_is_function(&new_expression->right->object.type);

                if (!operand_is_function &&
                    !type_is_pointer_or_array(&new_expression->right->object.type))
                {
                    diagnostic(C_ERROR_INDIRECTION_REQUIRES_POINTER_OPERAND,
                               ctx,
                               op_position,
                        NULL,
                               "indirection requires pointer operand");
                }
                if (operand_is_function)
                {
                    /*
                       a function designator is converted to a pointer to the
                       function (6.3.2.1) and * gives the function back: (**f)()
                    */
                    new_expression->object.type = type_dup(&new_expression->right->object.type);
                }
                else if (type_is_pointer(&new_expression->right->object.type))
                {
                    new_expression->object.type = type_remove_pointer(&new_expression->right->object.type);
                }
                else
                {
                    /* `sizeof *a`, `typeof(*"")`: only the type is used; a non-array operand was already reported above */
                    if (ctx->unevaluated_operand_depth == 0 &&
                        type_is_array(&new_expression->right->object.type))
                    {
                        diagnostic(W_ARRAY_INDIRECTION,
                                   ctx,
                                   op_position, NULL,
                                   "using indirection '*' in array");
                    }
                    new_expression->object.type = get_array_item_type(&new_expression->right->object.type);
                }

                /*
                * *p dereferences a pointer. The pointer's own object holds
                * the address value — NOT the pointee's value. We cannot
                * statically know what the pointee contains, so create a
                * fresh object with the correct shape for the pointee type
                * but mark it CONSTANT_VALUE_STATE_ANY (unknown at compile
                * time), exactly as a function-call return does.
                * object_dup of the pointer object would be wrong: it would
                * copy the address, not the value at that address.
                */
                make_object(&new_expression->object.type, &new_expression->object, MAKE_STATE_ANY, &ctx->options.platform);
            }
            else if (op == '&')
            {
                /*
                * The result of the unary & operator is a pointer to the object referred to by the lvalue-expression.
                * If the type of the lvalue-expression is " . . . ", the type of the result is
                * "pointer to . . ."
                */
                new_expression->expression_type = EXPR_UNARY_ADDRESSOF;

                int offsetof_value = is_offsetof_pattern(ctx, new_expression->right);
                if (offsetof_value >= 0)
                {
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_make_size_t(&ctx->options.platform, offsetof_value);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }

                /*
                * C23 6.5.3.2p1: the operand of & shall not be a bit-field.
                * This is a constraint violation — diagnose it before lvalue
                * checking so the error message is more informative.
                */
                if (type_is_bitfield(&new_expression->right->object.type))
                {
                    diagnostic(C_ERROR_ADDRESS_OF_REGISTER,
                               ctx,
                               new_expression->right->first_token,
                        NULL,
                               "cannot take the address of a bit-field member");
                }

                if (!expression_is_lvalue(new_expression->right))
                {
                    diagnostic(C_ERROR_ADDRESS_OF_REGISTER,
                               ctx,
                               new_expression->right->first_token,
                        NULL,
                               "lvalue required as unary '&' operand");
                }

                if (new_expression->right->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_REGISTER)
                {
                    const char* variable_name = "?";

                    if (new_expression->right->declarator &&
                        new_expression->right->declarator->name_opt)
                    {
                        variable_name = new_expression->right->declarator->name_opt->lexeme;
                    }

                    diagnostic(C_ERROR_ADDRESS_OF_REGISTER,
                               ctx,
                               new_expression->right->first_token,
                        NULL,
                               "address of register variable 'x' requested",
                               variable_name);

                }

                type_destroy(&new_expression->object.type);
                if (type_is_array(&new_expression->right->object.type) &&
                    (new_expression->right->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER))
                {
                    /* the array parameter is a pointer (6.7.6.3p7): &a of int a[const 2] is int* const* */
                    struct type t = type_param_array_to_pointer(&new_expression->right->object.type);
                    new_expression->object.type = type_add_pointer(&t);
                    type_destroy(&t);
                }
                else
                {
                    new_expression->object.type = type_add_pointer(&new_expression->right->object.type);
                }
                new_expression->object.type.address_of = true;

                /* &local: mark the pointee as block scope, its nullability is checked by flow */
                if (new_expression->right->expression_type == EXPR_PRIMARY_DECLARATOR &&
                    new_expression->right->declarator &&
                    new_expression->right->declarator->declaration_specifiers &&
                    new_expression->object.type.next)
                {
                    const enum storage_class_specifier_flags f =
                        new_expression->right->declarator->declaration_specifiers->storage_class_specifier_flags;
                    if (is_automatic_variable(f) && !(f & STORAGE_SPECIFIER_PARAMETER))
                    {
                        new_expression->object.type.next->storage_class_specifier_flags |= STORAGE_SPECIFIER_BLOCK_SCOPE;
                    }
                }

                if (new_expression->right->declarator)
                {
                    new_expression->right->declarator->address_taken = true;
                    new_expression->right->declarator->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_ODR_USED;
                }
            }
            else
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_INVALID_TOKEN,
                           ctx,
                           ctx->current,
                    NULL,
                           "expected an expression, got '%s'", get_diagnostic_token_text(ctx->current));
                throw;
            }
            p_expression_node = new_expression;
        }
        else if (ctx->current->type == TK_KEYWORD_GCC__BUILTIN_C23_VA_START)
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;
            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_GCC__BUILTIN_VA_START;
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, '(') != 0)
            {
                expression_delete(new_expression);
                throw;
            }
            new_expression->left = unary_expression(ctx, is_discarded);
            if (new_expression->left == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (ctx->current->type == ',')
            {
                parser_match(ctx);
                new_expression->right = unary_expression(ctx, is_discarded);
                if (new_expression->right == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }
            }

            if (parser_match_tk(ctx, ')') != 0)
            {
                expression_delete(new_expression);
                throw;
            }
            
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (new_expression->right == NULL && ctx->p_current_function_opt)
            {
                /*
                  va_start(ap) is converted to va_start(ap, last), using the
                  last named parameter. Without one, the generated code keeps
                  the C23 form.
                */
                const struct param* p_last_param = ctx->p_current_function_opt->object.type.params.tail;
                if (p_last_param == NULL || p_last_param->type.name_opt == NULL)
                {
                    diagnostic(W_VA_START_REQUIRES_C23,
                        ctx,
                        new_expression->first_token,
                        NULL,
                        "function has no named last parameter; the generated va_start requires a C23 compiler");
                }
            }

            new_expression->object.type = make_void_type();
            new_expression->last_token = previous_parser_token(ctx->current);
            return new_expression;

        }
        else if (ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_END)
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;
            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_GCC__BUILTIN_VA_END;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, '(') != 0)
            {
                expression_delete(new_expression);
                throw;
            }
            new_expression->left = unary_expression(ctx, is_discarded);
            if (new_expression->left == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ')') != 0)
            {
                expression_delete(new_expression);
                throw;
            }
            
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }
            new_expression->object.type = make_void_type();
            new_expression->last_token = previous_parser_token(ctx->current);
            return new_expression;

        }
        else if (ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_ARG)
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;
            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_GCC__BUILTIN_VA_ARG;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, '(') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->left = unary_expression(ctx, is_discarded);
            if (new_expression->left == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ',') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->type_name = type_name(ctx);
            if (new_expression->type_name == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ')') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }
            new_expression->object.type = type_dup(&new_expression->type_name->type);
            new_expression->last_token = previous_parser_token(ctx->current);
            return new_expression;
        }
        else if (ctx->current->type == TK_KEYWORD_GCC__BUILTIN_VA_COPY)
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;
            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_GCC__BUILTIN_VA_COPY;
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, '(') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->left = unary_expression(ctx, is_discarded);
            if (new_expression->left == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ',') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->right = unary_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ')') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }
            new_expression->object.type = make_void_type();
            new_expression->last_token = previous_parser_token(ctx->current);
            return new_expression;
        }
        else if (ctx->current->type == TK_KEYWORD_GCC__BUILTIN_OFFSETOF)
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;
            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_GCC__BUILTIN_OFFSETOF;

            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, '(') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->type_name = type_name(ctx);
            if (new_expression->type_name == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (parser_match_tk(ctx, ',') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            /*
              n3958 member-designator:
                 identifier designator-list_opt
              designator:
                 [ expression ]
                 . identifier
            */
            if (ctx->current->type != TK_IDENTIFIER)
            {
                diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->current, NULL,
                           "offsetof: expected member name");
                expression_delete(new_expression);
                throw;
            }

            struct offsetof_designator* _Owner p_first = calloc(1, sizeof * p_first);
            if (p_first == NULL)
            {
                expression_delete(new_expression);
                throw;
            }
            p_first->first_token = ctx->current;
            p_first->identifier = ctx->current;
            new_expression->offsetof_member_designator = p_first;
            struct offsetof_designator* p_last = p_first;
            parser_match(ctx);

            while (ctx->current != NULL &&
                   (ctx->current->type == '.' || ctx->current->type == '['))
            {
                struct offsetof_designator* _Owner p_node = calloc(1, sizeof * p_node);
                if (p_node == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }
                p_node->first_token = ctx->current;
                assert(p_last->next == NULL);
                p_last->next = p_node; //lint 26 assert line 5911
                p_last = p_node;

                if (ctx->current->type == '.')
                {
                    parser_match(ctx);
                    if (ctx->current == NULL)
                    {
                        unexpected_end_of_file(ctx);
                        expression_delete(new_expression);
                        throw;
                    }
                    if (ctx->current->type != TK_IDENTIFIER)
                    {
                        diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->current, NULL,
                                   "offsetof: expected member name after '.'");
                        expression_delete(new_expression);
                        throw;
                    }
                    p_node->identifier = ctx->current;
                    parser_match(ctx);
                }
                else
                {
                    parser_match(ctx); /* [ */
                    p_node->index = expression(ctx, false);
                    if (p_node->index == NULL)
                    {
                        expression_delete(new_expression);
                        throw;
                    }
                    if (parser_match_tk(ctx, ']') != 0)
                    {
                        expression_delete(new_expression);
                        throw;
                    }
                }
            }

            if (parser_match_tk(ctx, ')') != 0)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->object.type = make_size_t_type(&ctx->options.platform);

            /*
              Walk the designator list computing the offset. The result is an
              integer constant expression unless some array index is not.
              Errors do not throw: the diagnostic is emitted, the walk stops
              and the expression is still returned.
            */
            size_t offset_of = 0;
            bool is_constant = true;
            bool has_error = false;
            struct type current_type = type_dup(&new_expression->type_name->type);

            struct offsetof_designator* p_designator = new_expression->offsetof_member_designator;
            while (p_designator != NULL && !has_error)
            {
                if (p_designator->identifier != NULL)
                {
                    if (!type_is_struct_or_union(&current_type))
                    {
                        {
                            struct osstream ss = { 0 };
                            print_type_no_names(&ss, &current_type, &ctx->options.platform);
                            diagnostic(C_ERROR_STRUCTURE_OR_UNION_REQUIRED, ctx, p_designator->identifier, NULL, "offsetof: member '%s' requires a structure or union, but the type is '%s'", p_designator->identifier->lexeme, ss.c_str ? ss.c_str : "");
                            ss_close(&ss);
                        }
                        has_error = true;
                        break;
                    }

                    size_t member_offset = 0;
                    struct type member_type = { 0 };
                    enum sizeof_result e = type_get_offsetof(&current_type,
                                                             p_designator->identifier->lexeme,
                                                             &member_offset,
                                                             &member_type,
                                                             &ctx->options.platform);
                    switch (e)
                    {
                        case SIZEOF_RESULT_OK:
                        break;

                        case SIZEOF_RESULT_BITFIELD:
                            diagnostic(C_ERROR_INVALID_TYPE,
                                       ctx,
                                       p_designator->identifier,
                                       NULL,
                                       "offsetof: member-designator shall not designate a bit-field");
                            has_error = true;
                        break;

                        case SIZEOF_RESULT_INCOMPLETE:
                            if (current_type.struct_or_union_specifier != NULL &&
                                get_complete_struct_or_union_specifier(current_type.struct_or_union_specifier) == NULL)
                            {
                                struct osstream ss = { 0 };
                                print_type_no_names(&ss, &current_type, &ctx->options.platform);
                                diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE,
                                           ctx,
                                           p_designator->identifier,
                                           NULL,
                                           "offsetof: incomplete type '%s'", ss.c_str ? ss.c_str : "");
                                ss_close(&ss);
                            }
                            else
                            {
                                {
                                    struct osstream ss = { 0 };
                                    print_type_no_names(&ss, &current_type, &ctx->options.platform);
                                    diagnostic(C_ERROR_STRUCT_MEMBER_NOT_FOUND, ctx, p_designator->identifier, NULL, "offsetof: member '%s' not found in '%s'", p_designator->identifier->lexeme, ss.c_str ? ss.c_str : "");
                                    ss_close(&ss);
                                }
                            }
                            has_error = true;
                        break;

                        case SIZEOF_RESULT_OVERLOW:
                        case SIZEOF_RESULT_RUNTIME:
                        case SIZEOF_RESULT_FUNCTION:
                            diagnostic(C_ERROR_INVALID_TYPE,
                                       ctx,
                                       p_designator->identifier,
                                       NULL,
                                       "offsetof: member type has no constant size");
                            has_error = true;
                        break;
                    }

                    if (!has_error)
                    {
                        p_designator->member_offset = member_offset;
                        offset_of += member_offset;
                        type_destroy(&current_type);
                        current_type = member_type;
                    }
                    else
                    {
                        type_destroy(&member_type);
                    }
                }
                else
                {
                    assert(p_designator->index != NULL);

                    if (!type_is_array(&current_type))
                    {
                        diagnostic(C_ERROR_SUBSCRIPTED_VALUE_IS_NEITHER_ARRAY_NOR_POINTER,
                                   ctx,
                                   p_designator->first_token,
                                   NULL,
                                   "offsetof: subscripted value is not an array");
                        has_error = true;
                        break;
                    }

                    struct type element_type = get_array_item_type(&current_type);
                    size_t element_size = 0;
                    if (type_get_sizeof(&element_type, &element_size, &ctx->options.platform) != SIZEOF_RESULT_OK)
                    {
                        diagnostic(C_ERROR_INVALID_TYPE,
                                   ctx,
                                   p_designator->first_token,
                                   NULL,
                                   "offsetof: array element has incomplete type");
                        type_destroy(&element_type);
                        has_error = true;
                        break;
                    }
                    p_designator->element_size = element_size;

                    if (object_has_constant_value(&p_designator->index->object)) //lint 33 assert line 6059
                    {
                        unsigned long long index = object_to_unsigned_long_long(&p_designator->index->object); //lint 33 assert line 6059

                        /*
                          n3958: out of range subscription is undefined behavior.
                          A flexible array member (unknown size) is assumed to have
                          SIZE_MAX elements.
                        */
                        if (current_type.array_num_elements > 0 &&
                            index >= (unsigned long long)current_type.array_num_elements)
                        {
                            diagnostic(W_OUT_OF_BOUNDS,
                                       ctx,
                                       p_designator->first_token,
                                       NULL,
                                       "offsetof: index %llu is past the end of the array",
                                       index);
                        }
                        offset_of += (size_t)(index * element_size);
                    }
                    else
                    {
                        is_constant = false;
                    }

                    type_destroy(&current_type);
                    current_type = element_type;
                }

                p_designator = p_designator->next;
            }
            type_destroy(&current_type);

            /*
              On a constraint violation the diagnostic was already emitted;
              keep the expression (with the partial offset) so parsing can
              continue instead of aborting the translation unit.
            */
            if (is_constant || has_error)
            {
                {
                    /* the value is built without a type; keep the one already computed */
                    struct type t = { 0 };
                    type_swap(&t, &new_expression->object.type);
                    object_destroy(&new_expression->object);
                    new_expression->object = object_make_size_t(&ctx->options.platform, offset_of);
                    type_swap(&new_expression->object.type, &t);
                    type_destroy(&t);
                }
            }

            
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }
            new_expression->last_token = previous_parser_token(ctx->current);

            return new_expression;
        }
        else if (ctx->current->type == TK_KEYWORD_SIZEOF)
        {
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;
            new_expression->last_token = ctx->current;

            if (first_of_type_name_ahead(ctx))
            {
                new_expression->expression_type = EXPR_UNARY_SIZEOF_TYPE;
                if (parser_match_tk(ctx, '(') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }
                new_expression->type_name = type_name(ctx);
                if (new_expression->type_name == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->object.type = make_size_t_type(&ctx->options.platform);

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = ctx->current;

                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (check_sizeof_argument(ctx, new_expression, &new_expression->type_name->type) != 0)
                {
                    // not fatal error
                    // fatal will be if someone need the sizeof at compile time
                    // but we don't have the object set here
                }
                else
                {
                    size_t sz = 0;
                    enum sizeof_result sizeof_result =
                        type_get_sizeof(&new_expression->type_name->abstract_declarator->object.type, &sz, &ctx->options.platform);
                    switch (sizeof_result)
                    {
                        case SIZEOF_RESULT_OK:
                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_make_size_t(&ctx->options.platform, sz);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }
                        break;

                        case SIZEOF_RESULT_RUNTIME:
                        break;

                        case SIZEOF_RESULT_OVERLOW:
                        case SIZEOF_RESULT_INCOMPLETE:
                        case SIZEOF_RESULT_FUNCTION:
                        case SIZEOF_RESULT_BITFIELD:
                            expression_delete(new_expression);
                            throw;
                    }
                }
            }
            else
            {
                ctx->unevaluated_operand_depth++;
                new_expression->right = unary_expression(ctx, true);
                ctx->unevaluated_operand_depth--;
                if (new_expression->right == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->expression_type = EXPR_UNARY_SIZEOF_EXPRESSION;

                if (check_sizeof_argument(ctx, new_expression->right, &new_expression->right->object.type) != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                /*
                   a member access that is a bit-field was reported above; what is
                   left with the mark is a value computed from one, "sizeof(+s.bits)"
                */
                struct type operand_type = type_dup(&new_expression->right->object.type);
                if (type_is_bitfield(&operand_type))
                {
                    operand_type.array_num_elements = 0;
                    operand_type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;
                }

                size_t sz3 = 0;
                enum sizeof_result res =
                    type_get_sizeof(&operand_type, &sz3, &ctx->options.platform);
                type_destroy(&operand_type);

                switch (res)
                {
                    case SIZEOF_RESULT_OK:
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_make_size_t(&ctx->options.platform, sz3);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }
                    break;

                    case SIZEOF_RESULT_RUNTIME:
                    break;

                    case SIZEOF_RESULT_OVERLOW:
                    case SIZEOF_RESULT_INCOMPLETE:
                        expression_delete(new_expression);
                        throw;

                    case SIZEOF_RESULT_FUNCTION:
                        diagnostic(W_SIZEOF_FUNCTION,
                                   ctx,
                                   new_expression->first_token,
                        NULL,
                                   "sizeof applied to a function type");
                    break;

                    case SIZEOF_RESULT_BITFIELD:
                        /* check_sizeof_argument already diagnosed this above */
                        expression_delete(new_expression);
                        throw;
                }
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_size_t(&ctx->options.platform);
            p_expression_node = new_expression;
            new_expression = NULL; // MOVED
        } // not leak
        else if (ctx->current->type == TK_KEYWORD__COUNTOF) // C2Y
        {
            /* a defer statement would be useful here */

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            new_expression->expression_type = EXPR_UNARY_COUNTOF;

            if (first_of_type_name_ahead(ctx))
            {
                if (parser_match_tk(ctx, '(') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }
                new_expression->type_name = type_name(ctx);
                if (new_expression->type_name == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->object.type = make_size_t_type(&ctx->options.platform);

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = ctx->current;

                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (type_is_enum(&new_expression->type_name->abstract_declarator->object.type))
                {
                    assert(new_expression->type_name->type.enum_specifier);

                    const struct enum_specifier* p_enum_specifier =
                        get_enum_specifier_definition(new_expression->type_name->type.enum_specifier); //lint 35 assert line 6350
                    size_t nelements = 0;
                    if (p_enum_specifier)
                    {
                        const struct enumerator* p =
                            p_enum_specifier->enumerator_list.head;
                        while (p)
                        {
                            nelements++;
                            p = p->next;
                        }
                    }
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_make_size_t(&ctx->options.platform, nelements);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }
                else if (type_is_array(&new_expression->type_name->abstract_declarator->object.type))
                {
                    size_t nelements = new_expression->type_name->abstract_declarator->object.type.array_num_elements;
                    if (nelements > 0)
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_make_size_t(&ctx->options.platform, nelements);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }
                }
                else
                {
                    diagnostic(C_INVALID_ARGUMENT_NELEMENTSOF,
                               ctx,
                               new_expression->type_name->first_token,
                        NULL,
                               "argument of _Countof must be an array");

                    expression_delete(new_expression);
                    throw;
                }
            }
            else
            {
                if (parser_match_tk(ctx, '(') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                ctx->unevaluated_operand_depth++;
                new_expression->right = unary_expression(ctx, true);
                ctx->unevaluated_operand_depth--;

                if (new_expression->right == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = ctx->current;

                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (type_is_enum(&new_expression->right->object.type))
                {
                    assert(new_expression->right->object.type.enum_specifier);

                    const struct enum_specifier* p_enum_specifier =
                        get_enum_specifier_definition(new_expression->right->object.type.enum_specifier); //lint 35 assert line 6436
                    size_t nelements = 0;
                    if (p_enum_specifier)
                    {
                        const struct enumerator* p =
                            p_enum_specifier->enumerator_list.head;
                        while (p)
                        {
                            nelements++;
                            p = p->next;
                        }
                    }
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_make_size_t(&ctx->options.platform, nelements);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }

                }
                else if (type_is_array(&new_expression->right->object.type))
                {
                    size_t nelements = new_expression->right->object.type.array_num_elements;
                    if (nelements > 0)
                    {
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_make_size_t(&ctx->options.platform, nelements);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }
                    }
                    else
                    {
                        /* VLA [n][2] but not VLA[2][n] */
                    }
                }
                else
                {
                    diagnostic(C_INVALID_ARGUMENT_NELEMENTSOF,
                               ctx,
                               new_expression->right->first_token,
                        NULL,
                               "argument of _Countof must be an array");

                    expression_delete(new_expression);
                    throw;
                }
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_size_t(&ctx->options.platform);
            p_expression_node = new_expression;

        }

        else if (ctx->current->type == TK_KEYWORD__ALIGNOF)
        {

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;

            if (first_of_type_name_ahead(ctx))
            {
                new_expression->expression_type = EXPR_UNARY_ALIGNOF_TYPE;
                if (parser_match_tk(ctx, '(') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }
                new_expression->type_name = type_name(ctx);
                if (new_expression->type_name == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->object.type = make_size_t_type(&ctx->options.platform);

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = ctx->current;

                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (check_sizeof_argument(ctx, new_expression, &new_expression->type_name->type) != 0)
                {
                    // not fatal error
                    // fatal will be if someone need the sizeof at compile time
                    // but we don't have the object set here
                }
                else
                {
                    if (type_is_vla(&new_expression->type_name->abstract_declarator->object.type))
                    {
                        /* not a constant */
                    }
                    else
                    {
                        size_t type_alignof = 0;
                        type_alignof = type_get_alignof(&new_expression->type_name->abstract_declarator->object.type, &ctx->options.platform);

                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_make_size_t(&ctx->options.platform, type_alignof);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }
                    }
                }
            }
            else
            {
                ctx->unevaluated_operand_depth++;
                new_expression->right = unary_expression(ctx, true);
                ctx->unevaluated_operand_depth--;
                if (new_expression->right == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->expression_type = EXPR_UNARY_ALIGNOF_EXPRESSION;
                new_expression->last_token = new_expression->right->last_token;

                if (check_sizeof_argument(ctx, new_expression->right, &new_expression->right->object.type) != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (type_is_vla(&new_expression->right->object.type))
                {
                    /* not a constant */
                }
                else
                {
                    size_t sz = 0;
                    sz = type_get_alignof(&new_expression->right->object.type, &ctx->options.platform);
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_make_size_t(&ctx->options.platform, sz);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_size_t(&ctx->options.platform);
            p_expression_node = new_expression;

        }
        else if (
            ctx->current->type == TK_KEYWORD_IS_LVALUE ||
            ctx->current->type == TK_KEYWORD_IS_OWNER ||
            ctx->current->type == TK_KEYWORD_IS_CONST ||
            ctx->current->type == TK_KEYWORD_IS_POINTER ||
            ctx->current->type == TK_KEYWORD_IS_ARRAY ||
            ctx->current->type == TK_KEYWORD_IS_FUNCTION ||
            ctx->current->type == TK_KEYWORD_IS_ARITHMETIC ||
            ctx->current->type == TK_KEYWORD_IS_SCALAR ||
            ctx->current->type == TK_KEYWORD_IS_FLOATING_POINT ||
            ctx->current->type == TK_KEYWORD_IS_INTEGRAL)
        {

            struct token* traits_token = ctx->current;

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = ctx->current;
            new_expression->expression_type = EXPR_UNARY_TRAITS;

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            struct type* p_type = NULL;
            if (first_of_type_name_ahead(ctx))
            {
                if (parser_match_tk(ctx, '(') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }
                new_expression->type_name = type_name(ctx);
                if (new_expression->type_name == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                if (ctx->current == NULL)
                {

                    unexpected_end_of_file(ctx);

                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = ctx->current;
                if (parser_match_tk(ctx, ')') != 0)
                {
                    expression_delete(new_expression);
                    throw;
                }
                p_type = &new_expression->type_name->abstract_declarator->object.type;
            }
            else
            {

                ctx->unevaluated_operand_depth++;
                new_expression->right = unary_expression(ctx, true);
                ctx->unevaluated_operand_depth--;
                if (new_expression->right == NULL)
                {
                    expression_delete(new_expression);
                    throw;
                }

                p_type = &new_expression->right->object.type;
                
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    expression_delete(new_expression);
                    throw;
                }

                new_expression->last_token = previous_parser_token(ctx->current);
            }

            switch (traits_token->type)
            {
                case TK_KEYWORD_IS_LVALUE:
                    assert(new_expression->right != NULL);
                    new_expression->object = object_make_signed_int(&ctx->options.platform, expression_is_lvalue(new_expression->right)); //lint 35 assert line 6740
                break;

                case TK_KEYWORD_IS_CONST:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_const(p_type));
                break;
                case TK_KEYWORD_IS_OWNER:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_owner(p_type));
                break;

                case TK_KEYWORD_IS_POINTER:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_pointer(p_type));

                break;
                case TK_KEYWORD_IS_FUNCTION:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_function(p_type));

                break;
                case TK_KEYWORD_IS_ARRAY:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_array(p_type));

                break;
                case TK_KEYWORD_IS_ARITHMETIC:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_arithmetic(p_type));

                break;
                case TK_KEYWORD_IS_SCALAR:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_scalar(p_type));

                break;
                case TK_KEYWORD_IS_FLOATING_POINT:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_floating_point(p_type));

                break;
                case TK_KEYWORD_IS_INTEGRAL:
                    new_expression->object = object_make_signed_int(&ctx->options.platform, type_is_integer(p_type));

                break;

                default:
                    assert(false);
                break;
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_int_bool_like();
            p_expression_node = new_expression;
        }
        else // if (is_first_of_primary_expression(ctx, is_discarded))
        {
            p_expression_node = postfix_expression(ctx, is_discarded);
            if (p_expression_node == NULL)
                throw;
        }        
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner cast_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * cast-expression:
    * unary-expression
    * ( type-name ) cast-expression
    *
    */

    struct expression* _Owner p_expression_node = NULL;
    struct storage_class_specifiers* _Owner p_storage_class_specifiers = NULL;
    struct type_name* _Owner p_type_name = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        struct token* open_parenthesis_token = ctx->current;

        if (ctx->current->type == '(')
        {
            /*
            * We cannot detect a unary-expression expression -> postfix-expression -> compound-literal
            * without parsing (type-name) first.
            * ( ...
            */
            struct token* token_ahead = parser_look_ahead(ctx);
            if (token_ahead)
            {
                if (first_of_storage_class_specifier_token(token_ahead))
                {
                    if (parser_match_tk(ctx, '(') != 0)
                        throw;

                    /*
                    * ( static
                    */
                    p_storage_class_specifiers = storage_class_specifiers(ctx);
                    p_type_name = type_name(ctx);
                    if (p_type_name == NULL)
                        throw;
                    if (parser_match_tk(ctx, ')') != 0)
                        throw;
                }
                else if (first_of_type_name_token(ctx /* only to typedef */, token_ahead))
                {
                    if (parser_match_tk(ctx, '(') != 0)
                        throw;
                    /*
                    * ( type-name
                    */
                    p_type_name = type_name(ctx);
                    if (p_type_name == NULL) throw;
                    if (parser_match_tk(ctx, ')') != 0)
                        throw;
                }
            }
        }

        if (p_type_name)
        {
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '{')
            {
                /*
                * ( storage-class-specifier opt type-name ) { ... }
                */
                // Thinking it was a cast expression was a mistake...
                // because the { appeared then it is a compound literal which is a postfix.
                p_expression_node = postfix_expression_compound_func_literal(ctx,
                                                                             p_type_name /* MOVED */,
                                                                             p_storage_class_specifiers /* MOVED */,
                                                                             open_parenthesis_token,
                                                                             is_discarded);

                p_type_name = NULL; /* MOVED */
                p_storage_class_specifiers = NULL; /* MOVED */

                if (p_expression_node == NULL) throw;
            }
            else
            {
                p_expression_node = calloc(1, sizeof * p_expression_node);
                if (p_expression_node == NULL)
                    throw;

                p_expression_node->first_token = open_parenthesis_token;
                p_expression_node->expression_type = EXPR_CAST;
                p_expression_node->type_name = p_type_name; /* MOVED */
                p_type_name = NULL;

                p_expression_node->object.type = type_dup(&p_expression_node->type_name->type);

                if (type_is_function(&p_expression_node->object.type))
                {
                    diagnostic(C_ERROR_UNEXPECTED, ctx, p_expression_node->first_token, NULL,
                               "cannot cast to a function type");
                }
                else if (type_is_array(&p_expression_node->object.type))
                {
                    diagnostic(C_ERROR_UNEXPECTED, ctx, p_expression_node->first_token, NULL,
                               "cannot cast to an array type");
                }

                /* a cast keeps the operand's annotations (see below), writing one is an error */
                /*
                    The written tokens, not the type: inner pointer levels are nullable by
                    default, and a typedef may carry annotations.
                */
                for (struct token* p_cast_token = open_parenthesis_token;
                     p_cast_token != NULL && p_cast_token != ctx->current;
                     p_cast_token = p_cast_token->next)
                {
                    if (p_cast_token->type == TK_KEYWORD_CAKE_OUT ||
                        p_cast_token->type == TK_KEYWORD_CAKE_OWNER ||
                        p_cast_token->type == TK_KEYWORD_CAKE_DTOR ||
                        p_cast_token->type == TK_KEYWORD_CAKE_UNINITIALIZED ||
                        p_cast_token->type == TK_KEYWORD_CAKE_CLEAR ||
                        p_cast_token->type == TK_KEYWORD_CAKE_VIEW ||
                        p_cast_token->type == TK_KEYWORD_CAKE_OPT ||
                        p_cast_token->type == TK_KEYWORD_CAKE_NONNULL)
                    {
                        diagnostic(C_ERROR_ANNOTATION_IN_CAST, ctx, p_cast_token, NULL,
                                   "a cast cannot have ownership or nullability annotations: it keeps those of its operand");
                        /* already reported here: not again as _Opt outside a parameter */
                        for (struct token* p_rest = p_cast_token; p_rest != NULL && p_rest != ctx->current; p_rest = p_rest->next)
                        {
                            if (p_rest->type == TK_KEYWORD_CAKE_OPT)
                            {
                                p_rest->flags |= TK_FLAG_OPT_CHECKED;
                            }
                        }
                        break;
                    }
                }

                if (!is_first_of_unary_expression(ctx))
                {
                    diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "expected an expression, got '%s'", get_diagnostic_token_text(ctx->current));
                }
                else
                {

                    p_expression_node->left = cast_expression(ctx, is_discarded);
                    if (p_expression_node->left == NULL)
                    {
                        expression_delete(p_expression_node);
                        p_expression_node = NULL;
                        throw;
                    }

                    /* abstract struct: the cast is accepted, but warns when the other struct is not listed (upcast or downcast) */
                    if (type_is_pointer(&p_expression_node->object.type) &&
                        type_is_pointer(&p_expression_node->left->object.type))
                    {
                        struct type target_pointed = type_remove_pointer(&p_expression_node->object.type);
                        struct type operand_pointed = type_remove_pointer(&p_expression_node->left->object.type);
                        if (target_pointed.struct_or_union_specifier && operand_pointed.struct_or_union_specifier)
                        {
                            const struct struct_or_union_specifier* p_target_definition = get_struct_or_union_definition(target_pointed.struct_or_union_specifier);
                            const struct struct_or_union_specifier* p_operand_definition = get_struct_or_union_definition(operand_pointed.struct_or_union_specifier);
                            const bool target_is_short = struct_or_union_specifier_is_short(p_target_definition);
                            const bool operand_is_short = struct_or_union_specifier_is_short(p_operand_definition);
                            if ((target_is_short || operand_is_short) && p_target_definition != p_operand_definition &&
                                !short_struct_is_same_list(p_target_definition, p_operand_definition))
                            {
                                const bool is_listed =
                                    (target_is_short && short_struct_has_member(target_pointed.struct_or_union_specifier, operand_pointed.struct_or_union_specifier)) ||
                                    (operand_is_short && short_struct_has_member(operand_pointed.struct_or_union_specifier, target_pointed.struct_or_union_specifier));
                                if (!is_listed)
                                {
                                    struct osstream ss_target = { 0 };
                                    struct osstream ss_operand = { 0 };
                                    print_type_no_names(&ss_target, &p_expression_node->object.type, &ctx->options.platform);
                                    print_type_no_names(&ss_operand, &p_expression_node->left->object.type, &ctx->options.platform);
                                    diagnostic(W_SHORT_STRUCT_CAST, ctx, p_expression_node->first_token, NULL,
                                               "cast from '%s' to '%s': the struct is not listed in the abstract struct",
                                               empty_if_null(ss_operand.c_str), empty_if_null(ss_target.c_str));
                                    ss_close(&ss_target);
                                    ss_close(&ss_operand);
                                }
                            }
                        }
                        type_destroy(&operand_pointed);
                        type_destroy(&target_pointed);
                    }

                    if (type_is_void(&p_expression_node->left->object.type) &&
                        !type_is_void(&p_expression_node->object.type))
                    {
                        diagnostic(C_ERROR_UNEXPECTED,
                                   ctx,
                                   p_expression_node->first_token,
                            NULL,
                                   "cannot cast a void expression to a non-void type");
                    }
                    else if (!type_is_void(&p_expression_node->object.type) &&
                        !type_is_scalar(&p_expression_node->object.type))
                    {
                        {
                            struct osstream ss = { 0 };
                            print_type_no_names(&ss, &p_expression_node->object.type, &ctx->options.platform);
                            diagnostic(C_ERROR_CAST_TO_NON_SCALAR_TYPE, ctx, p_expression_node->first_token, NULL, "cannot cast to '%s' because it is not a scalar type", ss.c_str ? ss.c_str : "");
                            ss_close(&ss);
                        }
                    }
                    else if (!type_is_void(&p_expression_node->object.type) &&
                        !type_is_void(&p_expression_node->left->object.type) &&
                        !type_is_array(&p_expression_node->left->object.type) &&
                        !type_is_function(&p_expression_node->left->object.type) &&
                        !type_is_scalar(&p_expression_node->left->object.type))
                    {
                        /* array and function operands decay to pointer, like any other unary-expression use */
                        diagnostic(C_ERROR_CAST_TO_NON_SCALAR_TYPE,
                                   ctx,
                                   p_expression_node->first_token,
                            NULL,
                                   "operand of cast expression must have scalar type");
                    }
                    else if (type_is_floating_point(&p_expression_node->object.type) &&
                        type_is_pointer(&p_expression_node->left->object.type))
                    {
                        diagnostic(C_ERROR_POINTER_TO_FLOATING_TYPE,
                                   ctx,
                                   p_expression_node->first_token,
                            NULL,
                                   "pointer type cannot be converted to any floating type");
                    }
                    else if (type_is_pointer(&p_expression_node->object.type) &&
                        type_is_floating_point(&p_expression_node->left->object.type))
                    {
                        diagnostic(C_ERROR_FLOATING_TYPE_TO_POINTER,
                                   ctx,
                                   p_expression_node->first_token,
                            NULL,
                                   "a floating type cannot be converted to any pointer type");
                    }
                    else if (type_is_nullptr_t(&p_expression_node->left->object.type))
                    {
                        if (type_is_void(&p_expression_node->object.type) ||
                            type_is_bool(&p_expression_node->object.type) ||
                            type_is_pointer(&p_expression_node->object.type))
                        {
                            /*
                            * The type nullptr_t shall not be converted to any type other than
                            * void, bool or a pointer type
                            */
                        }
                        else
                        {
                            {
                                struct osstream ss = { 0 };
                                print_type_no_names(&ss, &p_expression_node->object.type, &ctx->options.platform);
                                diagnostic(C_ERROR_NULLPTR_CAST_ERROR, ctx, p_expression_node->first_token, NULL, "cannot cast nullptr_t to '%s'", ss.c_str ? ss.c_str : "");
                                ss_close(&ss);
                            }
                        }
                    }
                    else if (type_is_nullptr_t(&p_expression_node->object.type))
                    {
                        /*
                        * If the target type is nullptr_t, the cast expression shall
                        * be a null pointer constant or have type nullptr_t.
                        */

                        if (expression_is_null_pointer_constant(p_expression_node->left) ||
                            type_is_nullptr_t(&p_expression_node->left->object.type))
                        {
                            // ok
                        }
                        else
                        {
                            {
                                struct osstream ss = { 0 };
                                print_type_no_names(&ss, &p_expression_node->left->object.type, &ctx->options.platform);
                                const struct marker expr_marker = expression_to_marker(p_expression_node->left);
                                diagnostic(C_ERROR_NULLPTR_CAST_ERROR, ctx, NULL, &expr_marker, "cannot cast '%s' to nullptr_t", ss.c_str ? ss.c_str : "");
                                ss_close(&ss);
                            }
                        }
                    }

                    type_destroy(&p_expression_node->object.type);
                    p_expression_node->object.type = make_type_using_declarator(ctx, p_expression_node->type_name->abstract_declarator);

                    /*
                        A cast changes the type only: `(void*)p` keeps p's _Owner and nullability.
                        const is not kept, removing it is a normal use of a cast.
                    */
                    if (type_is_pointer(&p_expression_node->object.type) &&
                        type_is_pointer(&p_expression_node->left->object.type))
                    {
                        const struct type* p_operand_type = &p_expression_node->left->object.type;
                        p_expression_node->object.type.type_qualifier_flags |=
                            p_operand_type->type_qualifier_flags &
                            (TYPE_QUALIFIER_CAKE_OPT | TYPE_QUALIFIER_CAKE_NONNULL | TYPE_QUALIFIER_CAKE_OWNER);
                        if (p_operand_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER)
                        {
                            /* still a temporary: `int* p = (int*)malloc(1)` loses the ownership */
                            p_expression_node->object.type.storage_class_specifier_flags |=
                                p_operand_type->storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN;
                        }
                    }

                    if (type_is_same(&p_expression_node->object.type, &p_expression_node->left->object.type, true))
                    {
                        if (p_expression_node->first_token->flags & TK_FLAG_MACRO_EXPANDED)
                        {
                            /*
                            * not a warning when used inside macros
                            */
                        }
                        else
                        {
                            /*
                            * if any level of any side comes from a typedef, no warning:
                            * the types may be the same only on this target
                            */
                            const struct expression* p_operand = skip_parenthesis(p_expression_node->left);

                            /*
                            * enum to or from an integer: the base type of the enum is not fixed
                            * and `A | B` holds more than the enumerators.
                            */
                            const bool enum_conversion =
                                (type_is_enum(&p_expression_node->object.type) && !type_is_enumerator(&p_expression_node->object.type)) !=
                                (type_is_enum(&p_operand->object.type) && !type_is_enumerator(&p_operand->object.type));

                            /* the type of a computed value depends on the promotions of the target */
                            const bool computed_value =
                                !type_is_pointer(&p_expression_node->object.type) &&
                                p_operand->expression_type != EXPR_PRIMARY_DECLARATOR &&
                                p_operand->expression_type != EXPR_POSTFIX_FUNCTION_CALL &&
                                p_operand->expression_type != EXPR_POSTFIX_ARRAY &&
                                p_operand->expression_type != EXPR_POSTFIX_DOT &&
                                p_operand->expression_type != EXPR_POSTFIX_ARROW &&
                                p_operand->expression_type != EXPR_UNARY_CONTENT;

                            /* reached through const: the cast says it is intended (warning 120) */
                            if (!type_is_void(&p_expression_node->object.type) && /* (void)f(); */
                                !enum_conversion &&
                                !computed_value &&
                                pointer_value_reached_through_const(p_operand) == NULL &&
                                !type_is_vm(&p_expression_node->object.type) && /* int (*)[n] and int (*)[4] are compatible, not the same */
                                !type_is_vm(&p_expression_node->left->object.type) &&
                                !type_has_typedef(&p_expression_node->object.type) &&
                                !type_has_typedef(&p_expression_node->left->object.type))
                            {
                                diagnostic(W_CAST_TO_SAME_TYPE,
                                           ctx,
                                           p_expression_node->first_token,
                                           NULL,
                                           "casting to the same type");
                            }
                        }
                    }

                    if (!is_discarded &&
                        object_has_constant_value(&p_expression_node->left->object))
                    {
                        enum object_type vt = type_to_object_type(&p_expression_node->object.type, &ctx->options.platform);
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &p_expression_node->object.type);
                            object_destroy(&p_expression_node->object);
                            if (type_is_bool(&t))
                            {
                                /*
                                    6.3.1.2: any nonzero value converts to 1, it is
                                    not a truncation to the bool storage type
                                */
                                p_expression_node->object = object_make_bool(&ctx->options.platform, !object_is_zero(&p_expression_node->left->object));
                            }
                            else
                            {
                                p_expression_node->object = object_cast(&ctx->options.platform, vt, &p_expression_node->left->object);
                            }
                            type_swap(&p_expression_node->object.type, &t);
                            type_destroy(&t);
                        }
                    }

                    p_expression_node->object.type.storage_class_specifier_flags =
                        p_expression_node->left->object.type.storage_class_specifier_flags;
                }
            }
        }
        else if (is_first_of_unary_expression(ctx))
        {
            p_expression_node = unary_expression(ctx, is_discarded);
            if (p_expression_node == NULL) throw;
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "expected an expression, got '%s'", get_diagnostic_token_text(ctx->current));
            assert(p_expression_node == NULL);
            throw;
        }

        
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_expression_node->last_token = previous_parser_token(ctx->current);
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    type_name_delete(p_type_name);
    storage_class_specifiers_delete(p_storage_class_specifiers);

    return p_expression_node;
}

struct expression* _Owner multiplicative_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * multiplicative-expression:
    * cast-expression
    * multiplicative-expression * cast-expression
    * multiplicative-expression / cast-expression
    * multiplicative-expression % cast-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = cast_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
        {
            throw;
        }

        while (ctx->current != NULL &&
            (ctx->current->type == '*' ||
                ctx->current->type == '/' ||
                ctx->current->type == '%'))
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
            {
                expression_delete(p_expression_node);
                p_expression_node = NULL;
                throw;
            }

            new_expression->first_token = ctx->current;
            const enum token_type op = ctx->current->type;
            const struct token* const op_tok_mul = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_mul, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            switch (op)
            {
                case '*':
                    new_expression->expression_type = EXPR_MULTIPLICATIVE_MULT;
                break;
                case '/':
                    new_expression->expression_type = EXPR_MULTIPLICATIVE_DIV;
                break;
                case '%':
                    new_expression->expression_type = EXPR_MULTIPLICATIVE_MOD;
                break;
                default:
                    assert(false);
                break;
            }

            new_expression->left = p_expression_node;
            p_expression_node = NULL; // MOVED

            new_expression->right = cast_expression(ctx, is_discarded);

            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }
            new_expression->last_token = new_expression->right->last_token;

            if (op == '%')
            {
                /* The operands of the % operator shall have integer type */
                if (!type_is_integer(&new_expression->left->object.type))
                {
                    diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER,
                               ctx,
                               new_expression->left->first_token,
                        NULL,
                               "left operand must have integer type");
                }

                if (!type_is_integer(&new_expression->right->object.type))
                {
                    diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER,
                               ctx,
                               new_expression->right->first_token,
                        NULL,
                               "right operand must have integer type");
                }
            }
            else
            {
                /* Each of the operands shall have arithmetic type */
                if (!type_is_arithmetic(&new_expression->left->object.type))
                {
                    diagnostic(C_ERROR_LEFT_IS_NOT_ARITHMETIC,
                               ctx,
                               new_expression->left->first_token,
                               NULL,
                               "left operand must have arithmetic type");
                }

                if (!type_is_arithmetic(&new_expression->right->object.type))
                {
                    diagnostic(C_ERROR_RIGHT_IS_NOT_ARITHMETIC,
                               ctx,
                               new_expression->right->first_token,
                               NULL,
                               "right operand must have arithmetic type");
                }
            }
            new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

            if (!is_discarded)
            {
                if (object_has_constant_value(&new_expression->left->object) &&
                    object_has_constant_value(&new_expression->right->object))
                {
                    const struct marker m =
                    {
                        .p_token_begin = new_expression->left->first_token,
                        .p_token_end = new_expression->right->last_token
                    };

                    if (op == '*')
                    {
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_mul(&ctx->options.platform,
                                                            &new_expression->left->object,
                                                            &new_expression->right->object,
                                                            warning_message);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }

                        if (warning_message[0] != '\0')
                        {
                            diagnostic(W_INTEGER_OVERFLOW,
                                       ctx,
                                NULL,
                                       &m,
                                       "%s",
                                       warning_message);
                        }
                    }
                    else if (op == '/')
                    {
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_div(&ctx->options.platform,
                                                            &new_expression->left->object,
                                                            &new_expression->right->object,
                                                            warning_message);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }

                        if (warning_message[0] != '\0')
                        {
                            diagnostic(W_DIVISION_BY_ZERO,
                                       ctx,
                                NULL,
                                       &m,
                                       "%s",
                                       warning_message);
                        }
                    }
                    else if (op == '%')
                    {
                        {
                            /* the value is built without a type; keep the one already computed */
                            struct type t = { 0 };
                            type_swap(&t, &new_expression->object.type);
                            object_destroy(&new_expression->object);
                            new_expression->object = object_mod(&ctx->options.platform,
                                                            &new_expression->left->object,
                                                            &new_expression->right->object,
                                                            warning_message);
                            type_swap(&new_expression->object.type, &t);
                            type_destroy(&t);
                        }

                        if (warning_message[0] != '\0')
                        {
                            diagnostic(W_DIVISION_BY_ZERO,
                                       ctx,
                                NULL,
                                       &m,
                                       "%s",
                                       warning_message);
                        }
                    }
                }
            }

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }
    return p_expression_node;
}

struct expression* _Owner additive_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * additive-expression:
    * multiplicative-expression
    * additive-expression + multiplicative-expression
    * additive-expression - multiplicative-expression
    */

    struct expression* _Owner p_expression_node = NULL;

    try
    {
        p_expression_node = multiplicative_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
        {
            throw;
        }

        while (ctx->current != NULL &&
            (ctx->current->type == '+' ||
                ctx->current->type == '-'))
        {
            struct token* operator_position = ctx->current;

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
            {
                diagnostic(C_ERROR_OUT_OF_MEM, ctx, ctx->current, NULL, "out of mem");
                throw;
            }

            /*
                first_token must be the LEFT operand's first token, not the
                operator: otherwise serializing the expression (e.g. for the
                "possible null pointer" message) starts at '+' and drops the
                left operand -- reporting `+2` instead of `p + 2`.
            */
            new_expression->first_token = p_expression_node->first_token;

            enum token_type op = ctx->current->type;
            check_binary_operator_space_style(ctx, operator_position, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = multiplicative_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;


            if (!type_is_scalar_decay(&new_expression->left->object.type))
            {
                diagnostic(C_ERROR_LEFT_IS_NOT_SCALAR, ctx, operator_position, NULL, "left operand must have scalar type");
            }

            if (!type_is_scalar_decay(&new_expression->right->object.type))
            {
                diagnostic(C_ERROR_RIGHT_IS_NOT_SCALAR, ctx, operator_position, NULL, "right operand must have scalar type");
            }

            const bool b_left_is_arithmetic = type_is_arithmetic(&new_expression->left->object.type);
            const bool b_right_is_arithmetic = type_is_arithmetic(&new_expression->right->object.type);

            const enum type_category left_category = type_get_category(&new_expression->left->object.type);
            const enum type_category right_category = type_get_category(&new_expression->right->object.type);

            if (op == '+')
            {
                new_expression->expression_type = EXPR_ADDITIVE_PLUS;

                /*
                * For addition, either both operands shall have arithmetic type,
                * or one operand shall be a pointer to a complete object type and
                * the other shall have integer type. (Incrementing is equivalent to adding 1.)
                */
                if (b_left_is_arithmetic && b_right_is_arithmetic)
                {
                    new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

                    if (!is_discarded)
                    {
                        if (object_has_constant_value(&new_expression->left->object) &&
                            object_has_constant_value(&new_expression->right->object))
                        {
                            const struct marker m =
                            {
                                .p_token_begin = new_expression->left->first_token,
                                .p_token_end = new_expression->right->last_token
                            };

                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_add(&ctx->options.platform,
                                                                &new_expression->left->object,
                                                                &new_expression->right->object,
                                                                warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }

                            if (warning_message[0] != '\0')
                            {
                                diagnostic(W_INTEGER_OVERFLOW,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }
                        }
                    }
                }
                else
                {
                    if (left_category == TYPE_CATEGORY_POINTER || left_category == TYPE_CATEGORY_ARRAY /* || left_category == TYPE_CATEGORY_FUNCTION */)
                    {
                        if (type_is_integer(&new_expression->right->object.type))
                        {
                            check_pointer_arithmetic_operand(ctx, &new_expression->left->object.type, new_expression->left->first_token);
                            if (left_category == TYPE_CATEGORY_ARRAY)
                            {
                                struct type t = get_array_item_type(&new_expression->left->object.type);
                                new_expression->object.type = type_add_pointer(&t);
                                // new_expression->type.type_qualifier_flags |= not_nu;
                                type_destroy(&t);
                            }
                            else
                            {
                                new_expression->object.type = type_dup(&new_expression->left->object.type);
                            }
                        }
                        else
                        {
                            diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                        }
                    }
                    else if (right_category == TYPE_CATEGORY_POINTER || right_category == TYPE_CATEGORY_ARRAY /* || right_category == TYPE_CATEGORY_FUNCTION */)
                    {
                        if (type_is_integer(&new_expression->left->object.type))
                        {
                            check_pointer_arithmetic_operand(ctx, &new_expression->right->object.type, new_expression->right->first_token);
                            if (right_category == TYPE_CATEGORY_ARRAY)
                            {
                                new_expression->object.type = get_array_item_type(&new_expression->right->object.type);
                            }
                            else
                            {
                                new_expression->object.type = type_dup(&new_expression->right->object.type);
                            }
                        }
                        else
                        {
                            diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "left operand must have integer type");
                        }
                    }
                    else
                    {
                        {
                            struct osstream ss_a = { 0 };
                            struct osstream ss_b = { 0 };
                            print_type_no_names(&ss_a, &new_expression->left->object.type, &ctx->options.platform);
                            print_type_no_names(&ss_b, &new_expression->right->object.type, &ctx->options.platform);
                            if (type_is_empty(&new_expression->left->object.type) || type_is_empty(&new_expression->right->object.type))
                                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "invalid operands to binary '+'");
                            else
                                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "invalid operands to binary '+' ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                            ss_close(&ss_a);
                            ss_close(&ss_b);
                        }
                    }
                }
            }
            else if (op == '-')
            {
                new_expression->expression_type = EXPR_ADDITIVE_MINUS;

                /*
                * For subtraction, one of the following shall hold:
                * — both operands have arithmetic type;
                * — both operands are pointers to qualified or unqualified versions of compatible complete object
                * types; or
                * — the left operand is a pointer to a complete object type and the right operand has integer type.
                * (Decrementing is equivalent to subtracting 1.)
                */
                if (b_left_is_arithmetic && b_right_is_arithmetic)
                {
                    new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

                    if (!is_discarded)
                    {

                        if (object_has_constant_value(&new_expression->left->object) &&
                            object_has_constant_value(&new_expression->right->object))
                        {
                            const struct marker m =
                            {
                                .p_token_begin = new_expression->left->first_token,
                                .p_token_end = new_expression->right->last_token
                            };

                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_sub(&ctx->options.platform,
                                                                &new_expression->left->object,
                                                                &new_expression->right->object,
                                                                warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }

                            if (warning_message[0] != '\0')
                            {
                                diagnostic(W_INTEGER_OVERFLOW,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }
                        }
                    }
                }
                else
                {
                    if (left_category == TYPE_CATEGORY_POINTER || left_category == TYPE_CATEGORY_ARRAY)
                    {
                        if (right_category == TYPE_CATEGORY_POINTER || right_category == TYPE_CATEGORY_ARRAY)
                        {
                            // — both operands are pointers to qualified or unqualified versions of compatible complete object
                            // types;
                            struct type t1 = type_lvalue_conversion(&new_expression->left->object.type, &ctx->options.platform);
                            struct type t2 = type_lvalue_conversion(&new_expression->right->object.type, &ctx->options.platform);
                            check_pointer_arithmetic_operand(ctx, &t1, new_expression->left->first_token);

                            if (!type_is_same(&t1, &t2, false))
                            {
                                {
                                    struct osstream ss_a = { 0 };
                                    struct osstream ss_b = { 0 };
                                    print_type_no_names(&ss_a, &t1, &ctx->options.platform);
                                    print_type_no_names(&ss_b, &t2, &ctx->options.platform);
                                    diagnostic(C_ERROR_INCOMPATIBLE_POINTER_TYPES, ctx, ctx->current, NULL, "incompatible pointer types in subtraction ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                                    ss_close(&ss_a);
                                    ss_close(&ss_b);
                                }
                            }

                            new_expression->object.type = type_make_ptrdiff_t(&ctx->options.platform);
                            type_destroy(&t1);
                            type_destroy(&t2);
                        }
                        else
                        {
                            if (type_is_integer(&new_expression->right->object.type))
                            {
                                // - the left operand is a pointer to a complete object typeand the right operand has integer type.
                                check_pointer_arithmetic_operand(ctx, &new_expression->left->object.type, new_expression->left->first_token);
                                new_expression->object.type = type_dup(&new_expression->left->object.type);
                            }
                            else
                            {
                                diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                            }
                        }
                    }
                    else
                    {
                        {
                            struct osstream ss_a = { 0 };
                            struct osstream ss_b = { 0 };
                            print_type_no_names(&ss_a, &new_expression->left->object.type, &ctx->options.platform);
                            print_type_no_names(&ss_b, &new_expression->right->object.type, &ctx->options.platform);
                            if (type_is_empty(&new_expression->left->object.type) || type_is_empty(&new_expression->right->object.type))
                                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "invalid operands to binary '-'");
                            else
                                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "invalid operands to binary '-' ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                            ss_close(&ss_a);
                            ss_close(&ss_b);
                        }
                    }
                }
            }

            p_expression_node = new_expression;
            new_expression = NULL; /* MOVED */
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner shift_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * shift-expression:
    * additive-expression
    * shift-expression << additive-expression
    * shift-expression >> additive-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = additive_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '>>' ||
                ctx->current->type == '<<'))
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL) throw;

            new_expression->first_token = p_expression_node->first_token;

            enum token_type op = ctx->current->type;
            const struct token* const op_tok_shift = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_shift, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                new_expression = NULL;
                throw;
            }

            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = additive_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;

            if (op == '>>')
            {
                new_expression->expression_type = EXPR_SHIFT_RIGHT;
            }
            else if (op == '<<')
            {
                new_expression->expression_type = EXPR_SHIFT_LEFT;
            }

            /*
              6.5.7: the integer promotions are performed on each of the
              operands and the type of the result is that of the promoted
              left operand. Enumerations are converted to their underlying type first.
            */
            if (type_is_enum(&new_expression->left->object.type) && !type_is_enumerator(&new_expression->left->object.type))
            {
                new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->left->object.type, &ctx->options.platform);
            }
            else
            {
                new_expression->object.type = type_dup(&new_expression->left->object.type);
                type_integer_promotion(&new_expression->object.type);
            }

            /* Each of the operands shall have integer type */
            if (!type_is_integer(&new_expression->left->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "left operand must have integer type");
                throw;
            }

            if (!type_is_integer(&new_expression->right->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                throw;
            }

            if (object_has_constant_value(&new_expression->left->object) &&
                object_has_constant_value(&new_expression->right->object))
            {

                if (op == '<<')
                {
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_shift_left(&ctx->options.platform,
                                                               &new_expression->left->object,
                                                               &new_expression->right->object, warning_message);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }
                else
                {
                    {
                        /* the value is built without a type; keep the one already computed */
                        struct type t = { 0 };
                        type_swap(&t, &new_expression->object.type);
                        object_destroy(&new_expression->object);
                        new_expression->object = object_shift_right(&ctx->options.platform,
                                                                &new_expression->left->object,
                                                                &new_expression->right->object, warning_message);
                        type_swap(&new_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }
            }

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

static void check_comparison(const struct parser_ctx* ctx,
                             const struct expression* p_a_expression,
                             const struct expression* p_b_expression,
                             const struct token* op_token)
{
    /* unsigned_expr < 0 is always false; unsigned_expr >= 0 is always true */
    if (type_is_unsigned_integer(&p_a_expression->object.type) && expression_is_zero(p_b_expression))
    {
        if (op_token->type == '<')
        {
            diagnostic(W_CONDITIONAL_IS_CONSTANT,
                       ctx,
                       op_token, NULL,
                       "comparison of unsigned expression < 0 is always false");
        }
        else if (op_token->type == '>=')
        {
            diagnostic(W_CONDITIONAL_IS_CONSTANT,
                       ctx,
                       op_token, NULL,
                       "comparison of unsigned expression >= 0 is always true");
        }
    }

    /* 0 > unsigned_expr is always false; 0 <= unsigned_expr is always true */
    if (type_is_unsigned_integer(&p_b_expression->object.type) && expression_is_zero(p_a_expression))
    {
        if (op_token->type == '>')
        {
            diagnostic(W_CONDITIONAL_IS_CONSTANT,
                       ctx,
                       op_token, NULL,
                       "comparison 0 > unsigned expression is always false");
        }
        else if (op_token->type == '<=')
        {
            diagnostic(W_CONDITIONAL_IS_CONSTANT,
                       ctx,
                       op_token, NULL,
                       "comparison 0 <= unsigned expression is always true");
        }
    }

    bool equal_not_equal =
        op_token->type == '!=' ||
        op_token->type == '==';

    /* C23 6.5.8: relational operators do not accept nullptr_t */
    if (!equal_not_equal &&
        (type_is_nullptr_t(&p_a_expression->object.type) ||
         type_is_nullptr_t(&p_b_expression->object.type)))
    {
        diagnostic(C_ERROR_NULLPTR_COMPARISON,
                   ctx,
                   op_token, NULL,
                   "relational comparison with operand of type 'nullptr_t'");
        return;
    }

    /* arrays and functions are compared as pointers */
    struct type a_type = type_lvalue_conversion(&p_a_expression->object.type, &ctx->options.platform);
    struct type b_type = type_lvalue_conversion(&p_b_expression->object.type, &ctx->options.platform);
    struct type* p_a_type = &a_type;
    struct type* p_b_type = &b_type;

    /*
    * Equality operators (6.5.10)
    * One of the following shall hold:
    * — both operands have arithmetic type;
    * — both operands are pointers to qualified or unqualified versions of compatible types;
    * — one operand is a pointer to an object type and the other is a pointer to a qualified or unqualified
    * version of void; or
    * — one operand is a pointer and the other is a null pointer constant.
    *
    * Relational operators (6.5.9)
    * One of the following shall hold:
    * — both operands have real type;
    * — both operands are pointers to qualified or unqualified versions of compatible object types.
    */
    if (type_is_arithmetic(p_a_type) && type_is_arithmetic(p_b_type))
    {
        /* both operands have arithmetic type - ok */
#if 0   /*too much warnings*/
        if (type_is_enum(p_a_type) != type_is_enum(p_b_type) &&
            p_a_expression->expression_type != EXPR_PRIMARY_CHAR_LITERAL &&
            p_b_expression->expression_type != EXPR_PRIMARY_CHAR_LITERAL)
        {
            /* enum compared against a plain int/bool, e.g. `color == 3` */
            diagnostic(W_INT_TO_ENUM_CONVERSION,
                ctx,
                op_token, NULL,
                "comparison between enum and non-enum type");
        }
#endif 
    }
    else if (type_is_pointer(p_a_type) && type_is_pointer(p_b_type))
    {
        if (type_is_void_ptr(p_a_type) || type_is_void_ptr(p_b_type))
        {
            /* one operand is a pointer to void - ok (only valid for == / !=, but accepted here) */
        }
        else if (!type_is_same(p_a_type, p_b_type, false))
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
            print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
            diagnostic(C_ERROR_INCOMPATIBLE_TYPES,
                       ctx,
                       op_token, NULL,
                       "comparison of distinct pointer types ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
            ss_close(&ss_a);
            ss_close(&ss_b);
        }
    }
    else if (type_is_pointer(p_a_type) && !type_is_pointer(p_b_type))
    {
        if (equal_not_equal && expression_is_null_pointer_constant(p_b_expression))
        {
            /* p == 0 - ok */
        }
        else
        {
            {
                struct osstream ss_a = { 0 };
                struct osstream ss_b = { 0 };
                print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
                print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
                diagnostic(W_ENUN_CONVERSION, ctx, op_token, NULL, "comparison between pointer and non-pointer ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                ss_close(&ss_a);
                ss_close(&ss_b);
            }
        }
    }
    else if (!type_is_pointer(p_a_type) && type_is_pointer(p_b_type))
    {
        if (equal_not_equal && expression_is_null_pointer_constant(p_a_expression))
        {
            /* 0 == p - ok */
        }
        else
        {
            {
                struct osstream ss_a = { 0 };
                struct osstream ss_b = { 0 };
                print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
                print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
                diagnostic(W_ENUN_CONVERSION, ctx, op_token, NULL, "comparison between pointer and non-pointer ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                ss_close(&ss_a);
                ss_close(&ss_b);
            }
        }
    }
    else if (type_is_nullptr_t(p_a_type) != type_is_nullptr_t(p_b_type))
    {
        /* nullptr_t only compares with nullptr_t, a pointer type, or a null pointer constant */
        if (!equal_not_equal ||
            !(type_is_nullptr_t(p_a_type) ?
                expression_is_null_pointer_constant(p_b_expression) :
                expression_is_null_pointer_constant(p_a_expression)))
        {
            diagnostic(C_ERROR_NULLPTR_COMPARISON,
                       ctx,
                       op_token, NULL,
                       "both operands to comparison must have type 'nullptr_t' or a pointer type");
        }
    }

    if (type_is_bool(p_a_type) &&
        !(type_is_bool(p_b_type) || type_is_essential_bool(p_b_type)))
    {
        if (equal_not_equal && (object_is_zero(&p_b_expression->object) ||
            object_is_one(&p_b_expression->object)))
        {
            /* no warning when comparing == 0, == 1, != 0, != 1 */
        }
        else
        {
            diagnostic(W_BOOL_COMPARISON,
                       ctx,
                       op_token, NULL,
                       "comparison between bool and non-bool");
        }
    }

    if (type_is_bool(p_b_type) &&
        !(type_is_bool(p_a_type) || type_is_essential_bool(p_a_type))
        )
    {
        if (equal_not_equal &&
            (object_is_zero(&p_a_expression->object) ||
                object_is_one(&p_a_expression->object)))
        {
            /* no warning when comparing == 0, == 1, != 0, != 1 */
        }
        else
        {
            diagnostic(W_BOOL_COMPARISON,
                       ctx,
                       op_token, NULL,
                       "comparison between bool and non-bool");
        }
    }

    if (equal_not_equal &&
        (p_a_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL ||
         p_b_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL))
    {
        diagnostic(W_STRING_LITERAL_COMPARISON,
                   ctx,
                   op_token, NULL,
                   "logical operation on address of string constant");
    }

    check_diferent_enuns(ctx,
                         op_token,
                         p_a_expression,
                         p_b_expression,
                         "comparing different enums.");

    type_destroy(&a_type);
    type_destroy(&b_type);
}

struct expression* _Owner relational_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * relational-expression:
    * shift-expression
    * relational-expression < shift-expression
    * relational-expression > shift-expression
    * relational-expression <= shift-expression
    * relational-expression >= shift-expression
    */

    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = shift_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '>' ||
                ctx->current->type == '<' ||
                ctx->current->type == '>=' ||
                ctx->current->type == '<='))
        {
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
            {
                throw;
            }
            new_expression->first_token = p_expression_node->first_token;
            struct token* optk = ctx->current;
            enum token_type op = ctx->current->type;
            check_binary_operator_space_style(ctx, optk, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = shift_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            check_comparison(ctx, new_expression->left, new_expression->right, optk);

            if (op == '>')
            {
                new_expression->expression_type = EXPR_RELATIONAL_BIGGER_THAN;
            }
            else if (op == '<')
            {
                new_expression->expression_type = EXPR_RELATIONAL_LESS_THAN;
            }
            else if (op == '>=')
            {
                new_expression->expression_type = EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN;
            }
            else if (op == '<=')
            {
                new_expression->expression_type = EXPR_RELATIONAL_LESS_OR_EQUAL_THAN;
            }

            /* Each of the operands shall have arithmetic type */
            if (type_is_arithmetic(&new_expression->left->object.type) &&
                type_is_arithmetic(&new_expression->right->object.type))
            {
                new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

                if (!is_discarded)
                {
                    if (object_has_constant_value(&new_expression->left->object) &&
                        object_has_constant_value(&new_expression->right->object))
                    {

                        const struct marker m =
                        {
                            .p_token_begin = new_expression->left->first_token,
                            .p_token_end = new_expression->right->last_token
                        };

                        enum diagnostic_id warning_id = W_LOCATION;

                        if (op == '>=')
                        {
                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_greater_than_or_equal(&ctx->options.platform,
                                                                                  &new_expression->left->object,
                                                                                  &new_expression->right->object,
                                                                                  warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }
                            warning_id = W_INTEGER_OVERFLOW;
                            if (warning_message[0] != '\0')
                            {
                                diagnostic(warning_id,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }

                        }
                        else if (op == '<=')
                        {
                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_smaller_than_or_equal(&ctx->options.platform,
                                                                                  &new_expression->left->object,
                                                                                  &new_expression->right->object,
                                                                                  warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }
                            warning_id = W_INTEGER_OVERFLOW;
                            if (warning_message[0] != '\0')
                            {
                                diagnostic(warning_id,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }

                        }
                        else if (op == '>')
                        {
                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_greater_than(&ctx->options.platform,
                                                                         &new_expression->left->object,
                                                                         &new_expression->right->object,
                                                                         warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }
                            warning_id = W_INTEGER_OVERFLOW;
                            if (warning_message[0] != '\0')
                            {
                                diagnostic(warning_id,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }

                        }
                        else if (op == '<')
                        {
                            {
                                /* the value is built without a type; keep the one already computed */
                                struct type t = { 0 };
                                type_swap(&t, &new_expression->object.type);
                                object_destroy(&new_expression->object);
                                new_expression->object = object_smaller_than(&ctx->options.platform,
                                                                         &new_expression->left->object,
                                                                         &new_expression->right->object,
                                                                         warning_message);
                                type_swap(&new_expression->object.type, &t);
                                type_destroy(&t);
                            }
                            warning_id = W_INTEGER_OVERFLOW;
                            if (warning_message[0] != '\0')
                            {
                                diagnostic(warning_id,
                                           ctx,
                                    NULL,
                                           &m,
                                           "%s",
                                           warning_message);
                            }

                        }

                    }
                }
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_int_bool_like();

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

void check_diferent_enuns(const struct parser_ctx* ctx,
                          const struct token* operator_token,
                          const struct expression* left,
                          const struct expression* right,
                          const char* message)
{
    if (left->object.type.type_specifier_flags & TYPE_SPECIFIER_ENUM &&
        right->object.type.type_specifier_flags & TYPE_SPECIFIER_ENUM)
    {
        assert(left->object.type.enum_specifier);
        assert(right->object.type.enum_specifier);

        if (!enum_specifier_is_same_type(left->object.type.enum_specifier,
                                         right->object.type.enum_specifier)) //lint 35 35 assert line 8230, 8231
        {
            assert(left->object.type.enum_specifier != NULL);
            assert(right->object.type.enum_specifier != NULL);

            const char* lefttag = "";
            if (left->object.type.enum_specifier->tag_token) //lint 33 assert line 8236
                lefttag = left->object.type.enum_specifier->tag_token->lexeme; //lint 33 assert line 8236

            const char* righttag = "";
            if (right->object.type.enum_specifier->tag_token) //lint 33 assert line 8237
                righttag = right->object.type.enum_specifier->tag_token->lexeme; //lint 33 assert line 8237

            char finalmessage[200] = { 0 };
            snprintf(finalmessage,
                     sizeof finalmessage,
                     "%s (enum %s, enum %s)",
                     message,
                     lefttag,
                     righttag);

            diagnostic(W_ENUN_CONVERSION,
                       ctx,
                       operator_token, NULL,
                       finalmessage,
                       lefttag,
                       righttag);
        }
    }
}

struct expression* _Owner equality_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * equality-expression:
    * relational-expression
    * equality-expression == relational-expression
    * equality-expression != relational-expression
    */
    /*
    * Equality operators
    * One of the following shall hold:
    * — both operands have arithmetic type;
    * — both operands are pointers to qualified or unqualified versions of compatible types;
    * — one operand is a pointer to an object type and the other is a pointer to a qualified or unqualified
    * version of void; or
    * — one operand is a pointer and the other is a null pointer constant.
    */
    struct expression* _Owner p_expression_node = NULL;

    try
    {
        p_expression_node = relational_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '==' ||
                ctx->current->type == '!='))
        {
            struct token* p_token_operator = ctx->current;
            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            /*
                Left operand's first token, not the operator -- same reason
                spelled out at the additive_expression call site: serializing
                from the operator drops the left operand, so a flow3 branch
                note reads "(=='?')" instead of
                "(ctx->current->type == '?')".
            */
            new_expression->first_token = p_expression_node->first_token;

            struct token* operator_token = ctx->current;
            check_binary_operator_space_style(ctx, operator_token, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            if (operator_token->type == '==')
                new_expression->expression_type = EXPR_EQUALITY_EQUAL;
            else
                new_expression->expression_type = EXPR_EQUALITY_NOT_EQUAL;

            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = relational_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(new_expression);
                throw;
            }

            check_comparison(ctx, new_expression->left, new_expression->right, p_token_operator);

            if (type_is_struct_or_union(&new_expression->left->object.type) ||
                type_is_struct_or_union(&new_expression->right->object.type))
            {
                diagnostic(C_ERROR_STRUCT_UNION_COMPARISON_ILLEGAL,
                           ctx,
                           p_token_operator, NULL,
                           "cannot compare structures or unions");
            }

            new_expression->last_token = new_expression->right->last_token;
            /*
                first_token is already the left operand's (set above); it must
                NOT be re-pointed at the operator here -- that is what made
                the expression serialize as "=='?'" with the left operand
                dropped.
            */

            if (object_has_constant_value(&new_expression->left->object) &&
                object_has_constant_value(&new_expression->right->object))
            {
                if (!is_discarded)
                {

                    if (p_token_operator->type == '==')
                    {
                        new_expression->object = object_equal(&ctx->options.platform,
                                                              &new_expression->left->object,
                                                              &new_expression->right->object,
                                                              warning_message);
                    }
                    else
                    {
                        new_expression->object = object_not_equal(&ctx->options.platform,
                                                                  &new_expression->left->object,
                                                                  &new_expression->right->object,
                                                                  warning_message);
                    }
                }
            }

            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_int_bool_like();
            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner and_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * AND-expression:
    * equality-expression
    * AND-expression & equality-expression
    */
    struct expression* _Owner p_expression_node = NULL;

    try
    {
        p_expression_node = equality_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL && ctx->current->type == '&')
        {
            struct token* const op_tok_and = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_and, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;
            new_expression->first_token = p_expression_node->first_token;
            new_expression->expression_type = EXPR_AND;
            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = equality_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;

            new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

            /* Each of the operands shall have integer type */
            if (!type_is_integer(&new_expression->left->object.type))
            {
                diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "left operand must have integer type");
                expression_delete(new_expression);
                throw;
            }

            if (!type_is_integer(&new_expression->right->object.type))
            {
                diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                expression_delete(new_expression);
                throw;
            }

            if (object_has_constant_value(&new_expression->left->object) &&
                object_has_constant_value(&new_expression->right->object))
            {

                {
                    /* the value is built without a type; keep the one already computed */
                    struct type t = { 0 };
                    type_swap(&t, &new_expression->object.type);
                    object_destroy(&new_expression->object);
                    new_expression->object = object_bitwise_and(&ctx->options.platform,
                                                            &new_expression->left->object,
                                                            &new_expression->right->object, warning_message);
                    type_swap(&new_expression->object.type, &t);
                    type_destroy(&t);
                }
            }

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner exclusive_or_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * exclusive-OR-expression:
    * AND-expression
    * exclusive-OR-expression ^ AND-expression
    */
    struct expression* _Owner p_expression_node = NULL;

    try
    {
        p_expression_node = and_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '^'))
        {
            struct token* const op_tok_xor = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_xor, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            new_expression->first_token = p_expression_node->first_token;
            new_expression->expression_type = EXPR_EXCLUSIVE_OR;
            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = and_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;
            new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

            /* Each of the operands shall have integer type */
            if (!type_is_integer(&new_expression->left->object.type))
            {
                diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "left operand must have integer type");
                expression_delete(new_expression);
                throw;
            }

            if (!type_is_integer(&new_expression->right->object.type))
            {
                diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                expression_delete(new_expression);
                throw;
            }

            if (object_has_constant_value(&new_expression->left->object) &&
                object_has_constant_value(&new_expression->right->object))
            {

                {
                    /* the value is built without a type; keep the one already computed */
                    struct type t = { 0 };
                    type_swap(&t, &new_expression->object.type);
                    object_destroy(&new_expression->object);
                    new_expression->object = object_bitwise_xor(&ctx->options.platform,
                                                            &new_expression->left->object,
                                                            &new_expression->right->object, warning_message);
                    type_swap(&new_expression->object.type, &t);
                    type_destroy(&t);
                }
            }

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner inclusive_or_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * inclusive-OR-expression:
    * exclusive-OR-expression
    * inclusive-OR-expression | exclusive-OR-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = exclusive_or_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '|'))
        {
            struct token* operator_token = ctx->current;
            check_binary_operator_space_style(ctx, operator_token, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            new_expression->first_token = p_expression_node->first_token;
            new_expression->expression_type = EXPR_INCLUSIVE_OR;
            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            new_expression->right = exclusive_or_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            check_diferent_enuns(ctx,
                                 operator_token,
                                 new_expression->left,
                                 new_expression->right,
                                 "operator '|' between enumerations of different types");

            new_expression->last_token = new_expression->right->last_token;
            new_expression->object.type = type_common(&new_expression->left->object.type, &new_expression->right->object.type, &ctx->options.platform);

            if (!type_is_integer(&new_expression->left->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_LEFT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "left operand must have integer type");
                throw;
            }

            if (!type_is_integer(&new_expression->right->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_RIGHT_IS_NOT_INTEGER, ctx, ctx->current, NULL, "right operand must have integer type");
                throw;
            }

            if (object_has_constant_value(&new_expression->left->object) &&
                object_has_constant_value(&new_expression->right->object))
            {

                {
                    /* the value is built without a type; keep the one already computed */
                    struct type t = { 0 };
                    type_swap(&t, &new_expression->object.type);
                    object_destroy(&new_expression->object);
                    new_expression->object = object_bitwise_or(&ctx->options.platform,
                                                           &new_expression->left->object,
                                                           &new_expression->right->object, warning_message);
                    type_swap(&new_expression->object.type, &t);
                    type_destroy(&t);
                }

            }
            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner logical_and_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * logical-AND-expression:
    * inclusive-OR-expression
    * logical-AND-expression && inclusive-OR-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = inclusive_or_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        while (ctx->current != NULL &&
            (ctx->current->type == '&&'))
        {
            struct token* const op_tok_land = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_land, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            new_expression->first_token = p_expression_node->first_token;
            new_expression->expression_type = EXPR_LOGICAL_AND;
            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            bool second_operand_is_discarded = false;

            if (object_has_constant_value(&new_expression->left->object))
            {
                if (!object_is_true(&new_expression->left->object))
                {
                    second_operand_is_discarded = true;
                }
            }

            new_expression->right = inclusive_or_expression(ctx, second_operand_is_discarded);

            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }
            new_expression->last_token = new_expression->right->last_token;

            if (!is_discarded)
            {
                if (object_has_constant_value(&new_expression->left->object))
                {
                    bool a = object_is_true(&new_expression->left->object);
                    if (a == 0)
                    {
                        /* 0 && something */
                        new_expression->object = object_make_signed_int(&ctx->options.platform, 0);
                    }
                    else
                    {
                        /* 1 && something */
                        if (object_has_constant_value(&new_expression->right->object))
                        {
                            bool b = object_is_true(&new_expression->right->object);
                            new_expression->object = object_make_signed_int(&ctx->options.platform, a && b);
                        }
                    }
                }
            }

            /* Each of the operands shall have scalar type */
            if (!type_is_scalar_decay(&new_expression->left->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_LEFT_IS_NOT_SCALAR, ctx, ctx->current, NULL, "left operand of '&&' must have scalar type");
                throw;
            }

            if (!type_is_scalar_decay(&new_expression->right->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_RIGHT_IS_NOT_SCALAR, ctx, ctx->current, NULL, "right operand of '&&' must have scalar type");
                throw;
            }

            /* The result has type int */
            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_int_bool_like();

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner logical_or_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * logical-OR-expression:
    * logical-AND-expression
    * logical-OR-expression || logical-AND-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = logical_and_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        bool current_is_discarded = is_discarded;

        while (ctx->current != NULL &&
            (ctx->current->type == '||'))
        {
            struct token* const op_tok_lor = ctx->current;
            check_binary_operator_space_style(ctx, op_tok_lor, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            new_expression->first_token = p_expression_node->first_token;
            new_expression->expression_type = EXPR_LOGICAL_OR;
            new_expression->left = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            bool second_operand_is_discarded = false;

            if (object_has_constant_value(&new_expression->left->object))
            {
                if (object_is_true(&new_expression->left->object))
                {
                    /*
                    * If the first operand compares unequal to 0, the second operand is not evaluated.
                    */
                    second_operand_is_discarded = true;
                }
            }
            if (!current_is_discarded && second_operand_is_discarded)
            {
                current_is_discarded = true;
            }

            new_expression->right = logical_and_expression(ctx, current_is_discarded);

            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            new_expression->last_token = new_expression->right->last_token;

            if (!is_discarded)
            {
                if (object_has_constant_value(&new_expression->left->object))
                {
                    bool a = object_is_true(&new_expression->left->object);
                    if (a == 1)
                    {
                        /* 1 || something */
                        new_expression->object = object_make_signed_int(&ctx->options.platform, 1);
                    }
                    else
                    {
                        /* 0 || something */
                        if (object_has_constant_value(&new_expression->right->object))
                        {
                            bool b = object_is_true(&new_expression->right->object);
                            new_expression->object = object_make_signed_int(&ctx->options.platform, a || b);
                        }
                    }
                }
            }

            /* Each of the operands shall have scalar type */
            if (!type_is_scalar_decay(&new_expression->left->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_LEFT_IS_NOT_SCALAR, ctx, ctx->current, NULL, "left operand of '||' must have scalar type");
                throw;
            }

            if (!type_is_scalar_decay(&new_expression->right->object.type))
            {
                expression_delete(new_expression);
                diagnostic(C_ERROR_RIGHT_IS_NOT_SCALAR, ctx, ctx->current, NULL, "right operand of '||' must have scalar type");
                throw;
            }

            /* The result has type int */
            type_destroy(&new_expression->object.type);
            new_expression->object.type = type_make_int_bool_like();

            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner assignment_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * assignment-expression:
    * conditional-expression
    * unary-expression assignment-operator assignment-expression
    */
    /*
    * assignment-operator: one of
    * = *= /= %= += -= <<= >>= &= ^= |=
    */
    // aqui eh duvidoso mas conditional faz a unary tb.
    // a diferenca q nao eh qualquer expressao
    // que pode ser de atribuicao
    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = conditional_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        assert(p_expression_node->expression_type != EXPR_INVALID);

        while (ctx->current != NULL &&
            (ctx->current->type == '=' ||
                ctx->current->type == '*=' ||
                ctx->current->type == '/=' ||
                ctx->current->type == '%=' ||
                ctx->current->type == '+=' ||
                ctx->current->type == '-=' ||
                ctx->current->type == '<<=' ||
                ctx->current->type == '>>=' ||
                ctx->current->type == '&=' ||
                ctx->current->type == '^=' ||
                ctx->current->type == '|='))
        {

            const struct token* const op_token = ctx->current;
            check_binary_operator_space_style(ctx, op_token, ctx->current);

            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct expression* _Owner new_expression = calloc(1, sizeof * new_expression);
            if (new_expression == NULL)
                throw;

            new_expression->first_token = p_expression_node->first_token;

            switch (op_token->type)
            {
                case '=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_ASSIGN;
                break;
                case '*=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_MULTI_ASSIGN;
                break;
                case '/=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_DIV_ASSIGN;
                break;
                case '%=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_MOD_ASSIGN;
                break;
                case '+=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_PLUS_ASSIGN;
                break;
                case '-=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_MINUS_ASSIGN;
                break;
                case '<<=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN;
                break;
                case '>>=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN;
                break;
                case '&=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_AND_ASSIGN;
                break;
                case '^=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_NOT_ASSIGN;
                break;
                case '|=':
                    new_expression->expression_type = EXPR_ASSIGNMENT_OR_ASSIGN;
                break;
                default:
                    assert(false);
                break;
            }

            new_expression->left = p_expression_node;
            p_expression_node = NULL; // MOVED

            if (new_expression->expression_type == EXPR_ASSIGNMENT_PLUS_ASSIGN ||
                new_expression->expression_type == EXPR_ASSIGNMENT_MINUS_ASSIGN)
            {
                check_pointer_arithmetic_operand(ctx, &new_expression->left->object.type, new_expression->left->first_token);
            }

            const struct marker left_operand_marker = expression_to_marker(new_expression->left);

            if (type_is_function(&new_expression->left->object.type))
            {
                diagnostic(C_ERROR_ASSIGNMENT_OF_FUNCTION,
                           ctx,
                    NULL,
                           &left_operand_marker,
                           "cannot assign to a function");
            }
            else if (type_is_array(&new_expression->left->object.type))
            {
                if (new_expression->left->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)
                {
                    /*
                    * assignment of array parameter
                    */
                    struct osstream ss_name = { 0 };
                    flow_expression_to_string(new_expression->left, &ss_name);
                    diagnostic(W_ASSIGNMENT_OF_ARRAY_PARAMETER,
                               ctx,
                        NULL,
                               &left_operand_marker,
                               "assignment to array parameter '%s', which is a pointer", ss_name.c_str ? ss_name.c_str : "");
                    ss_close(&ss_name);
                }
                else
                {
                    diagnostic(C_ERROR_ASSIGNMENT_TO_EXPRESSION_WITH_ARRAY_TYPE,
                               ctx,
                        NULL,
                               &left_operand_marker,
                               "assignment to expression with array type");
                }
            }

            check_const_reachable_write(ctx, new_expression->left);
            if (type_is_const_recursive(&new_expression->left->object.type))
            {
                {
                    struct osstream ss = { 0 };
                    print_type_no_names(&ss, &new_expression->left->object.type, &ctx->options.platform);
                    diagnostic(C_ERROR_ASSIGNMENT_OF_READ_ONLY_OBJECT, ctx, NULL, &left_operand_marker, "assignment of read-only object of type '%s'", ss.c_str ? ss.c_str : "");
                    ss_close(&ss);
                }
            }

            if (!expression_is_lvalue(new_expression->left))
            {
                diagnostic(C_ERROR_OPERATOR_NEEDS_LVALUE,
                           ctx,
                    NULL,
                           &left_operand_marker,
                           "lvalue required as left operand of assignment");
            }

            /*
                Every assignment operator writes the destination, not just `=`;
                only `=` is a pure set (see mark_pointee_written).
            */
            mark_pointee_written(new_expression->left, op_token->type == '=');

            new_expression->right = checked_expression(ctx, is_discarded);
            if (new_expression->right == NULL)
            {
                expression_delete(new_expression);
                throw;
            }

            if (op_token->type == '=')
            {
                check_assigment(ctx, &new_expression->left->object.type, new_expression->right, ASSIGMENT_TYPE_OBJECTS);
                check_malloc_size_multiple_of_sizeof(ctx, &new_expression->left->object.type, new_expression->right);

                /* same range check as initialization, e.g. int b:1 = 1 */
                if (type_is_integer(&new_expression->left->object.type) &&
                    type_is_integer(&new_expression->right->object.type) &&
                    object_has_constant_value(&new_expression->right->object))
                {
                    struct object temp = { 0 };
                    if (make_object(&new_expression->left->object.type, &temp, MAKE_STATE_UNITIALIZED, &ctx->options.platform) == 0)
                    {
                        if (object_set(ctx, &temp, new_expression->right, &new_expression->right->object, false, false) != 0)
                        {
                            object_destroy(&temp);
                            expression_delete(new_expression);
                            throw;
                        }
                    }
                    object_destroy(&temp);
                }
            }

            new_expression->last_token = new_expression->right->last_token;

            new_expression->object.type = type_dup(&new_expression->left->object.type);

            new_expression->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_FUNCTION_RETURN;
            new_expression->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_FUNCTION_RETURN_NODISCARD;
            /*
            * The result of an assignment expression is a value, not a bitfield
            * designator — strip the flag so the result cannot be passed to &
            * or sizeof.
            */
            new_expression->object.type.array_num_elements = 0;
            new_expression->object.type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_BITFIELD;

            {
                /* the value is built without a type; keep the one already computed */
                struct type t = { 0 };
                type_swap(&t, &new_expression->object.type);
                object_destroy(&new_expression->object);
                new_expression->object = object_make_reference(&new_expression->left->object);
                type_swap(&new_expression->object.type, &t);
                type_destroy(&t);
            }

            check_diferent_enuns(ctx,
                                 op_token,
                                 new_expression->left,
                                 new_expression->right,
                                 "assignment of different enums.");

            new_expression->left->is_assignment_expression = true;
            if (new_expression->left->left)
                new_expression->left->left->is_assignment_expression = true;
            p_expression_node = new_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

struct expression* _Owner checked_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * CAKE EXTENSION
    * checked-expression:
    * assignment_expression !
    */

    struct expression* _Owner p_expression_node = NULL;
    try
    {
        p_expression_node = assignment_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        assert(p_expression_node->expression_type != EXPR_INVALID);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '!')
        {
            if (ctx->p_current_try_statement_opt == NULL)
            {
                diagnostic(C_ERROR_THROW_STATEMENT_NOT_WITHIN_TRY_BLOCK, ctx, ctx->current, NULL, "checked expression not within try-catch block");
            }
            else
            {
                ctx->p_current_try_statement_opt->has_throw = true; /* implicit throw */
            }

            if (!type_is_scalar(&p_expression_node->object.type))
            {
                const struct marker expr_marker = expression_to_marker(p_expression_node);
                diagnostic(C_ERROR_LEFT_IS_NOT_SCALAR, ctx, NULL, &expr_marker, "left operand must have scalar type");
            }

            struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
            if (p_expression_node_new == NULL) throw;

            p_expression_node_new->first_token = ctx->current;
            p_expression_node_new->last_token = ctx->current;
            p_expression_node_new->expression_type = EXPR_CHECKED;
            p_expression_node_new->object = object_dup(&p_expression_node->object);
            parser_match(ctx);
            p_expression_node_new->left = p_expression_node;
            p_expression_node = p_expression_node_new;            
        }
        
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    return p_expression_node;
}

void argument_expression_list_push(struct argument_expression_list* list, struct argument_expression* _Owner pitem)
{
    if (list->head == NULL)
    {
        list->head = pitem;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);
        list->tail->next = pitem; //lint 26 33
    }
    list->tail = pitem;
}

void argument_expression_list_destroy(_Dtor struct argument_expression_list* p)
{
    struct argument_expression* _Owner item = p->head;
    while (item)
    {
        struct argument_expression* _Owner next = item->next;
        item->next = NULL;
        argument_expression_delete(item);
        item = next;
    }
}

bool expression_is_malloc(const struct expression* p)
{
    if (p->expression_type == EXPR_POSTFIX_FUNCTION_CALL &&
        p->left &&
        p->left->declarator &&
        p->left->declarator->name_opt)
    {
        if (strcmp(p->left->declarator->name_opt->lexeme, "malloc") == 0)
            return true;
    }
    return false;
}

bool expression_is_calloc(const struct expression* p)
{
    if (p->expression_type == EXPR_POSTFIX_FUNCTION_CALL &&
        p->left &&
        p->left->declarator &&
        p->left->declarator->name_opt)
    {
        if (strcmp(p->left->declarator->name_opt->lexeme, "calloc") == 0)
            return true;
    }
    return false;
}

static bool expression_is_multiple_of_sizeof(const struct expression* p_size_expression, size_t pointee_size, const struct platform* target)
{
    if (p_size_expression->expression_type == EXPR_MULTIPLICATIVE_MULT)
    {
        if (p_size_expression->left && expression_is_multiple_of_sizeof(p_size_expression->left, pointee_size, target))
        {
            return true;
        }

        if (p_size_expression->right && expression_is_multiple_of_sizeof(p_size_expression->right, pointee_size, target))
        {
            return true;
        }

        return false;
    }

    if (object_has_constant_value(&p_size_expression->object))
    {
        if (pointee_size == 0)
        {
            return true;
        }

        const unsigned long long size_value = object_to_unsigned_long_long(&p_size_expression->object);
        return (size_value % pointee_size) == 0;
    }

    /* unknown shape (e.g. a plain variable holding a byte count): don't guess */
    return true;
}

static bool expression_is_exact_sizeof(const struct expression* p_size_expression, size_t pointee_size, const struct platform* target)
{
    if (p_size_expression->expression_type == EXPR_UNARY_SIZEOF_TYPE)
    {
        if (p_size_expression->type_name == NULL)
        {
            return true;
        }

        size_t sizeof_operand_size = 0;
        if (type_get_sizeof(&p_size_expression->type_name->abstract_declarator->object.type, &sizeof_operand_size, target) != SIZEOF_RESULT_OK)
        {
            return true;
        }

        return sizeof_operand_size == pointee_size;
    }

    if (p_size_expression->expression_type == EXPR_UNARY_SIZEOF_EXPRESSION)
    {
        if (p_size_expression->right == NULL)
        {
            return true;
        }

        size_t sizeof_operand_size = 0;
        if (type_get_sizeof(&p_size_expression->right->object.type, &sizeof_operand_size, target) != SIZEOF_RESULT_OK)
        {
            return true;
        }

        return sizeof_operand_size == pointee_size;
    }

    if (object_has_constant_value(&p_size_expression->object))
    {
        const unsigned long long size_value = object_to_unsigned_long_long(&p_size_expression->object);
        return size_value == pointee_size;
    }

    /* unknown shape (e.g. a plain variable holding a byte count): don't guess */
    return true;
}

void check_malloc_size_multiple_of_sizeof(const struct parser_ctx* ctx,
                                          const struct type* p_pointer_type,
                                          const struct expression* p_right_expression)
{
    const bool is_malloc = expression_is_malloc(p_right_expression);
    const bool is_calloc = !is_malloc && expression_is_calloc(p_right_expression);

    if (!is_malloc && !is_calloc)
    {
        return;
    }

    if (!type_is_pointer(p_pointer_type))
    {
        return;
    }

    struct type pointee_type = type_remove_pointer(p_pointer_type);

    size_t pointee_size = 0;
    if (type_get_sizeof(&pointee_type, &pointee_size, &ctx->options.platform) != SIZEOF_RESULT_OK || pointee_size == 0)
    {
        type_destroy(&pointee_type);
        return;
    }

    if (is_malloc)
    {
        /*
            Real malloc takes exactly one argument. A local mock declared
            under the same name with a different arity (seen in some flow
            test fixtures) doesn't use its first argument as a byte count,
            so guessing at it there would misfire.
        */
        const struct argument_expression* p_size_argument = p_right_expression->argument_expression_list.head;
        if (p_size_argument == NULL || p_size_argument->expression == NULL || p_size_argument->next != NULL)
        {
            type_destroy(&pointee_type);
            return;
        }

        if (!expression_is_multiple_of_sizeof(p_size_argument->expression, pointee_size, &ctx->options.platform))
        {
            diagnostic(W_MALLOC_SIZE_NOT_MULTIPLE_OF_SIZEOF,
                       ctx,
                       p_size_argument->expression->first_token,
                NULL,
                       "argument to 'malloc' is not a multiple of the pointee size (%zu bytes)", pointee_size);
        }
    }
    else
    {
        /*
            calloc(nmemb, size): unlike malloc, `size` is the per-element
            size, so it must match the pointee size exactly rather than just
            be a multiple of it -- EXCEPT when nmemb is 1, which is the
            common "single blob" idiom (calloc(1, N), just like malloc(N)),
            where `size` legitimately covers more than one pointee element
            (e.g. calloc(1, sizeof(int[4])) for an int*).
        */
        const struct argument_expression* p_nmemb_argument = p_right_expression->argument_expression_list.head;
        const struct argument_expression* p_size_argument = p_nmemb_argument ? p_nmemb_argument->next : NULL;
        if (p_nmemb_argument == NULL || p_nmemb_argument->expression == NULL ||
            p_size_argument == NULL || p_size_argument->expression == NULL ||
            p_size_argument->next != NULL)
        {
            /*
                Real calloc takes exactly two arguments; a differently-shaped
                local mock isn't guaranteed to use (nmemb, size) in this order.
            */
            type_destroy(&pointee_type);
            return;
        }

        const bool nmemb_is_one =
            object_has_constant_value(&p_nmemb_argument->expression->object) &&
            object_to_unsigned_long_long(&p_nmemb_argument->expression->object) == 1;

        const bool size_argument_ok = nmemb_is_one ?
            expression_is_multiple_of_sizeof(p_size_argument->expression, pointee_size, &ctx->options.platform) :
            expression_is_exact_sizeof(p_size_argument->expression, pointee_size, &ctx->options.platform);

        if (!size_argument_ok)
        {
            diagnostic(W_MALLOC_SIZE_NOT_MULTIPLE_OF_SIZEOF,
                       ctx,
                       p_size_argument->expression->first_token,
                NULL,
                       "size argument to 'calloc' does not match the pointee size (%zu bytes)", pointee_size);
        }
    }

    type_destroy(&pointee_type);
}

void offsetof_designator_delete(struct offsetof_designator* _Owner _Opt p)
{
    struct offsetof_designator* _Owner p_item = p;
    while (p_item)
    {
        struct offsetof_designator* _Owner p_next = p_item->next;
        p_item->next = NULL;
        expression_delete(p_item->index);
        free(p_item);
        p_item = p_next;
    }
}

void expression_delete(struct expression* _Owner _Opt p)
{
    if (p)
    {
        offsetof_designator_delete(p->offsetof_member_designator);
        static_assertion_delete(p->static_assertion);
        storage_class_specifiers_delete(p->p_storage_class_specifiers);
        expression_delete(p->condition_expr);
        compound_statement_delete(p->compound_statement);
        type_name_delete(p->type_name);

        expression_delete(p->right);
        expression_delete(p->left);
        braced_initializer_delete(p->braced_initializer);
        generic_selection_delete(p->generic_selection);
        argument_expression_list_destroy(&p->argument_expression_list);

        defer_list_destroy(&p->defer_list);
        object_destroy(&p->object);

        free(p);
    }
}
struct expression* _Owner expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
        expression:
        assignment-expression
        static_assert
        expression, assignment-expression
        expression, static_assert
    */

    struct expression* _Owner p_expression_node = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (first_of_static_assertion(ctx))
        {
            p_expression_node = static_assertion_expr(ctx);
        }
        else
        {
            p_expression_node = checked_expression(ctx, is_discarded);
        }

        if (p_expression_node == NULL)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == ',')
        {
            while (ctx->current->type == ',')
            {
                check_expr_space_after_comma_style(ctx, ctx->current);

                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                struct expression* _Owner p_expression_node_new = calloc(1, sizeof * p_expression_node_new);
                if (p_expression_node_new == NULL)
                    throw;

                p_expression_node_new->first_token = ctx->current;
                p_expression_node_new->last_token = ctx->current;
                p_expression_node_new->expression_type = EXPR_EXPRESSION;
                p_expression_node_new->left = p_expression_node;
                p_expression_node = NULL; /* MOVED */

                if (first_of_static_assertion(ctx))
                {
                    p_expression_node_new->right = static_assertion_expr(ctx);
                    if (p_expression_node_new->right == NULL)
                    {
                        expression_delete(p_expression_node_new);
                        throw;
                    }
                    p_expression_node_new->object = object_dup(&p_expression_node_new->left->object);
                    type_destroy(&p_expression_node_new->object.type);
                    p_expression_node_new->object.type = type_dup(&p_expression_node_new->left->object.type);
                }
                else
                {
                    p_expression_node_new->right = checked_expression(ctx, is_discarded);
                    if (p_expression_node_new->right == NULL)
                    {
                        expression_delete(p_expression_node_new);
                        throw;
                    }

                    p_expression_node_new->object = object_dup(&p_expression_node_new->right->object);
                    type_destroy(&p_expression_node_new->object.type);
                    p_expression_node_new->object.type = type_dup(&p_expression_node_new->right->object.type);

                    if (p_expression_node_new->object.state == CONSTANT_VALUE_STATE_CONSTANT)
                    {
                        // expression with , are not constants
                        p_expression_node_new->object.state = CONSTANT_VALUE_EQUAL;
                    }
                }

                /*
                * void main() {
                * int n;
                * if (1 && (n = 2, 1)) //(n = 2, 1) is not constant
                * {
                * }
                * }
                */

                if (p_expression_node_new->left)
                {
                    p_expression_node_new->left->last_token = p_expression_node_new->right->last_token;
                }
                p_expression_node = p_expression_node_new;

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }
            }

        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }
    return p_expression_node;
}

bool expression_is_zero(const struct expression* expression)
{
    if (expression->expression_type == EXPR_PRIMARY_NUMBER)
    {
        return (object_has_constant_value(&expression->object) &&
            object_is_zero(&expression->object));
    }
    return false;
}

bool expression_is_null_pointer_constant(const struct expression* expression)
{
    /*
    * An integer constant expression with the value 0,
    * such an expression cast to type void *, or the
    * predefined constant nullptr is called a null pointer constant.57)
    */
    if (type_is_integer(&expression->object.type) &&
        object_has_constant_value(&expression->object) &&
        object_is_zero(&expression->object))
    {
        return true;
    }
    if (type_is_void_ptr(&expression->object.type) &&
        object_has_constant_value(&expression->object) &&
        object_is_zero(&expression->object))
    {
        return true;
    }

    if (type_is_nullptr_t(&expression->object.type))
    {
        return true;
    }

    return false;
}

/*
* C11 6.5.15p6: when both operands of `?:` are pointers, the result is "a
* pointer to a type qualified with all the type qualifiers of the types
* referenced by both operands". cake picked one operand's type wholesale, so
* `c ? p : q` with a const p and a plain q produced a plain pointer and
* laundered the const away with no diagnostic -- see p2.c in the tests for
* this fix. Only const/volatile are merged; the cake contract qualifiers have
* their own composition rules.
*/
static void merge_pointee_qualifiers(struct type* p_result, const struct type* p_other)
{
    if (!type_is_pointer(p_result) || !type_is_pointer(p_other))
        return;

    if (p_result->next == NULL || p_other->next == NULL)
        return;

    p_result->next->type_qualifier_flags |=
        (p_other->next->type_qualifier_flags &
            (TYPE_QUALIFIER_CONST | TYPE_QUALIFIER_VOLATILE));
}

/*
* flow.md A15.8: in `c ? a : b` the _Opt of the result value is left to
* flow, but below it a and b share the pointed objects, so nullability and _Owner
* must match at every pointee level. A pointee is nullable unless _Notnull.
*/
static bool conditional_pointees_are_compatible(const struct type* p_left, const struct type* p_right)
{
    const struct type* pa = p_left->next;
    const struct type* pb = p_right->next;
    while (pa && pb)
    {
        const enum type_qualifier_flags mask =
            pa->category == TYPE_CATEGORY_POINTER ?
            (TYPE_QUALIFIER_CAKE_NONNULL | TYPE_QUALIFIER_CAKE_OWNER) : TYPE_QUALIFIER_CAKE_OWNER;
        if ((pa->type_qualifier_flags & mask) != (pb->type_qualifier_flags & mask))
            return false;
        pa = pa->next;
        pb = pb->next;
    }
    return true;
}

static void diagnostic_conditional_incompatible(const struct parser_ctx* ctx, const struct token* p_token, const struct type* p_left, const struct type* p_right)
{
    struct osstream ss_a = { 0 };
    struct osstream ss_b = { 0 };
    print_type_no_names(&ss_a, p_left, &ctx->options.platform);
    print_type_no_names(&ss_b, p_right, &ctx->options.platform);
    diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, p_token, NULL, "incompatible operand types in conditional expression ('%s' and '%s')", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
    ss_close(&ss_a);
    ss_close(&ss_b);
}

struct expression* _Owner conditional_expression(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * conditional-expression:
    * logical-OR-expression
    * logical-OR-expression ? expression : conditional-expression
    */
    struct expression* _Owner p_expression_node = NULL;
    struct type left_type = { 0 };
    struct type right_type = { 0 };
    try
    {
        p_expression_node = logical_or_expression(ctx, is_discarded);
        if (p_expression_node == NULL)
            throw;

        if (ctx->current && ctx->current->type == '?')
        {
            struct expression* _Owner p_conditional_expression = calloc(1, sizeof(struct expression));
            if (p_conditional_expression == NULL) throw;
            /* the expression starts at its condition, so diagnostics name 'c ? a : b' */
            p_conditional_expression->first_token = p_expression_node->first_token;
            p_conditional_expression->last_token = ctx->current;
            p_conditional_expression->expression_type = EXPR_CONDITIONAL;
            p_conditional_expression->condition_expr = p_expression_node;
            p_expression_node = NULL; /* MOVED */

            parser_match(ctx); // ?
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(p_conditional_expression);
                throw;
            }

            bool constant_expression_is_true = false;
            bool has_constant_expression = false;

            if (object_has_constant_value(&p_conditional_expression->condition_expr->object))
            {
                has_constant_expression = true;
                if (object_is_true(&p_conditional_expression->condition_expr->object))
                {
                    constant_expression_is_true = true;
                }
            }

            bool true_eval_mode = is_discarded;
            bool false_eval_mode = is_discarded;

            if (!is_discarded)
            {
                if (has_constant_expression && constant_expression_is_true)
                {
                    true_eval_mode = false;
                    false_eval_mode = true;
                }
                else
                {
                    true_eval_mode = true;
                    false_eval_mode = false;
                }
            }
            struct expression* _Owner p_left = NULL;

            if (ctx->current->type == TK_COLON)
            {
                /*
                * Elvis operator:  a ?: b
                */
            }
            else
            {
                p_left = expression(ctx, true_eval_mode);
                if (p_left == NULL)
                {
                    expression_delete(p_conditional_expression);
                    throw;
                }
                p_conditional_expression->left = p_left;
            }

            if (parser_match_tk(ctx, TK_COLON) != 0)
            {
                unexpected_end_of_file(ctx);
                expression_delete(p_conditional_expression);
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                expression_delete(p_conditional_expression);
                throw;
            }

            struct expression* _Owner p_right = conditional_expression(ctx, false_eval_mode);

            if (p_right == NULL)
            {
                expression_delete(p_conditional_expression);
                throw;
            }
            p_conditional_expression->right = p_right;
            p_conditional_expression->last_token = p_conditional_expression->right->last_token;

            if (object_has_constant_value(&p_conditional_expression->condition_expr->object))
            {
                if (object_is_true(&p_conditional_expression->condition_expr->object))
                {
                    /*
                    * For elvis (left == NULL) the condition result is the
                    * true-branch value — use the condition's own object.
                    */
                    struct object* true_obj =
                        (p_conditional_expression->left != NULL)
                        ? &p_conditional_expression->left->object
                        : &p_conditional_expression->condition_expr->object;
                    p_conditional_expression->object = object_make_reference(true_obj);
                }
                else
                {
                    p_conditional_expression->object = object_make_reference(&p_conditional_expression->right->object);
                }
            }

            /*
            * For elvis (left == NULL), the true-branch type is the
            * condition's own type.
            */
            const struct expression* p_left_or_cond =
                (p_conditional_expression->left != NULL)
                ? p_conditional_expression->left
                : p_conditional_expression->condition_expr;

            assert(p_left_or_cond);

            if (expression_is_subjected_to_lvalue_conversion(p_left_or_cond))
            {
                left_type = type_lvalue_conversion(&p_left_or_cond->object.type, &ctx->options.platform);
            }
            else
            {
                left_type = type_dup(&p_left_or_cond->object.type);
            }

            if (expression_is_subjected_to_lvalue_conversion(p_conditional_expression->right))
            {
                right_type = type_lvalue_conversion(&p_conditional_expression->right->object.type, &ctx->options.platform);
            }
            else
            {
                right_type = type_dup(&p_conditional_expression->right->object.type);
            }

            /* The first operand shall have scalar type */
            if (!type_is_scalar_decay(&p_conditional_expression->condition_expr->object.type))
            {
                diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE, ctx, ctx->current, NULL, "condition must have scalar type");
            }
            else if (type_is_arithmetic(&left_type) &&
                type_is_arithmetic(&right_type))
            {
                /*
                *  both operands have arithmetic type;
                */
                check_diferent_enuns(ctx,
                                     p_conditional_expression->first_token,
                                     p_left_or_cond,
                                     p_conditional_expression->right,
                                     "conditional operator with different enums.");

                type_destroy(&p_conditional_expression->object.type);

                if (type_is_enum(&left_type) &&
                    type_is_enum(&right_type) &&
                    left_type.enum_specifier &&
                    right_type.enum_specifier &&
                    enum_specifier_is_same_type(left_type.enum_specifier, right_type.enum_specifier))
                {
                    /*
                    * Both operands are the same enum type. Keep that enum type
                    * as the result instead of applying the usual arithmetic
                    * conversions (which would decay it to its underlying
                    * integer type and later trigger a bogus int-to-enum
                    * conversion warning at the use site).
                    */
                    p_conditional_expression->object.type = type_dup(&left_type);
                }
                else
                {
                    p_conditional_expression->object.type = type_common(&left_type, &right_type, &ctx->options.platform);

                    if (object_has_constant_value(&p_conditional_expression->object))
                    {
                        /*
                           6.5.16: the result is the selected operand converted to
                           the common type: (1 ? -1 : 1u) is UINT_MAX, not -1
                        */
                        struct type t = { 0 };
                        type_swap(&t, &p_conditional_expression->object.type);
                        const enum object_type vt = type_to_object_type(&t, &ctx->options.platform);
                        struct object converted = object_cast(&ctx->options.platform, vt, &p_conditional_expression->object);
                        object_destroy(&p_conditional_expression->object);
                        p_conditional_expression->object = converted;
                        type_swap(&p_conditional_expression->object.type, &t);
                        type_destroy(&t);
                    }
                }
            }
            else if (type_is_struct_or_union(&left_type) && type_is_struct_or_union(&right_type))
            {
                /*
                *  both operands have compatible structure or union type;
                */
                if (!type_is_same(&left_type, &right_type, true))
                {
                    diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
                }
                type_swap(&p_conditional_expression->object.type, &right_type);
            }
            else if (type_is_void(&left_type) && type_is_void(&right_type))
            {
                /*
                *  both operands have void type;
                */
                type_swap(&p_conditional_expression->object.type, &right_type);
            }
            else if (type_is_nullptr_t(&left_type) && type_is_nullptr_t(&right_type))
            {
                /* both operands have nullptr_t type; */
                type_swap(&p_conditional_expression->object.type, &right_type);
            }
            else if (type_is_pointer(&left_type))
            {
                /*
                * — one operand is a pointer and the other is a null pointer constant or has type nullptr_t; or
                * — one operand is a pointer to an object type and the other is a pointer to a qualified or unqualified
                * version of void
                */
                if (expression_is_null_pointer_constant(p_conditional_expression->right) ||
                    type_is_nullptr_t(&right_type) ||
                    type_is_void_ptr(&right_type))
                {
                    type_swap(&p_conditional_expression->object.type, &left_type);
                }
                else if (type_is_pointer(&right_type))
                {
                    if (type_is_nullptr_t(&left_type) || type_is_void_ptr(&left_type))
                    {
                        type_swap(&p_conditional_expression->object.type, &left_type);
                    }
                    else if (!type_is_same(&left_type, &right_type, false))
                    {
                        // type_print(&left_type);
                        // type_print(&right_type);
                        diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
                    }
                    else
                    {
                        if (ctx->options.enable_cake_contracts &&
                            !conditional_pointees_are_compatible(&left_type, &right_type))
                        {
                            struct osstream ss_a = { 0 };
                            struct osstream ss_b = { 0 };
                            print_type_no_names(&ss_a, &left_type, &ctx->options.platform);
                            print_type_no_names(&ss_b, &right_type, &ctx->options.platform);
                            const struct marker expr_marker = expression_to_marker(p_conditional_expression->condition_expr);
                            diagnostic(W_ERROR_INCOMPATIBLE_TYPES, ctx, NULL, &expr_marker,
                                       "incompatible operand types in conditional expression ('%s' and '%s')",
                                       ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                            ss_close(&ss_a);
                            ss_close(&ss_b);
                        }
                        type_swap(&p_conditional_expression->object.type, &right_type);
                        merge_pointee_qualifiers(&p_conditional_expression->object.type, &left_type);
                    }
                }
                else
                {
                    diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
                }
            }
            else if (type_is_pointer(&right_type))
            {
                if (expression_is_null_pointer_constant(p_left_or_cond) ||
                    type_is_nullptr_t(&left_type) ||
                    type_is_void_ptr(&left_type)) 
                {
                    type_swap(&p_conditional_expression->object.type, &right_type);
                }
                else if (type_is_pointer(&left_type))
                {
                    if (type_is_nullptr_t(&left_type) || type_is_void_ptr(&left_type))
                    {
                        type_swap(&p_conditional_expression->object.type, &right_type);
                    }
                    else if (!type_is_same(&left_type, &right_type, false))
                    {
                        diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
                    }
                    else
                    {
                        if (ctx->options.enable_cake_contracts &&
                            !conditional_pointees_are_compatible(&left_type, &right_type))
                        {
                            struct osstream ss_a = { 0 };
                            struct osstream ss_b = { 0 };
                            print_type_no_names(&ss_a, &left_type, &ctx->options.platform);
                            print_type_no_names(&ss_b, &right_type, &ctx->options.platform);
                            const struct marker expr_marker = expression_to_marker(p_conditional_expression->condition_expr);
                            diagnostic(W_ERROR_INCOMPATIBLE_TYPES, ctx, NULL, &expr_marker,
                                       "incompatible operand types in conditional expression ('%s' and '%s')",
                                       ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                            ss_close(&ss_a);
                            ss_close(&ss_b);
                        }
                        type_swap(&p_conditional_expression->object.type, &right_type);
                        merge_pointee_qualifiers(&p_conditional_expression->object.type, &left_type);
                    }
                }
                else
                {
                    diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
                }
            }
            else
            {
                diagnostic_conditional_incompatible(ctx, p_conditional_expression->condition_expr->first_token, &left_type, &right_type);
            }
            p_expression_node = p_conditional_expression;
        }
    }
    catch
    {
        expression_delete(p_expression_node);
        p_expression_node = NULL;
    }

    type_destroy(&left_type);
    type_destroy(&right_type);

    return p_expression_node;
}

struct expression* _Owner constant_expression(struct parser_ctx* ctx, bool show_error_if_not_constant, bool is_discarded)
{
    struct expression* _Owner p_expression = conditional_expression(ctx, is_discarded);

    if (show_error_if_not_constant &&
        p_expression &&
        !object_has_constant_value(&p_expression->object))
    {
        diagnostic(C_ERROR_EXPECTED_CONSTANT_EXPRESSION, ctx, ctx->current, NULL, "expected constant expression");
    }

    return p_expression;
}

bool expression_is_lvalue(const struct expression* expr)
{
    /* https://en.cppreference.com/w/c/language/value_category */

    switch (expr->expression_type)
    {
        case EXPR_PRIMARY_DECLARATOR:
        case EXPR_PRIMARY__FUNC__:
        case EXPR_PRIMARY_STRING_LITERAL:
        case EXPR_POSTFIX_ARRAY:
        case EXPR_POSTFIX_ARROW:
        case EXPR_POSTFIX_COMPOUND_LITERAL:
        case EXPR_UNARY_CONTENT:
            return true;
        default:
        break;
    }

    if (expr->expression_type == EXPR_PRIMARY_PARENTHESIS &&
        expr->right)
    {
        return expression_is_lvalue(expr->right);
    }
    else if (expr->expression_type == EXPR_POSTFIX_DOT &&
        expr->left)
    {
        return expression_is_lvalue(expr->left);
    }

    return false;
}

bool expression_has_side_effects(const struct expression* expr)
{
    switch (expr->expression_type)
    {
        /* assignments */
        case EXPR_ASSIGNMENT_ASSIGN:
        case EXPR_ASSIGNMENT_PLUS_ASSIGN:
        case EXPR_ASSIGNMENT_MINUS_ASSIGN:
        case EXPR_ASSIGNMENT_MULTI_ASSIGN:
        case EXPR_ASSIGNMENT_DIV_ASSIGN:
        case EXPR_ASSIGNMENT_MOD_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN:
        case EXPR_ASSIGNMENT_AND_ASSIGN:
        case EXPR_ASSIGNMENT_OR_ASSIGN:
        case EXPR_ASSIGNMENT_NOT_ASSIGN:
        /* increment / decrement */
        case EXPR_POSTFIX_INCREMENT:
        case EXPR_POSTFIX_DECREMENT:
        case EXPR_UNARY_INCREMENT:
        case EXPR_UNARY_DECREMENT:
        /* function calls may have arbitrary side effects */
        case EXPR_POSTFIX_FUNCTION_CALL:
            return true;

        default:
        break;
    }

    /* recurse into sub-expressions */
    if (expr->condition_expr && expression_has_side_effects(expr->condition_expr))
        return true;
    if (expr->left && expression_has_side_effects(expr->left))
        return true;
    if (expr->right && expression_has_side_effects(expr->right))
        return true;

    return false;
}

/*
* Returns true if the type of expression is subjected to type_lvalue_conversion
*/
bool expression_is_subjected_to_lvalue_conversion(const struct expression* expression)
{

    switch (expression->expression_type)
    {
        case EXPR_UNARY_ADDRESSOF:
        case EXPR_UNARY_INCREMENT:
        case EXPR_UNARY_DECREMENT:
        case EXPR_POSTFIX_INCREMENT:
        case EXPR_POSTFIX_DECREMENT:
            return false;
        default:
            if (expression->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)
                return true;
    }

    return true;
}

/*
* Checks that only apply to cake's non-standard extensions (_Owner, _Opt,
* etc) rather than plain C semantics -- kept in their own function (with an
* `extended_` prefix, next to check_assigment/check_type and friends) so
* every diagnostic that mentions _Owner is easy to find in one place.
*
* Called at the very TOP of check_assigment, before any of its early
* returns (arithmetic-to-arithmetic, null-to-pointer, pointer-to-int,
* etc.) -- those returns are frequent, and this check only needs
* p_a_type/p_b_expression directly, so there is no reason to risk it being
* skipped by standard-C logic that has nothing to do with ownership.
*
* Call this once per assignment SITE (assignment / initialization /
* argument / return), never from aggregate member recursion -- otherwise a
* struct assignment would report the same _Owner mismatch once per member.
*/
static void extended_check_assigment(const struct parser_ctx* ctx,
                                     const struct type* p_a_type, /* dest */
                                     const struct expression* p_b_expression, /* src */
                                     enum assigment_type assignment_type)
{
    const struct type* const p_b_type = &p_b_expression->object.type;

    /* arguments: check_const_reachable_argument; owner moves: below */
    const bool is_move = ctx->options.enable_cake_contracts && type_is_owner(p_a_type) &&
                         (p_b_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER);
    if (assignment_type != ASSIGMENT_TYPE_PARAMETER && !is_move)
        check_const_reachable_copy(ctx, p_a_type, p_b_expression, assignment_type);
    check_const_reachable_struct_copy(ctx, p_a_type, p_b_expression, assignment_type);

    if (!ctx->options.enable_cake_contracts)
        return;

    if (type_is_owner(p_a_type) && !type_is_owner(p_b_type))
    {
        /* A null pointer constant is always assignable to an owner. */
        if (!expression_is_null_pointer_constant(p_b_expression))
        {
            {
                struct osstream ss_name = { 0 };
                flow_expression_to_string(p_b_expression, &ss_name);
                const struct marker expr_marker = expression_to_marker(p_b_expression);
                diagnostic(W_NON_OWNER_TO_OWNER_ASSIGN, ctx, NULL, &expr_marker,
                           assignment_type == ASSIGMENT_TYPE_PARAMETER ?
                               "passing non-owner '%s' to an owner parameter" :
                               "assigning non-owner '%s' to an owner",
                           ss_name.c_str ? ss_name.c_str : "");
                ss_close(&ss_name);
            }
            return;
        }
    }

    /*
      A move is a write to the owner state: const through a pointer forbids it, directly (99) or
      reached (120). A const object of our own still moves its owners at the end of its lifetime.
    */
    if (type_is_owner(p_a_type) &&
        (p_b_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER) &&
        !(p_b_type->storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN))
    {
        /* f(struct X* p) { free(p->q); }: p cannot be suggested const (82) */
        mark_pointee_written(p_b_expression, false);

        if (type_is_const(p_b_type))
        {
            if (expression_const_through_pointer(p_b_expression))
            {
                struct osstream ss_name = { 0 };
                flow_expression_to_string(p_b_expression, &ss_name);
                const struct marker expr_marker = expression_to_marker(p_b_expression);
                diagnostic(W_MOVE_FROM_CONST_OWNER, ctx, NULL, &expr_marker,
                           "cannot move from const owner '%s'",
                           ss_name.c_str ? ss_name.c_str : "");
                ss_close(&ss_name);
            }
        }
        else
        {
            check_const_reachable_write(ctx, p_b_expression);
        }
    }

    if (!type_is_owner(p_a_type) && type_is_owner_or_pointer_to_dtor(p_b_type))
    {
        /*
            The source is a temporary owner (a function return value): storing it
            in a non-owner would leak it, since nothing takes ownership.
        */
        if (p_b_type->storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN)
        {
            {
                struct osstream ss_name = { 0 };
                flow_expression_to_string(p_b_expression, &ss_name);
                const struct marker expr_marker = expression_to_marker(p_b_expression);
                diagnostic(W_USING_TEMPORARY_OWNER, ctx, NULL, &expr_marker,
                           assignment_type == ASSIGMENT_TYPE_PARAMETER ?
                               "passing temporary owner '%s' to a non-owner parameter" :
                               "assigning temporary owner '%s' to a non-owner",
                           ss_name.c_str ? ss_name.c_str : "");
                ss_close(&ss_name);
            }
        }
    }

    /*
    * One level deeper: does the DEST pointee require ownership (e.g.
    * `char * _Owner * p`) while the SRC pointee does not (e.g. `char **`)?
    * If so, the callee can write an owner value through *p into storage
    * that was never declared _Owner:
    *
    * void f(char * _Owner * p) { *p = strdup("a"); }
    * char * s = 0;
    * f(&s); // s is not _Owner -- *p = ... leaks/aliases silently
    *
    * This intentionally checks only the CAKE_OWNER qualifier bit directly
    * (not the general type_is_owner, which also treats pointers to a
    * struct type whose members are owners as "owner" -- that heuristic is
    * meant for owning struct VALUES, not incidental pointer nodes one
    * level down a pointer-to-pointer chain, and using it here produced
    * false positives on plain `struct S ** _Owner p = other_owner_pp;`).
    *
    * Three cases are exempt:
    * - a null pointer constant (`table = NULL;`) has no real pointee to
    * compare against;
    * - a void* source (`table = calloc(...);`) is the standard
    * allocator/generic-pointer idiom throughout this codebase -- the
    * memory is freshly (zero-)allocated, not an alias of some existing
    * non-owner variable, so there is no owner/non-owner storage
    * confusion to catch;
    * - a void* DEST (`free(a->data);`, `realloc(pool->blocks, ...)`) is
    * the standard single-level `void*` parameter that free/realloc
    * take -- passing a `T* _Owner * _Owner` array to it is not
    * "aliasing an owner through a shallower pointer", it is the
    * ordinary one-shot release/resize of the whole array, and DEST
    * being void* means there is no further pointee level to compare
    * against in the first place.
    */
    if (type_is_pointer(p_a_type) && type_is_pointer(p_b_type) &&
        p_a_type->next && p_b_type->next &&
        !type_is_void(p_a_type->next) &&
        !type_is_void(p_b_type->next) &&
        !expression_is_null_pointer_constant(p_b_expression))
    {
        const bool dest_pointee_owner = p_a_type->next->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER;
        const bool src_pointee_owner = p_b_type->next->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OWNER;

        if (dest_pointee_owner && !src_pointee_owner)
        {
            diagnostic(W_POINTER_TO_OWNER_EXPECTED,
                       ctx,
                       p_b_expression->first_token, NULL,
                       assignment_type == ASSIGMENT_TYPE_PARAMETER
                       ? "pointer to owner expected at argument"
                       : "pointer to owner expected");
        }

        /*
        * The mirror image: SRC's pointee is _Owner but DEST's is not, e.g.
        *
        * int * _Owner _Opt p = 0;
        * int ** q = &p;   // q's type says nothing about owning *q
        * q = p2;         // silently overwrites p's owner value --
        * // check_assigment never sees this write,
        * // since q's plain `int**` type carries no
        * // trace that it aliases an owner slot
        *
        * This is the same hazard as above from the other side: taking the
        * address of an _Owner variable into a plain (non-_Owner) pointer
        * erases, at the type level, the fact that writes through it can
        * discard an owner -- so catch it at the point the alias is
        * created, not later when flow analysis notices the aliased
        * object's value was clobbered.
        */
        if (!dest_pointee_owner && src_pointee_owner)
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
            print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
            diagnostic(W_OWNER_ALIASED_BY_NON_OWNER_POINTER,
                       ctx,
                       p_b_expression->first_token, NULL,
                       "owner aliased through a non-owner pointer: '%s' from '%s'",
                       ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
            ss_close(&ss_a);
            ss_close(&ss_b);
        }
    }

    /* _Opt, _Owner and function attributes (flow.md A15) */
    if (!expression_is_null_pointer_constant(p_b_expression))
    {
        struct type b_type = expression_is_subjected_to_lvalue_conversion(p_b_expression) ?
            type_lvalue_conversion(p_b_type, &ctx->options.platform) : type_dup(p_b_type);
        struct type a_type = (type_is_array(p_a_type) || type_is_function(p_a_type)) ?
            type_lvalue_conversion(p_a_type, &ctx->options.platform) : type_dup(p_a_type);

        if (!type_extensions_are_compatible(&b_type, &a_type))
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, &a_type, &ctx->options.platform);
            print_type_no_names(&ss_b, &b_type, &ctx->options.platform);
            diagnostic(W_ERROR_INCOMPATIBLE_TYPES, ctx,
                       p_b_expression->first_token, NULL,
                       "incompatible types: '%s' from '%s'", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
            ss_close(&ss_a);
            ss_close(&ss_b);
        }
        type_destroy(&a_type);
        type_destroy(&b_type);
    }
}

void check_assigment(const struct parser_ctx* ctx,
                     const struct type* p_a_type, /* this is not expression because function parameters */
                     const struct expression* p_b_expression,
                     enum assigment_type assignment_type)
{
    extended_check_assigment(ctx, p_a_type, p_b_expression, assignment_type);

    /*
    * Assignment, initialization, argument and return all land here. C11 6.7.2.1p25
    * copies only the members before a flexible array member; the generated C89
    * would copy the member too. Only an error when code is generated.
    */
    if (!ctx->options.no_output && !ctx->options.format && !ctx->options.platform.code_flexible_array_member &&
        type_is_struct_with_flexible_array_member(p_a_type))
    {
        diagnostic(C_ERROR_FLEXIBLE_ARRAY_MEMBER_COPY,
                   ctx,
                   p_b_expression->first_token,
                   NULL,
                   "copy of a struct with a flexible array member is not implemented");
    }

    /*
    * The single choke point for every way a pointer value leaves its
    * parameter: `q = p`, `T* q = p;`, `return p;` and `f(p)` all land here
    * with the destination type in hand. (W_PARAM_COULD_BE_CONST)
    */
    mark_pointee_escaped(p_a_type, p_b_expression);

    const struct type* const p_b_type = &p_b_expression->object.type;

    const bool is_null_pointer_constant = expression_is_null_pointer_constant(p_b_expression);

    /*
    * C11 6.3.2.2 — the (nonexistent) value of a void expression shall
    * not be used in any context that requires a value.
    */
    if (type_is_void(p_b_type) && !type_is_void(p_a_type))
    {
        diagnostic(C_ERROR_INCOMPATIBLE_TYPES,
                   ctx,
                   p_b_expression->first_token,
                   NULL,
                   "void value is not ignored as it ought to be");
        return;
    }

    /*
    * C23 6.5.16.1: nullptr_t converts only to a pointer, bool or nullptr_t,
    * and a nullptr_t object takes only a null pointer constant or nullptr_t.
    */
    if (type_is_nullptr_t(p_b_type) &&
        !type_is_pointer(p_a_type) &&
        !type_is_bool(p_a_type) &&
        !type_is_nullptr_t(p_a_type) &&
        !type_is_void(p_a_type) &&
        !(type_is_array(p_a_type) && assignment_type == ASSIGMENT_TYPE_PARAMETER))
    {
        struct osstream ss = { 0 };
        print_type_no_names(&ss, p_a_type, &ctx->options.platform);
        const struct marker expr_marker = expression_to_marker(p_b_expression);
        diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, NULL, &expr_marker, "cannot convert 'nullptr_t' to '%s'", ss.c_str ? ss.c_str : "");
        ss_close(&ss);
        return;
    }

    if (type_is_nullptr_t(p_a_type) &&
        !type_is_nullptr_t(p_b_type) &&
        !is_null_pointer_constant)
    {
        struct osstream ss = { 0 };
        print_type_no_names(&ss, p_b_type, &ctx->options.platform);
        const struct marker expr_marker = expression_to_marker(p_b_expression);
        diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, NULL, &expr_marker, "cannot convert '%s' to 'nullptr_t'", ss.c_str ? ss.c_str : "");
        ss_close(&ss);
        return;
    }

    if (type_is_pointer(p_a_type))
    {
        if (type_is_function(p_b_type) &&
            !(p_a_type->next && type_is_function(p_a_type->next)))
        {
            diagnostic(C_ERROR_FUNCTION_POINTER_TO_OBJECT_POINTER,
                       ctx,
                       p_b_expression->first_token,
                       NULL,
                       "a function cannot be implicitly converted to an object pointer type");
        }

        if (!type_is_nullptr_t(p_b_type) &&
            !type_is_pointer_or_array(p_b_type) &&
            !type_is_function(p_b_type))
        {
            if (is_null_pointer_constant)
            {
                if (p_b_expression->expression_type == EXPR_PRIMARY_NUMBER)
                {
                    // This is the only exception.
                    // p = 0;
                    diagnostic(W_STYLE, ctx, p_b_expression->first_token, NULL, "use NULL instead of 0");
                }
                else
                {
                    // Everything else is unusual
                    // p = false;
                    // p = 1-1;
                    // p = '\0';
                    const struct marker expr_marker = expression_to_marker(p_b_expression);
                    diagnostic(W_UNSUAL_NULL_POINTER_CONSTANT, ctx, NULL, &expr_marker, "unusual expression/type used as null pointer constant");
                }
            }
            else
            {
                {
                    struct osstream ss_a = { 0 };
                    struct osstream ss_b = { 0 };
                    print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
                    print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
                    const struct marker expr_marker = expression_to_marker(p_b_expression);
                    if (type_is_empty(p_b_type))
                        diagnostic(C_ERROR_INT_TO_POINTER, ctx, NULL, &expr_marker, "cannot convert non-pointer to pointer '%s'", ss_a.c_str ? ss_a.c_str : "");
                    else
                        diagnostic(C_ERROR_INT_TO_POINTER, ctx, NULL, &expr_marker, "cannot convert non-pointer '%s' to pointer '%s'", ss_b.c_str ? ss_b.c_str : "", ss_a.c_str ? ss_a.c_str : "");
                    ss_close(&ss_a);
                    ss_close(&ss_b);
                }
            }
        }
    }

    if (type_is_bool(p_a_type) && type_is_nullptr_t(p_b_type))
    {
        struct marker marker = {
            .p_token_begin = p_b_expression->first_token,
            .p_token_end = p_b_expression->first_token
        };

        diagnostic(W_NULL_CONVERTION,
                   ctx,
                   NULL,
                   &marker,
                   "implicit conversion of nullptr constant to 'bool'");
    }

    struct type b_type_lvalue = { 0 };

    if (expression_is_subjected_to_lvalue_conversion(p_b_expression))
    {
        b_type_lvalue = type_lvalue_conversion(p_b_type, &ctx->options.platform);
    }
    else
    {
        b_type_lvalue = type_dup(p_b_type);
    }

    /*
    * C23 6.7.11p14: an array of character type may be initialized by a string
    * literal. That is a special initializer form, not an assignment, so the
    * usual assignment conversions -- the qualifier check in particular -- do
    * not apply. With -const-literal the literal's type is `const char[N]`, so
    * treating `char s[2] = "";` as an assignment wrongly reported
    * "discarding const qualifier".
    */
    if (assignment_type == ASSIGMENT_TYPE_INIT &&
        type_is_array(p_a_type) &&
        p_b_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
    {
        type_destroy(&b_type_lvalue);
        return;
    }

    /*
    * less generic tests are first
    */
    if (type_is_enum(p_b_type) && type_is_enum(p_a_type))
    {
        assert(p_a_type->enum_specifier);
        assert(p_b_type->enum_specifier);

        if (!enum_specifier_is_same_type(p_a_type->enum_specifier, p_b_type->enum_specifier)) //lint 35 35 assert line 10406, 10407
        {
            {
                struct osstream ss_a = { 0 };
                struct osstream ss_b = { 0 };
                print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
                print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
                const struct marker expr_marker = expression_to_marker(p_b_expression);
                diagnostic(W_INCOMPATIBLE_ENUN_TYPES, ctx, NULL, &expr_marker, "incompatible enum types: '%s' from '%s'", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
                ss_close(&ss_a);
                ss_close(&ss_b);
            }
        }

        type_destroy(&b_type_lvalue);
        // type_destroy(&t2);
        return;
    }

    if (type_is_arithmetic(p_b_type) && type_is_arithmetic(p_a_type))
    {
        if (type_is_enum(p_a_type) && !type_is_enum(p_b_type) &&
            p_b_expression->expression_type != EXPR_PRIMARY_CHAR_LITERAL)
        {
            struct osstream ss_expr = { 0 };
            flow_expression_to_string(p_b_expression, &ss_expr);
            assert(p_a_type->enum_specifier);

            const char* enum_tag_name =
                p_a_type->enum_specifier->tag_name[0] != 0 ?
                p_a_type->enum_specifier->tag_name : "<anonymous>"; //lint 33 33 assert line 10434

            if (object_has_constant_value(&p_b_expression->object))
            {
                const struct enum_specifier* p_complete =
                    get_complete_enum_specifier(p_a_type->enum_specifier); //lint 35 assert line 10434

                const struct enumerator* p_enumerator =
                    p_complete ?
                    find_enumerator_by_value(ctx, p_complete, &p_b_expression->object) :
                    NULL;

                if (p_enumerator)
                {
                    diagnostic(W_INT_TO_ENUM_CONVERSION, ctx,
                               p_b_expression->first_token, NULL,
                               "implicit conversion from '%s' to 'enum %s': did you mean '%s'?",
                               empty_if_null(ss_expr.c_str), enum_tag_name, p_enumerator->token->lexeme);
                }
                else
                {
                    diagnostic(W_INT_TO_ENUM_CONVERSION, ctx,
                               p_b_expression->first_token, NULL,
                               "implicit conversion from '%s' to 'enum %s': no enumerator has this value",
                               empty_if_null(ss_expr.c_str), enum_tag_name);
                }
            }
            else
            {
                struct osstream ss_type = { 0 };
                print_type_no_names(&ss_type, p_b_type, &ctx->options.platform);
                diagnostic(W_INT_TO_ENUM_CONVERSION, ctx,
                           p_b_expression->first_token, NULL,
                           "implicit conversion of '%s' from '%s' to 'enum %s'",
                           empty_if_null(ss_expr.c_str), ss_type.c_str ? ss_type.c_str : "", enum_tag_name);
                ss_close(&ss_type);
            }

            ss_close(&ss_expr);
        }

        type_destroy(&b_type_lvalue);
        
        return;
    }

    if (type_is_arithmetic(p_a_type) &&
        type_is_pointer_or_array(p_b_type) &&
        !type_is_nullptr_t(p_b_type))
    {
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
            print_type_no_names(&ss_b, p_b_type, &ctx->options.platform);
            const struct marker expr_marker = expression_to_marker(p_b_expression);
            diagnostic(W_POINTER_TO_INT, ctx, NULL, &expr_marker, "pointer to integer conversion: '%s' from '%s'", ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "");
            ss_close(&ss_a);
            ss_close(&ss_b);
        }

        type_destroy(&b_type_lvalue);
        return;
    }

    if (is_null_pointer_constant && type_is_pointer(p_a_type))
    {
        // TODO void F(int * [[_Opt]] p)
        // F(0) when passing null we will check if the parameter
        // have the anotation [[_Opt]]

        /* can be converted to any type */

        type_destroy(&b_type_lvalue);
        // type_destroy(&t2);
        return;
    }

    if ((is_null_pointer_constant || type_is_nullptr_t(p_b_type)) &&
        type_is_array(p_a_type) && assignment_type == ASSIGMENT_TYPE_PARAMETER)
    {
        /* int a[_Opt 2] is int* _Opt a: null is fine */
        if (!(p_a_type->type_qualifier_flags & TYPE_QUALIFIER_CAKE_OPT))
        {
            diagnostic(W_PASSING_NULL_AS_ARRAY,
                       ctx,
                       p_b_expression->first_token, NULL,
                       "passing null as array");
        }

        type_destroy(&b_type_lvalue);
        
        return;
    }

    const bool a_is_adjusted_function_parameter =
        assignment_type == ASSIGMENT_TYPE_PARAMETER && type_is_function(p_a_type);

    /*
    * We have two pointers or pointer/array combination
    */
    if (type_is_pointer_or_array(&b_type_lvalue) &&
        (type_is_pointer_or_array(p_a_type) || a_is_adjusted_function_parameter))
    {
        if (type_is_void_ptr(&b_type_lvalue))
        {
            /* void pointer can be converted to any type */

            type_destroy(&b_type_lvalue);
            // type_destroy(&t2);
            return;
        }

        if (type_is_void_ptr(p_a_type))
        {
            /*
            * Any pointer can be converted to void*, but if the source
            * points to const and the destination is a plain void* (not
            * const void*) the const qualifier is silently dropped.
            *
            *   const int *p;
            *   void *q = p;   // discards const
            *
            * Not reported for void* _Owner: free(s) with const char* s releases
            * the object, it does not write to it through the pointer.
            */
            struct type b_pointed = type_remove_pointer(&b_type_lvalue);
            struct type a_pointed = type_remove_pointer(p_a_type);
            if (type_is_const(&b_pointed) && !type_is_const(&a_pointed) && !type_is_owner(p_a_type))
            {
                diagnostic(W_DISCARDED_QUALIFIERS, ctx,
                           p_b_expression->first_token, NULL,
                           "discarding const qualifier via void pointer");
            }
            type_destroy(&b_pointed);
            type_destroy(&a_pointed);
            type_destroy(&b_type_lvalue);
            return;
        }

        /* TODO: lvalue */

        struct type a_type_lvalue = { 0 };

        if (type_is_array(p_a_type))
        {
            if (assignment_type == ASSIGMENT_TYPE_PARAMETER)
            {
                size_t parameter_array_size = p_a_type->array_num_elements;
                if (type_is_array(p_b_type))
                {
                    size_t argument_array_size = p_b_type->array_num_elements;
                    if (parameter_array_size != 0 &&
                        argument_array_size < parameter_array_size)
                    {
                        diagnostic(C_ERROR_ARGUMENT_SIZE_SMALLER_THAN_PARAMETER_SIZE, ctx,
                                   p_b_expression->first_token, NULL,
                                   "argument array of size %zu is smaller than the parameter array size %zu", argument_array_size, parameter_array_size);
                    }
                }
                else if (is_null_pointer_constant || type_is_nullptr_t(p_b_type))
                {
                    diagnostic(W_PASSING_NULL_AS_ARRAY, ctx,
                               p_b_expression->first_token, NULL,
                               "passing null as array");
                }
            }
            a_type_lvalue = type_lvalue_conversion(p_a_type, &ctx->options.platform);
        }
        else if (a_is_adjusted_function_parameter)
        {
            /* function parameter -> pointer to function */
            a_type_lvalue = type_lvalue_conversion(p_a_type, &ctx->options.platform);
        }
        else
        {
            a_type_lvalue = type_dup(p_a_type);
        }

        /* abstract struct: only the upcast (pointer to a listed struct -> pointer to the abstract struct) is implicit */
        bool is_short_struct_conversion = false;
        if (type_is_pointer(&a_type_lvalue) && type_is_pointer(&b_type_lvalue))
        {
            struct type a_pointed = type_remove_pointer(&a_type_lvalue);
            struct type b_pointed = type_remove_pointer(&b_type_lvalue);
            if (a_pointed.struct_or_union_specifier && b_pointed.struct_or_union_specifier)
            {
                const struct struct_or_union_specifier* p_a_definition = get_struct_or_union_definition(a_pointed.struct_or_union_specifier);
                const struct struct_or_union_specifier* p_b_definition = get_struct_or_union_definition(b_pointed.struct_or_union_specifier);
                const bool a_is_short = struct_or_union_specifier_is_short(p_a_definition);
                const bool b_is_short = struct_or_union_specifier_is_short(p_b_definition);
                /* the source must be listed; the same list is not enough */
                if ((a_is_short || b_is_short) && p_a_definition != p_b_definition)
                {
                    is_short_struct_conversion = true;
                    if (!short_struct_has_member(a_pointed.struct_or_union_specifier, b_pointed.struct_or_union_specifier))
                    {
                        /* downcast: the pointer types; otherwise the struct types */
                        struct osstream ss_a = { 0 };
                        struct osstream ss_b = { 0 };
                        const bool unrelated_short_structs =
                            a_is_short && b_is_short &&
                            !short_struct_has_member(b_pointed.struct_or_union_specifier, a_pointed.struct_or_union_specifier) &&
                            !short_struct_is_same_list(p_a_definition, p_b_definition);
                        /* same list: the source is still not in the list */
                        const bool not_listed = !b_is_short || short_struct_is_same_list(p_a_definition, p_b_definition);
                        const bool print_pointers = !not_listed && !unrelated_short_structs;
                        print_type_no_names(&ss_a, print_pointers ? &a_type_lvalue : &a_pointed, &ctx->options.platform);
                        print_type_no_names(&ss_b, print_pointers ? &b_type_lvalue : &b_pointed, &ctx->options.platform);
                        diagnostic(C_ERROR_SHORT_STRUCT_CONVERSION, ctx,
                                   p_b_expression->first_token, NULL,
                                   unrelated_short_structs ? "'%s' and '%s' do not list the same structs" :
                                   not_listed ? "'%s' is not listed in abstract struct '%s'" :
                                   "implicit conversion from '%s' to '%s', use a cast",
                                   empty_if_null(ss_b.c_str),
                                   empty_if_null(ss_a.c_str));
                        ss_close(&ss_a);
                        ss_close(&ss_b);
                    }
                }
            }
            type_destroy(&b_pointed);
            type_destroy(&a_pointed);
        }

        if (!is_short_struct_conversion && !type_is_compatible(&b_type_lvalue, &a_type_lvalue))
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, &a_type_lvalue, &ctx->options.platform);
            print_type_no_names(&ss_b, &b_type_lvalue, &ctx->options.platform);

            diagnostic(W_ERROR_INCOMPATIBLE_TYPES, ctx,
                       p_b_expression->first_token, NULL,
                       "incompatible types: '%s' from '%s'", empty_if_null(ss_a.c_str), empty_if_null(ss_b.c_str));

            ss_close(&ss_a);
            ss_close(&ss_b);
        }

        /*
        * Walk all pointer levels and check that no const qualifier is
        * dropped or, past the first level, added -- doing either breaks
        * const-safety:
        *
        *   int *        <- const int *      level 1: drop!
        *   int **       <- const int **     level 1: ok, level 2: drop!
        *   const int ** <- int **           level 1: ok, level 2: add - not
        *                                     allowed (C23 6.7.6.1p2: nested
        *                                     pointer levels must be
        *                                     identically qualified, so a
        *                                     const int** could otherwise be
        *                                     used to write a const int
        *                                     through the non-const int**
        *                                     alias)
        *
        * Only the outermost pointee (level 1, the object directly assigned
        * through) gets the C11 6.5.16.1p1 case-2 relaxation of allowing
        * const to be added; every deeper level requires an exact qualifier
        * match.
        *
        * We use the already-computed lvalue types so array decay is applied.
        */
        if (type_is_pointer(&b_type_lvalue) && type_is_pointer(&a_type_lvalue))
        {
            struct type b_cur = type_dup(&b_type_lvalue);
            struct type a_cur = type_dup(&a_type_lvalue);
            int level = 0;

            while (type_is_pointer(&b_cur) && type_is_pointer(&a_cur))
            {
                struct type b_next = type_remove_pointer(&b_cur);
                struct type a_next = type_remove_pointer(&a_cur);

                const bool b_const = type_is_const(&b_next);
                const bool a_const = type_is_const(&a_next);

                const bool mismatch =
                    level == 0 ? (b_const && !a_const) : (b_const != a_const);

                if (mismatch)
                {
                    {
                        struct osstream ss_a = { 0 };
                        struct osstream ss_b = { 0 };
                        print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
                        print_type_no_names(&ss_b, &b_type_lvalue, &ctx->options.platform);
                        /* where the const comes from: the declaration of the variable, or of the function that returned it */
                        char see_line[40] = { 0 };
                        const struct expression* p_source_expression = p_b_expression;
                        while (p_source_expression->expression_type == EXPR_PRIMARY_PARENTHESIS && p_source_expression->right)
                            p_source_expression = p_source_expression->right;
                        const struct declarator* p_source_declarator =
                            p_source_expression->expression_type == EXPR_POSTFIX_FUNCTION_CALL ?
                            expression_named_declarator(p_source_expression->left) :
                            expression_named_declarator(p_source_expression);
                        if (p_source_declarator && p_source_declarator->name_opt)
                            snprintf(see_line, sizeof see_line, " (see line %d)", p_source_declarator->name_opt->line);

                        const struct marker expr_marker = expression_to_marker(p_b_expression);
                        diagnostic(W_DISCARDED_QUALIFIERS, ctx, NULL, &expr_marker,
                                   assignment_type == ASSIGMENT_TYPE_PARAMETER ? "discarding const qualifier in argument: '%s' from '%s'%s" : "discarding const qualifier: '%s' from '%s'%s",
                                   ss_a.c_str ? ss_a.c_str : "", ss_b.c_str ? ss_b.c_str : "", see_line);
                        ss_close(&ss_a);
                        ss_close(&ss_b);
                    }
                                
                    type_destroy(&b_next);
                    type_destroy(&a_next);
                    break; /* one diagnostic per assignment is enough */
                }

                type_destroy(&b_cur);
                type_destroy(&a_cur);
                b_cur = b_next;
                a_cur = a_next;
                level++;
            }

            type_destroy(&b_cur);
            type_destroy(&a_cur);
        }

        /* return true; */
        type_destroy(&a_type_lvalue);
    }

    /*
    * C23 6.5.16.1p1: a struct or union value may only be assigned to (or
    * passed as) an object of a compatible struct or union type; there is
    * no implicit conversion to or from anything else. (issue #367)
    */
    const bool a_is_struct = type_is_struct_or_union(p_a_type);
    const bool b_is_struct = type_is_struct_or_union(&b_type_lvalue);

    if (a_is_struct || b_is_struct)
    {
        const bool compatible =
            a_is_struct && b_is_struct &&
            type_is_compatible(p_a_type, &b_type_lvalue);

        const struct struct_or_union_specifier* p_a_short_definition = a_is_struct && p_a_type->struct_or_union_specifier ?
            get_struct_or_union_definition(p_a_type->struct_or_union_specifier) : NULL;
        const struct struct_or_union_specifier* p_b_short_definition = b_is_struct && b_type_lvalue.struct_or_union_specifier ?
            get_struct_or_union_definition(b_type_lvalue.struct_or_union_specifier) : NULL;

        if (struct_or_union_specifier_is_short(p_a_short_definition) ||
            struct_or_union_specifier_is_short(p_b_short_definition))
        {
            struct osstream ss = { 0 };
            print_type_no_names(&ss, struct_or_union_specifier_is_short(p_b_short_definition) ? &b_type_lvalue : p_a_type, &ctx->options.platform);
            diagnostic(C_ERROR_ABSTRACT_STRUCT_OBJECT, ctx,
                       p_b_expression->first_token, NULL,
                       "'%s' is abstract, it cannot be copied by value; use a pointer",
                       empty_if_null(ss.c_str));
            ss_close(&ss);
        }
        else if (!compatible)
        {
            struct osstream ss_a = { 0 };
            struct osstream ss_b = { 0 };
            print_type_no_names(&ss_a, p_a_type, &ctx->options.platform);
            print_type_no_names(&ss_b, &b_type_lvalue, &ctx->options.platform);

            diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx,
                       p_b_expression->first_token, NULL,
                       "incompatible types: '%s' from '%s'", empty_if_null(ss_a.c_str), empty_if_null(ss_b.c_str));

            ss_close(&ss_a);
            ss_close(&ss_b);
        }
    }

    type_destroy(&b_type_lvalue);
}

/*
* flow_expression_to_string — serialize an expression back to source text
* by walking its token range [first_token, last_token].
*
* Only FINAL, non-hidden tokens are included (same filter as
* get_code_as_compiler_see).  Space and newline flags are skipped so the
* result is a compact, single-line string — useful for diagnostics that
* want to quote the expression without re-introducing formatting noise.
*
* The caller owns the returned string and must free it, or pass it to
* ss_close when done.  Returns NULL when the expression has no tokens.
*/
void flow_expression_to_string(const struct expression* p_expression, struct osstream* ss)
{
    ss_clear(ss);

    /* the text as the user wrote it: macro names, not their expansion, with the original spacing */
    const struct token* current = p_expression->first_token;
    while (current && current != p_expression->last_token->next)
    {
        if (!(current->flags & TK_FLAG_MACRO_EXPANDED) &&
            !token_is_blank(current) &&
            current->type != TK_BEGIN_OF_FILE &&
            current->type != TK_NEWLINE &&
            current->type != TK_LINE_COMMENT &&
            current->type != TK_COMMENT)
        {
            if (ss->c_str != NULL && (current->flags & TK_FLAG_HAS_SPACE_BEFORE))
                ss_fprintf(ss, " ");
            ss_fprintf(ss, "%s", current->lexeme);
        }
        current = current->next;
    }

    if (ss->c_str != NULL)
        return;

    /* the whole expression is the expansion of an object-like macro such as NULL: name the macro */
    const struct token* p_before = p_expression->first_token->prev;
    while (p_before && (p_before->flags & TK_FLAG_MACRO_EXPANDED))
        p_before = p_before->prev;
    if (p_before &&
        p_before->type == TK_IDENTIFIER &&
        p_before->next &&
        (p_before->next->flags & TK_FLAG_MACRO_EXPANDED) &&
        p_expression->last_token->next &&
        !(p_expression->last_token->next->flags & TK_FLAG_MACRO_EXPANDED))
    {
        ss_fprintf(ss, "%s", p_before->lexeme);
        return;
    }

    /* the whole expression came from a macro expansion: describe it with the compiler's tokens */
    current = p_expression->first_token;
    while (current && current != p_expression->last_token->next)
    {
        if (!(current->flags & TK_C_BACKEND_FLAG_HIDE) &&
            current->type != TK_BEGIN_OF_FILE &&
            (current->flags & TK_FLAG_FINAL))
        {
            if (current->type == TK_LINE_COMMENT ||
                current->type == TK_COMMENT)
            {
                /* skip comments entirely */
            }
            else
            {
                ss_fprintf(ss, "%s", current->lexeme);
            }
        }
        current = current->next;
    }

    /*
        Nothing was FINAL -- a macro-expanded or synthesized expression, and
        the case that produced the "(null)" names. The text is still the best
        description available, so take it without the FINAL requirement.
    */
    if (ss->c_str == NULL)
    {
        current = p_expression->first_token;
        while (current && current != p_expression->last_token->next)
        {
            if (current->type != TK_BEGIN_OF_FILE &&
                current->type != TK_LINE_COMMENT &&
                current->type != TK_COMMENT)
            {
                ss_fprintf(ss, "%s", current->lexeme);
            }
            current = current->next;
        }
    }
    

    if (ss->c_str == NULL)
        ss_fprintf(ss, "%s", "?");

}
    