
#pragma safety enable


#include "version.h"
#include "cake_compat.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <time.h>
#include "codegen.h"
#include "error.h"
#include "expressions.h"
#include <ctype.h>

/* generated names: __cake_<kind><n> or __cake_<kind>_<name>; a user name or counter always follows a '_' (see manual 5.5) */

#define LITERAL_FUNCTION_BASE_NAME CAKE_PREFIX "fn"
#define COMPOUND_LITERAL_BASE_NAME CAKE_PREFIX "obj"
#define FUNC_NAME_BASE_NAME CAKE_PREFIX "func_"

/* kinds of block scope names made by generate_name */
#define CAKE_PREFIX_LOCAL CAKE_PREFIX "v"
#define CAKE_PREFIX_TMP CAKE_PREFIX "tmp"     /* value temporary, address never taken */
#define CAKE_PREFIX_FLAG CAKE_PREFIX "f"

#define CAKE_PREFIX_PARAMETER CAKE_PREFIX "p"   /* unnamed parameter */
#define CAKE_PREFIX_VM CAKE_PREFIX "vm"         /* captured size of a variably-modified type */
#define CAKE_PREFIX_MEMBER CAKE_PREFIX "m"      /* anonymous member */
#define CAKE_PREFIX_LABEL CAKE_PREFIX "L"       /* Prefix used to create labels */
#define CAKE_PREFIX_BITS CAKE_PREFIX "bits"     /* storage of lowered bit-fields, by byte offset */

#define IDENTATION_STR "    "

/* values stored in file_scope_declarator_map */
#define DECLARATOR_GENERATED 1           /* generated, but not as one of the cases below */
#define DECLARATOR_PROTOTYPE_GENERATED 2 /* function prototype generated on demand */
#define DECLARATOR_INITIALIZED 3         /* variable generated with its initializer */

void codegen_error(struct codegen_ctx* ctx, const struct token* _Opt p_token, const char* fmt, ...)
{
    ctx->error = true;
    if (ctx->p_report == NULL)
        return;

    char buffer[200] = { 0 };
    va_list args = { 0 };
    va_start(args, fmt);
    vsnprintf(buffer, sizeof buffer, fmt, args); //lint 35
    va_end(args);

    const char* file = (p_token && p_token->token_origin) ? p_token->token_origin->lexeme : "";
    pos_diagnostic(C_ERROR_CODEGEN_UNSUPPORTED, &ctx->options, ctx->p_report,
                   file, p_token ? p_token->line : 0, p_token ? p_token->col : 0, "%s", buffer);
}

static bool codegen_require_int128(struct codegen_ctx* ctx, const struct token* _Opt p_token, const char* what)
{
    if (ctx->options.platform.int128_n_bits >= 128)
        return true;

    codegen_error(ctx, p_token, "%s needs a 128-bit integer, not available on this target", what);
    return false;
}

static void emit_line_directive(const struct codegen_ctx* ctx,
                                struct osstream* oss,
                                const struct token* _Opt tk)
{
    if (!ctx->options.line_directives)
        return;

    if (tk == NULL)
        return;

    ss_fprintf(oss, "#line %d \"%s\"\n", tk->line, tk->token_origin ? tk->token_origin->lexeme : "");
}

static void vm_emit_snapshot_decls(struct codegen_ctx* ctx,
                                   struct osstream* oss_body,
                                   const struct type* p_type);

static void print_initializer(struct codegen_ctx* ctx,
                              struct osstream* oss,
                              struct init_declarator* p_init_declarator,
                              bool bstatic);

static bool is_all_zero(const struct object* object);
static void codegen_emit_stable_lvalue(struct codegen_ctx* ctx, struct osstream* text, struct expression* p_lvalue);
static void emmit_clear_declarator(struct codegen_ctx* ctx, struct osstream* ss, const char* name, const struct type* type);

void codegen_visit_ctx_destroy(_Dtor struct codegen_ctx* ctx)
{
    hashmap_destroy(&ctx->tag_names);
    hashmap_destroy(&ctx->structs_map);
    hashmap_destroy(&ctx->file_scope_declarator_map);
    hashmap_destroy(&ctx->instantiated_function_literals);
    hashmap_destroy(&ctx->atomic_helpers);
    ss_close(&ctx->atomic_helpers_text);
    ss_close(&ctx->atomic_helpers_declarations);
    ss_close(&ctx->block_scope_declarators);
    free(ctx->vm_snapshot_ids);
    ss_close(&ctx->add_this_before);
    ss_close(&ctx->add_this_before_external_decl);
    ss_close(&ctx->add_this_after_external_decl);

}
/* block scope temporary or flag; both kinds share the per-function counter */
static void generate_name(struct codegen_ctx* ctx, const char* kind, int sz, char* out)
{
    snprintf(out, sz, "%s%u", kind, ctx->cake_local_declarator_number++);
}

/* temporaries are declared register, except arrays; -no-register turns it off */
static void print_tmp_storage(const struct codegen_ctx* ctx, struct osstream* oss, const struct type* p_type)
{
    if (!ctx->options.no_register_temporaries && !type_is_array(p_type))
    {
        ss_fprintf(oss, "register ");
    }
}

int generate_file_scope_new_name(struct codegen_ctx* ctx, const char* current_name, int sz, char new_name[])
{
    struct map_entry* it =
        hashmap_find(&ctx->p_ast->file_scope.variables, current_name);
    while (it)
    {
        if (strcmp(current_name, it->key) == 0)
        {
            for (int i = 2; i < 1000000; )
            {
                snprintf(new_name, sz, "%s_%d", current_name, i);
                struct map_entry* it2 = hashmap_find(&ctx->p_ast->file_scope.variables, new_name);
                if (it2 == NULL)
                {
                    struct hash_item_set item = { 0 };
                    hashmap_set(&ctx->p_ast->file_scope.variables, new_name, &item);
                    hash_item_set_destroy(&item);
                    return 1;
                }

                if (i > 10000)
                    i += 1000;
                else if (i > 1000)
                    i += 100;
                else if (i > 100)
                    i += 10;
                else
                    i++;
            }
            assert(false);
        }
        it = it->next;
    }

    struct hash_item_set item = { 0 };
    hashmap_set(&ctx->p_ast->file_scope.variables, current_name, &item);
    hash_item_set_destroy(&item);

    snprintf(new_name, sz, "%s", current_name);

    return 1;
}

static void declarator_save_original_name(struct declarator* p_declarator)
{
    if (p_declarator->original_name == NULL && p_declarator->name_opt)
        p_declarator->original_name = strdup(p_declarator->name_opt->lexeme);
}

/* function part of a generated name: "f", "f_add" (local function add of f), "literal" */
static const char* generated_function_name_part(const struct declarator* _Opt p_function_opt)
{
    if (p_function_opt == NULL)
    {
        return "file";
    }

    if (p_function_opt->name_opt == NULL)
    {
        return "literal";
    }

    const char* name = p_function_opt->name_opt->lexeme;
    const size_t prefix_length = sizeof(CAKE_PREFIX) - 1;
    if (p_function_opt->declarator_renamed &&
        strncmp(name, CAKE_PREFIX, prefix_length) == 0)
    {
        return name + prefix_length;
    }

    return name;
}

int rename_file_scope_declarator_if_necessary(struct codegen_ctx* ctx, struct init_declarator* p_init_declarator)
{
    try
    {
        if (p_init_declarator->p_declarator->name_opt == NULL) throw;

        const char* current_name = p_init_declarator->p_declarator->name_opt->lexeme;
        char qualified_name[200] = { 0 };
        snprintf(qualified_name, sizeof(qualified_name), CAKE_PREFIX "%s_%s",
                 generated_function_name_part(ctx->p_current_function_opt), current_name);

        char new_name[220] = { 0 };
        struct map_entry* it =
            hashmap_find(&ctx->p_ast->file_scope.variables, qualified_name);
        while (it)
        {
            if (strcmp(qualified_name, it->key) == 0)
            {
                for (int i = 2; i < 1000000; )
                {
                    snprintf(new_name, sizeof(new_name), "%s_%d", qualified_name, i);
                    struct map_entry* it2 = hashmap_find(&ctx->p_ast->file_scope.variables, new_name);
                    if (it2 == NULL)
                    {
                        struct hash_item_set item = { 0 };
                        item.p_init_declarator = init_declarator_share(p_init_declarator);
                        hashmap_set(&ctx->p_ast->file_scope.variables, new_name, &item);
                        hash_item_set_destroy(&item);

                        p_init_declarator->p_declarator->declarator_renamed = true;
                        if (p_init_declarator->p_declarator->name_opt)
                        {
                            char* _Owner temp = strdup(new_name);
                            if (temp == NULL) throw;
                            declarator_save_original_name(p_init_declarator->p_declarator);
                            free(p_init_declarator->p_declarator->name_opt->lexeme);
                            p_init_declarator->p_declarator->name_opt->lexeme = temp;
                        }
                        return 1;
                    }

                    if (i > 10000)
                        i += 1000;
                    else if (i > 1000)
                        i += 100;
                    else if (i > 100)
                        i += 10;
                    else
                        i++;
                }
                assert(false);
            }
            it = it->next;
        }

        struct hash_item_set item = { 0 };
        item.p_init_declarator = init_declarator_share(p_init_declarator);
        hashmap_set(&ctx->p_ast->file_scope.variables, qualified_name, &item);
        hash_item_set_destroy(&item);

        p_init_declarator->p_declarator->declarator_renamed = true;
        if (p_init_declarator->p_declarator->name_opt)
        {
            char* _Owner temp = strdup(qualified_name);
            if (temp == NULL) throw;
            declarator_save_original_name(p_init_declarator->p_declarator);
            free(p_init_declarator->p_declarator->name_opt->lexeme);
            p_init_declarator->p_declarator->name_opt->lexeme = temp;
        }
    }
    catch
    {

    }
    return 1;
}

static struct struct_or_union_specifier* get_complete_struct_or_union_specifier2(struct struct_or_union_specifier* p_struct_or_union_specifier)
{
    struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier(p_struct_or_union_specifier);
    if (p_complete == NULL)
        p_complete = p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection;
    return p_complete;
}


struct struct_entry;

struct struct_entry_list
{
    struct struct_entry** _Owner data;
    int size;
    int capacity;
};

struct struct_entry
{
    /*
       true if the struct definition was already printed
    */
    bool definition_was_printed;

    /*
       true if the struct declaration was already printed
    */
    bool declaration_was_printed;

    struct struct_or_union_specifier* _Notnull p_struct_or_union_specifier;

    /*
     Structs that must be defined beforehand because we need the full definition.
    */
    struct struct_entry_list hard_dependencies;

    /*
       Structs that are used but only require a declaration, not a full definition.
    */

    struct struct_entry_list soft_dependencies;

    struct struct_entry* next;
};

void struct_entry_delete(struct struct_entry* _Opt _Owner p)
{
    if (p)
    {
        free(p->hard_dependencies.data);
        free(p->soft_dependencies.data);
        free(p);
    }
}

int struct_entry_list_reserve(struct struct_entry_list* p, int n)
{
    if (n > p->capacity)
    {
        if ((size_t)n > (SIZE_MAX / (sizeof(p->data[0]))))
        {
            return ERANGE;
        }

        void* _Owner pnew = realloc(p->data, n * sizeof(p->data[0]));
        if (pnew == NULL) return ENOMEM;

        p->data = pnew; //lint 26
        p->capacity = n;
    }
    return 0;
}

int struct_entry_list_push_back(struct struct_entry_list* p, struct struct_entry* book)
{
    if (p->size == INT_MAX)
    {
        return ERANGE;
    }

    if (p->size + 1 > p->capacity)
    {
        int new_capacity = 0;
        if (p->capacity > (INT_MAX - p->capacity / 2))
        {
            /*overflow*/
            new_capacity = INT_MAX;
        }
        else
        {
            new_capacity = p->capacity + p->capacity / 2;
            if (new_capacity < p->size + 1)
            {
                new_capacity = p->size + 1;
            }
        }

        int error = struct_entry_list_reserve(p, new_capacity);
        if (error != 0)
        {
            return error;
        }
    }

    p->data[p->size] = book; /*VIEW*/
    p->size++; //lint 33 assert

    return 0;
}

static void codegen_visit_function_body(struct codegen_ctx* ctx,
                                        struct osstream* oss,
                                        struct declarator* function_definition);

static void object_print_initialization_list(struct codegen_ctx* ctx, struct osstream* ss, struct object* object, bool* first, bool trim_tail);
static void codegen_visit_secondary_block(struct codegen_ctx* ctx, struct osstream* oss, struct secondary_block* p_secondary_block);
static void codegen_visit_init_declarator(struct codegen_ctx* ctx, struct osstream* oss, struct init_declarator* p_init_declarator, enum function_specifier_flags function_specifier_flags, enum storage_class_specifier_flags storage_class_specifier_flags);
static void codegen_visit_init_declarator_list(struct codegen_ctx* ctx, struct osstream* oss, struct init_declarator_list* p_init_declarator_list, enum function_specifier_flags function_specifier_flags, enum storage_class_specifier_flags storage_class_specifier_flags);
static void codegen_visit_compound_statement(struct codegen_ctx* ctx, struct osstream* oss, struct compound_statement* p_compound_statement, const struct osstream* _Opt parameters_vars, const struct osstream* _Opt parameters_init);
static void codegen_visit_statement(struct codegen_ctx* ctx, struct osstream* oss, struct statement* p_statement);
static void codegen_visit_unlabeled_statement(struct codegen_ctx* ctx, struct osstream* oss, struct unlabeled_statement* p_unlabeled_statement);
static void assign_each_member_from_initialization(struct codegen_ctx* ctx, struct osstream* ss, struct object* object,
                                                   const char* declarator_name,
                                                   bool all,
                                                   bool initialize_objects_that_does_not_have_initializer);

static void codegen_emit_member_assignments_from_constexpr(struct codegen_ctx* ctx, struct osstream* oss,
                                                           const char* dest_prefix, const struct object* dest, const struct object* source, bool* first);
static bool codegen_expr_takes_postfix_suffix(const struct expression* p_expression);

static void d_print_type_core(struct codegen_ctx* ctx, struct osstream* ss, struct type* p_type0, const char* _Opt name_opt, bool name_unnamed_parameters);
static void d_print_type(struct codegen_ctx* ctx,
                         struct osstream* ss,
                         struct type* p_type,
                         const char* _Opt name_opt,
                         bool print_storage_qualifier,
                         bool name_unnamed_parameters);

static void print_cast_array_to_vm(struct codegen_ctx* ctx, struct osstream* oss, struct type* p_type)
{
    assert(type_is_vm(p_type));

    /*
       Conversion from an array to a VM type requires a cast in the generated
       code because multidimensional arrays are reduced to a single dimension
       in VM types.

       Sample:


        void f(int n, int m, int (*p)[n][m]); -> void f(int n, int m, int (* p)[]);
        void f2(int n, int m, int a[n][m]);   -> void f2(int n, int m, int a[]);

        int main(void)
        {
            int a[3][4] = { 0 };
            f(3, 4, &a);           -> f(3, 4, (int (*)[]) &a);
            f2(3, 4, a);           -> f2(3, 4, (int *) a);
        }

    */
    ss_fprintf(oss, "(");
    if (type_is_array(p_type))
    {
        struct type t1 = get_array_item_type(p_type);

        while (type_is_array(&t1))
        {
            struct type t0;
            t0 = get_array_item_type(&t1);
            type_swap(&t0, &t1);
            type_destroy(&t0);
        }

        struct type t2 = type_add_pointer(&t1);
        d_print_type(ctx, oss, &t2, NULL, false, false);
        type_destroy(&t1);
        type_destroy(&t2);
    }
    else
    {
        d_print_type(ctx, oss, p_type, NULL, false, false);
    }
    ss_fprintf(oss, ") ");
}

static void print_identation_core(struct osstream* ss, int indentation)
{
    for (int i = 0; i < indentation; i++)
    {
        ss_fprintf(ss, IDENTATION_STR);
    }
}

static void print_identation(const struct codegen_ctx* ctx, struct osstream* oss)
{
    for (int i = 0; i < ctx->indentation; i++)
    {
        ss_fprintf(oss, IDENTATION_STR);
    }
}

/*
  Prints the declarations hoisted to the start of a block, one per line, and
  a blank line after them. Each line was indented where the declaration was
  needed, which can be deeper than the block (the temporary of
  "if (x) return y;" with a pending defer): they are printed with
  'indentation', the one of the items of the block.
*/
static void codegen_print_block_scope_declarators(const struct codegen_ctx* ctx, struct osstream* oss, int indentation)
{
    const char* p = ctx->block_scope_declarators.c_str;
    if (p == NULL)
        return;

    while (*p)
    {
        while (*p == ' ' || *p == '\t')
            p++;

        const char* end = p;
        while (*end && *end != '\n')
            end++;

        if (end > p)
        {
            print_identation_core(oss, indentation);
            ss_fprintf(oss, "%.*s", (int)(end - p), p);
        }

        if (*end == '\n')
        {
            ss_fprintf(oss, "\n");
            end++;
        }
        p = end;
    }
    ss_fprintf(oss, "\n");
}

static void il_print_defer_new(struct codegen_ctx* ctx, struct osstream* oss, struct defer_list_item* p_item)
{
    if (p_item->defer_statement == NULL)
        return;

    if (p_item->defer_statement->unlabeled_statement)
    {
        codegen_visit_unlabeled_statement(ctx, oss, p_item->defer_statement->unlabeled_statement);
    }
}

static int il_defer_count(struct defer_list* p_defer_list)
{
    int count = 0;
    struct defer_list_item* p_item = p_defer_list->head;
    while (p_item)
    {
        if (p_item->defer_statement) count++;
        p_item = p_item->next;
    }
    return count;
}

static void il_print_defer_list(struct codegen_ctx* ctx, struct osstream* oss, struct defer_list* p_defer_list, const struct token* position)
{
    struct defer_list_item* p_item = p_defer_list->head;
    while (p_item)
    {
        il_print_defer_new(ctx, oss, p_item);
        p_item = p_item->next;
    }

    emit_line_directive(ctx, oss, position);
}

static void codegen_visit_expression(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression);

/* const/constexpr arithmetic object whose every use is replaced by its value: the object is not generated */
static bool declarator_is_folded_away(const struct declarator* p_declarator)
{
    const struct type* p_type = &p_declarator->object.type;
    return (type_is_constexpr(p_type) || type_is_const(p_type)) &&
        type_is_arithmetic(p_type) &&
        !(p_type->type_qualifier_flags & (TYPE_QUALIFIER_VOLATILE | TYPE_QUALIFIER__ATOMIC)) &&
        !(p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_ODR_USED) &&
        object_has_constant_value(&p_declarator->object);
}

static void expression_to_bool_value(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{
    if (object_has_constant_value(&p_expression->object))
    {
        if (object_is_true(&p_expression->object))
        {
            ss_fprintf(oss, "1");
        }
        else
        {
            ss_fprintf(oss, "0");
        }
    }
    else
    {
        if (type_is_bool(&p_expression->object.type) ||
            type_is_essential_bool(&p_expression->object.type))
        {
            codegen_visit_expression(ctx, oss, p_expression);
        }
        else
        {
            switch (p_expression->expression_type)
            {
            case EXPR_EQUALITY_EQUAL:
            case EXPR_EQUALITY_NOT_EQUAL:
            case EXPR_AND:
            case EXPR_EXCLUSIVE_OR:
            case EXPR_INCLUSIVE_OR:
            case EXPR_LOGICAL_OR:
            case EXPR_LOGICAL_AND:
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
            case EXPR_EXPRESSION:
            case EXPR_CONDITIONAL:
                ss_fprintf(oss, "((");
                codegen_visit_expression(ctx, oss, p_expression);
                ss_fprintf(oss, ") != 0)");
                break;
            default:
                //we are taking some risks eliminating () to make it easier to read.
                //external ()  are optional, but I think it makes it clear.
                ss_fprintf(oss, "(");
                codegen_visit_expression(ctx, oss, p_expression);
                ss_fprintf(oss, " != 0)");
                break;
            }

        }
    }
}

static struct member_declarator* find_member_declarator_name_by_index(struct struct_or_union_specifier* p_complete_owner,
                                                                           int member_index,
                                                                           char name[100],
                                                                           int* p_count,
                                                                           struct struct_or_union_specifier** pp_owner)
{
    try
    {
        struct member_declaration_list* list = &p_complete_owner->member_declaration_list;
        if (list->head == NULL)
            return NULL;

        int no_name_index = 0;

        struct member_declaration* p_member_declaration = list->head;
        while (p_member_declaration)
        {
            struct member_declarator* p_member_declarator = NULL;

            if (p_member_declaration->member_declarator_list_opt)
            {
                p_member_declarator = p_member_declaration->member_declarator_list_opt->head;

                while (p_member_declarator)
                {
                    if (p_member_declarator->declarator)
                    {
                        if (member_index == *p_count)
                        {
                            /* a named member declarator always has its name */
                            if (p_member_declarator->declarator->name_opt == NULL) throw;

                            snprintf(name, 100, "%s", p_member_declarator->declarator->name_opt->lexeme);
                            *pp_owner = p_complete_owner;
                            return p_member_declarator;
                        }
                    }
                    (*p_count)++;
                    p_member_declarator = p_member_declarator->next;
                }
            }
            else if (p_member_declaration->specifier_qualifier_list)
            {
                if (p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
                {
                    struct struct_or_union_specifier* p_complete =
                        get_complete_struct_or_union_specifier(p_member_declaration->specifier_qualifier_list->struct_or_union_specifier);

                    /* every anonymous struct takes an index, found or not (d_print_struct names them __cake_m0, __cake_m1...) */
                    const int this_index = no_name_index++;
                    if (p_complete)
                    {
                        char mname[100] = { 0 };
                        p_member_declarator = find_member_declarator_name_by_index(p_complete, member_index, mname, p_count, pp_owner);
                        if (p_member_declarator)
                        {
                            snprintf(name, 100, CAKE_PREFIX_MEMBER "%d.%s", this_index, mname);
                            return p_member_declarator;
                        }
                    }
                }
            }

            p_member_declaration = p_member_declaration->next;
        }
        return NULL;
    }
    catch
    {

    }
    return NULL;
}

/*
  Finds member 'index' of p_type. name is its spelling in the generated code
  ("x", or "__cake_m0.x" inside an anonymous struct); *pp_member and *pp_owner are
  its declarator and the struct that directly contains it.
*/
static int find_member_name(const struct type* p_type,
                            int index,
                            char name[100],
                            struct member_declarator** pp_member,
                            struct struct_or_union_specifier** pp_owner)
{
    if (!type_is_struct_or_union(p_type))
        return 1;

    assert(p_type->struct_or_union_specifier != NULL);

    struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier(p_type->struct_or_union_specifier); //lint 35 (assert)

    /* abstract struct: its members are printed as members of the first listed struct, without a prefix */
    if (p_complete && struct_or_union_specifier_is_short(p_complete))
    {
        p_complete = get_short_struct_first_struct(p_complete);
    }

    if (p_complete)
    {
        int count = 0;
        struct struct_or_union_specifier* p_owner = p_complete;
        struct member_declarator* p =
            find_member_declarator_name_by_index(p_complete, index, name, &count, &p_owner);
        if (p)
        {
            *pp_member = p;
            *pp_owner = p_owner;
            return 0;
        }
    }
    return 1;
}

/*
  -no-bitfields

  The bitfields of a struct are replaced by plain unsigned members that cover
  the same bytes. A "run" is a sequence of bitfields with no other member
  between them; its bytes go from the end of the member before it up to the
  start of the member after it (or the end of the struct). In a union every
  bitfield is at offset 0 and the run is the whole union.

  The run is tiled from its first byte with the largest unsigned type that is
  naturally aligned there, still fits in the run and is not more aligned than
  the struct; each tile is named __cake_bits<byte offset>. Bit offsets come from
  get_sizeof_struct, so the layout is the one of the target. Bit 0 is the low
  bit of the lowest byte (little endian).

  A read is the tiles that hold the field, shifted down and joined with '|',
  then wrapped to the field width like a _BitInt (codegen_emit_wrap_text).
*/

static void codegen_emit_wrap_text(const struct codegen_ctx* ctx,
                                   struct osstream* oss,
                                   const char* lowered,
                                   int width,
                                   bool is_unsigned,
                                   const char* text,
                                   bool source_is_floating,
                                   bool text_is_unsigned);

static const char* codegen_unsigned_type_of_size(const struct codegen_ctx* ctx, size_t size)
{
    const struct platform* p = &ctx->options.platform;
    if ((size_t)p->char_n_bits / 8 == size) return "unsigned char";
    if ((size_t)p->short_n_bits / 8 == size) return "unsigned short";
    if ((size_t)p->int_n_bits / 8 == size) return "unsigned int";
    if ((size_t)p->long_long_n_bits / 8 == size) return "unsigned long long";
    return NULL;
}

static size_t codegen_bitfield_tile_size(const struct codegen_ctx* ctx, size_t pos, size_t end, size_t cap)
{
    size_t size = cap;
    while (size > 1 && (pos % size != 0 || pos + size > end || codegen_unsigned_type_of_size(ctx, size) == NULL))
        size /= 2;
    return size;
}

static struct type codegen_make_struct_type(struct struct_or_union_specifier* p_complete)
{
    struct type t = { 0 };
    t.category = TYPE_CATEGORY_ITSELF;
    t.struct_or_union_specifier = p_complete;
    t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;
    return t;
}

/*
  Byte range [*p_start, *p_end) of the run that holds p_target, and *p_cap,
  the largest tile size. Returns false when the run cannot be found: the
  bitfield is then kept as a bitfield (a run followed by an anonymous struct,
  whose offset get_sizeof_struct does not record).
*/
static bool codegen_bitfield_run(const struct codegen_ctx* ctx,
                                 struct struct_or_union_specifier* p_complete,
                                 const struct member_declarator* p_target,
                                 size_t* p_start,
                                 size_t* p_end,
                                 size_t* p_cap)
{
    const struct platform* const target = &ctx->options.platform;

    struct type struct_type = codegen_make_struct_type(p_complete);
    size_t struct_size = 0;
    const bool layout_ok = type_get_sizeof(&struct_type, &struct_size, target) == SIZEOF_RESULT_OK; /* also writes bit_offset */
    const size_t struct_align = type_get_alignof(&struct_type, target);
    type_destroy(&struct_type);

    if (!layout_ok)
        return false;

    *p_cap = 1;
    while (*p_cap * 2 <= 8 && *p_cap * 2 <= struct_align)
        *p_cap *= 2;

    if (struct_or_union_specifier_is_union(p_complete))
    {
        *p_start = 0;
        *p_end = struct_size;
        return true;
    }

    size_t cursor = 0;     /* end of the last non-bitfield member */
    size_t run_start = 0;
    bool run_open = false;
    bool found = false;

    struct member_declaration* d = p_complete->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->constant_expression)
                {
                    if (!run_open)
                    {
                        run_open = true;
                        run_start = cursor;
                    }
                    if (md == p_target)
                        found = true;
                }
                else if (md->declarator)
                {
                    const size_t offset = md->bit_offset / 8;
                    if (run_open && found)
                    {
                        *p_start = run_start;
                        *p_end = offset;
                        return true;
                    }
                    run_open = false;

                    size_t item_size = 0;
                    if (type_get_sizeof(&md->declarator->object.type, &item_size, target) != SIZEOF_RESULT_OK)
                        item_size = 0; /* flexible array member */
                    cursor = offset + item_size;
                }
                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list &&
                 d->specifier_qualifier_list->struct_or_union_specifier)
        {
            if (run_open)
                return false;

            struct type t = codegen_make_struct_type(d->specifier_qualifier_list->struct_or_union_specifier);
            size_t align = type_get_alignof(&t, target);
            if (p_complete->pack_alignment > 0 && align > p_complete->pack_alignment)
                align = p_complete->pack_alignment;
            size_t item_size = 0;
            type_get_sizeof(&t, &item_size, target);
            type_destroy(&t);

            if (align > 0 && cursor % align != 0)
                cursor += align - (cursor % align);
            cursor += item_size;
        }
        d = d->next;
    }

    if (run_open && found)
    {
        *p_start = run_start;
        *p_end = struct_size;
        return true;
    }
    return false;
}

static bool codegen_is_lowered_bitfield(const struct codegen_ctx* ctx,
                                        struct struct_or_union_specifier* p_owner,
                                        const struct member_declarator* p_member)
{
    size_t start = 0, end = 0, cap = 0;
    return ctx->options.no_bitfields &&
        p_member->constant_expression != NULL &&
        codegen_bitfield_run(ctx, p_owner, p_member, &start, &end, &cap);
}

/* Prints the tiles of a run, returns the largest tile size */
static size_t codegen_print_bitfield_tiles(const struct codegen_ctx* ctx, struct osstream* ss, size_t start, size_t end, size_t cap)
{
    size_t largest = 0;
    size_t pos = start;
    while (pos < end)
    {
        const size_t size = codegen_bitfield_tile_size(ctx, pos, end, cap);
        const char* type_name = codegen_unsigned_type_of_size(ctx, size);
        ss_fprintf(ss, IDENTATION_STR "%s " CAKE_PREFIX_BITS "%zu;\n", type_name ? type_name : "unsigned char", pos);
        if (size > largest)
            largest = size;
        pos += size;
    }
    return largest;
}

/* the type of the value of bitfield p_member after the integer promotions */
static void codegen_print_bitfield_promoted_type(struct codegen_ctx* ctx,
                                                 struct osstream* oss,
                                                 struct member_declarator* p_member)
{
    if (p_member->declarator == NULL || p_member->constant_expression == NULL)
    {
        assert(0);
        return;
    }

    struct type* p_type = &p_member->declarator->object.type;
    const int width = (int)object_to_unsigned_long_long(&p_member->constant_expression->object);
    const int int_bits = ctx->options.platform.int_n_bits;
    const bool is_unsigned = type_is_bool(p_type) || (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED);

    if (is_unsigned && ctx->options.platform.dialect_msvc_like_bitfield_promotion)
    {
        d_print_type(ctx, oss, p_type, NULL, false, false); /* MSVC: an unsigned bit-field keeps its type (type_bitfield_value_promotion) */
    }
    else if (is_unsigned ? width < int_bits : width <= int_bits)
    {
        ss_fprintf(oss, "int");
    }
    else if (is_unsigned && width == int_bits)
    {
        ss_fprintf(oss, "unsigned int");
    }
    else
    {
        d_print_type(ctx, oss, p_type, NULL, false, false);
    }
}

/*
  Emits the value of bitfield p_member. base is the text before the tile
  name, e.g. "s." or "p->__cake_m0.".
*/
static void codegen_emit_bitfield_read(struct codegen_ctx* ctx,
                                       struct osstream* oss,
                                       const char* base,
                                       struct struct_or_union_specifier* p_owner,
                                       struct member_declarator* p_member)
{
    size_t start = 0, end = 0, cap = 0;
    if (p_member->constant_expression == NULL ||
        p_member->declarator == NULL ||
        !codegen_bitfield_run(ctx, p_owner, p_member, &start, &end, &cap))
    {
        return;
    }

    const struct type* p_type = &p_member->declarator->object.type;
    const int width = (int)object_to_unsigned_long_long(&p_member->constant_expression->object);
    const size_t first_bit = p_member->bit_offset;
    const int int_bits = ctx->options.platform.int_n_bits;
    const bool is_unsigned = type_is_bool(p_type) || (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED);

    /* a tile shifted left is first converted to a type that holds the result */
    const char* const acc_type = (end - start) * 8 > (size_t)int_bits ? "unsigned long long" : "unsigned";

    struct osstream text = { 0 };
    int parts = 0;
    size_t pos = start;
    while (pos < end)
    {
        const size_t size = codegen_bitfield_tile_size(ctx, pos, end, cap);
        const size_t tile_first_bit = pos * 8;
        if (tile_first_bit + size * 8 > first_bit && tile_first_bit < first_bit + (size_t)width)
        {
            if (parts > 0)
                ss_fprintf(&text, " | ");

            if (first_bit > tile_first_bit)
            {
                ss_fprintf(&text, "(%s" CAKE_PREFIX_BITS "%zu >> %zu)", base, pos, first_bit - tile_first_bit);
            }
            else if (first_bit < tile_first_bit)
            {
                ss_fprintf(&text, "((%s)%s" CAKE_PREFIX_BITS "%zu << %zu)", acc_type, base, pos, tile_first_bit - first_bit);
            }
            else
            {
                ss_fprintf(&text, "%s" CAKE_PREFIX_BITS "%zu", base, pos);
            }
            parts++;
        }
        pos += size;
    }

    /* 'text & MASK' follows: more than one part needs parentheses */
    struct osstream value = { 0 };
    if (parts > 1)
        ss_fprintf(&value, "(%s)", empty_if_null(text.c_str));
    else if (text.c_str != NULL)
        ss_fprintf(&value, "%s", text.c_str);

    struct osstream lowered = { 0 };
    codegen_print_bitfield_promoted_type(ctx, &lowered, p_member);

    /* the tiles are unsigned, a narrower one is promoted to a nonnegative int */
    if (value.c_str != NULL && lowered.c_str != NULL)
        codegen_emit_wrap_text(ctx, oss, lowered.c_str, width, is_unsigned, value.c_str, false, true);

    ss_close(&lowered);
    ss_close(&value);
    ss_close(&text);
}

/*
  true when a bitfield of p_owner that is before p_member (lower bit offset)
  has bits in the tile [tile_first_bit, tile_first_bit + tile_bits)
*/
static bool codegen_tile_has_earlier_bitfield(struct struct_or_union_specifier* p_owner,
                                              const struct member_declarator* p_member,
                                              size_t tile_first_bit,
                                              size_t tile_bits)
{
    struct member_declaration* d = p_owner->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md != p_member && md->constant_expression && md->bit_offset < p_member->bit_offset)
                {
                    const size_t width = (size_t)object_to_unsigned_long_long(&md->constant_expression->object);
                    if (width > 0 && md->bit_offset < tile_first_bit + tile_bits && md->bit_offset + width > tile_first_bit)
                        return true;
                }
                md = md->next;
            }
        }
        d = d->next;
    }
    return false;
}

/*
  Stores 'value' in bitfield p_member:

    (tile = (tile & ~M) | ((ACC)value << s & M), ..., read)

  one assignment for each tile that holds the field; the read at the end
  (the value of the assignment) is emitted only when yield_value is true.
  A field that fills the tile is 'tile = value'. When p_constant is an
  integer constant the shifted and masked value is computed here.

  fresh: the object is being initialized member by member and its tiles have
  no value yet; the first field of each tile (lowest offset) writes it whole,
  'tile = (ACC)value << s & M', without reading it.

  'value' must be a primary expression or parenthesized; it is emitted once
  per tile, a field in a single tile (the usual case) evaluates it once.
*/
static void codegen_emit_bitfield_store(struct codegen_ctx* ctx,
                                        struct osstream* oss,
                                        const char* base,
                                        struct struct_or_union_specifier* p_owner,
                                        struct member_declarator* p_member,
                                        const char* value,
                                        bool value_is_floating,
                                        const struct object* _Opt p_constant,
                                        bool yield_value,
                                        bool fresh)
{
    size_t start = 0, end = 0, cap = 0;
    if (p_member->constant_expression == NULL ||
        p_member->declarator == NULL ||
        !codegen_bitfield_run(ctx, p_owner, p_member, &start, &end, &cap))
    {
        return;
    }

    const int width = (int)object_to_unsigned_long_long(&p_member->constant_expression->object);
    const size_t first_bit = p_member->bit_offset;
    const unsigned long long field_mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
    const int int_bits = ctx->options.platform.int_n_bits;
    const bool is_bool = type_is_bool(&p_member->declarator->object.type);

    /* p_constant can be a made object with no type: any non floating constant */
    const bool is_constant = p_constant != NULL &&
        object_has_constant_value(p_constant) &&
        !type_is_floating_point(&p_constant->type);

    unsigned long long constant_bits = 0;
    if (is_constant)
    {
        assert(p_constant != NULL);
        constant_bits = type_is_signed_integer(&p_constant->type) ?
            (unsigned long long)object_to_signed_long_long(p_constant) :
            object_to_unsigned_long_long(p_constant); //lint 35 33 35 assert line 990
        if (is_bool)
            constant_bits = constant_bits != 0;
        constant_bits &= field_mask;
    }

    struct osstream converted = { 0 };
    if (is_bool)
        ss_fprintf(&converted, "(%s != 0)", value);
    else if (value_is_floating)
        ss_fprintf(&converted, "(long long)%s", value);
    else
        ss_fprintf(&converted, "%s", value);

    int assignments = 0;
    ss_fprintf(oss, "(");
    size_t pos = start;
    while (pos < end && converted.c_str != NULL)
    {
        const size_t size = codegen_bitfield_tile_size(ctx, pos, end, cap);
        const size_t tile_first_bit = pos * 8;
        if (tile_first_bit + size * 8 > first_bit && tile_first_bit < first_bit + (size_t)width)
        {
            const bool tile_fits_int = size * 8 <= (size_t)int_bits;
            const char* const acc_type = tile_fits_int ? "unsigned" : "unsigned long long";
            const char* const suffix = tile_fits_int ? "U" : "ULL";
            const unsigned long long tile_all = (size >= 8) ? ~0ULL : ((1ULL << (size * 8)) - 1);
            const bool shift_left = first_bit >= tile_first_bit;
            const size_t shift = shift_left ? first_bit - tile_first_bit : tile_first_bit - first_bit;
            const unsigned long long tile_mask =
                (shift_left ? field_mask << shift : field_mask >> shift) & tile_all;
            const bool fills_tile = tile_mask == tile_all;
            const bool first_write = fresh && !codegen_tile_has_earlier_bitfield(p_owner, p_member, tile_first_bit, size * 8);
            const unsigned long long constant_tile_bits =
                (shift_left ? constant_bits << shift : constant_bits >> shift) & tile_mask;

            /* the field bits of the new value, at their place in the tile */
            struct osstream bits = { 0 };
            if (is_constant)
                ss_fprintf(&bits, "0x%llx%s", constant_tile_bits, suffix);
            else if (shift == 0)
                ss_fprintf(&bits, "(%s)%s", acc_type, converted.c_str);
            else
                ss_fprintf(&bits, "((%s)%s %s %zu)", acc_type, converted.c_str, shift_left ? "<<" : ">>", shift);

            if (bits.c_str != NULL)
            {
                if (assignments > 0)
                    ss_fprintf(oss, ", ");
                assignments++;

                if (fills_tile || (is_constant && first_write))
                    ss_fprintf(oss, "%s" CAKE_PREFIX_BITS "%zu = %s", base, pos, bits.c_str);
                else if (first_write)
                    ss_fprintf(oss, "%s" CAKE_PREFIX_BITS "%zu = %s & 0x%llx%s", base, pos, bits.c_str, tile_mask, suffix);
                else if (is_constant && constant_tile_bits == 0)
                    ss_fprintf(oss, "%s" CAKE_PREFIX_BITS "%zu &= 0x%llx%s", base, pos, ~tile_mask & tile_all, suffix);
                else if (is_constant)
                    ss_fprintf(oss, "%s" CAKE_PREFIX_BITS "%zu = (%s" CAKE_PREFIX_BITS "%zu & 0x%llx%s) | %s",
                               base, pos, base, pos, ~tile_mask & tile_all, suffix, bits.c_str);
                else
                    ss_fprintf(oss, "%s" CAKE_PREFIX_BITS "%zu = (%s" CAKE_PREFIX_BITS "%zu & 0x%llx%s) | (%s & 0x%llx%s)",
                               base, pos, base, pos, ~tile_mask & tile_all, suffix, bits.c_str, tile_mask, suffix);
            }
            ss_close(&bits);
        }
        pos += size;
    }
    if (yield_value)
    {
        ss_fprintf(oss, ", ");
        codegen_emit_bitfield_read(ctx, oss, base, p_owner, p_member);
    }
    ss_fprintf(oss, ")");

    ss_close(&converted);
}

/*
  A bitfield access 'left.name' or 'left->name' under -no-bitfields.
  base is the text before the tile name: left, the operator and the
  anonymous struct path of name ("p->__cake_m0.").
*/
struct codegen_bitfield_access
{
    struct osstream base;
    struct struct_or_union_specifier* p_owner;
    struct member_declarator* p_member;
};

static bool codegen_bitfield_access_from_member(const struct codegen_ctx* ctx,
                                                struct codegen_bitfield_access* p_access,
                                                const struct type* p_struct_type,
                                                int member_index,
                                                const char* left_text,
                                                const char* op,
                                                char name[100])
{
    struct member_declarator* p_member = NULL;
    struct struct_or_union_specifier* p_owner = NULL;
    if (find_member_name(p_struct_type, member_index, name, &p_member, &p_owner) != 0)
        return false;

    if (p_member == NULL || p_owner == NULL || !codegen_is_lowered_bitfield(ctx, p_owner, p_member))
        return false;

    const char* last_dot = strrchr(name, '.');
    const int path_length = last_dot ? (int)(last_dot - name) + 1 : 0;
    ss_fprintf(&p_access->base, "%s%s%.*s", left_text, op, path_length, name);
    p_access->p_owner = p_owner;
    p_access->p_member = p_member;
    return p_access->base.c_str != NULL;
}

/* true when p_expression is a bitfield access lowered by -no-bitfields */
static bool codegen_bitfield_access(struct codegen_ctx* ctx,
                                    struct codegen_bitfield_access* p_access,
                                    struct expression* p_expression)
{
    if (!ctx->options.no_bitfields || p_expression->left == NULL)
        return false;

    if (p_expression->expression_type != EXPR_POSTFIX_DOT &&
        p_expression->expression_type != EXPR_POSTFIX_ARROW)
        return false;

    const bool arrow = p_expression->expression_type == EXPR_POSTFIX_ARROW;
    struct type t = !arrow ? type_dup(&p_expression->left->object.type) :
        type_is_array(&p_expression->left->object.type) ?
        get_array_item_type(&p_expression->left->object.type) :
        type_remove_pointer(&p_expression->left->object.type);

    char name[100] = { 0 };
    bool result = false;

    /* the left operand is visited only for a bitfield (a visit can hoist code) */
    struct member_declarator* p_member = NULL;
    struct struct_or_union_specifier* p_owner = NULL;
    if (find_member_name(&t, p_expression->member_index, name, &p_member, &p_owner) == 0 &&
        p_member && p_owner && codegen_is_lowered_bitfield(ctx, p_owner, p_member))
    {
        /* the base text is written more than once: an operand with side effects ("s[i++].bf = 1") is evaluated once */
        struct osstream left = { 0 };
        if (arrow && expression_has_side_effects(p_expression->left))
        {
            char pointer_name[100] = { 0 };
            generate_name(ctx, CAKE_PREFIX_TMP, sizeof pointer_name, pointer_name);
            struct osstream decl = { 0 };
            print_identation_core(&decl, ctx->indentation);
            print_tmp_storage(ctx, &decl, &p_expression->left->object.type);
            d_print_type(ctx, &decl, &p_expression->left->object.type, pointer_name, false, false);
            ss_fprintf(&decl, ";\n");
            ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
            ss_close(&decl);

            struct osstream pointer_value = { 0 };
            codegen_visit_expression(ctx, &pointer_value, p_expression->left);
            print_identation_core(&ctx->add_this_before, ctx->indentation);
            ss_fprintf(&ctx->add_this_before, "%s = %s;\n", pointer_name, empty_if_null(pointer_value.c_str));
            ss_close(&pointer_value);
            ss_fprintf(&left, "%s", pointer_name);
        }
        else
        {
            codegen_emit_stable_lvalue(ctx, &left, p_expression->left);
        }
        if (left.c_str != NULL)
            result = codegen_bitfield_access_from_member(ctx, p_access, &t, p_expression->member_index, left.c_str, arrow ? "->" : ".", name);
        ss_close(&left);
    }
    type_destroy(&t);
    return result;
}

/*
  'a = b', 'a op= b', '++a', 'a++' on a lowered bitfield. op is NULL for '=';
  p_right is NULL for ++ and -- (the operand is 1). A postfix operation yields
  the old value as wrap(new -+ 1), like _BitInt.
  The left operand is emitted more than once.
*/
static void codegen_emit_bitfield_assignment(struct codegen_ctx* ctx,
                                             struct osstream* oss,
                                             struct codegen_bitfield_access* p_access,
                                             const char* _Opt op,
                                             struct expression* _Opt p_right,
                                             bool postfix,
                                             bool yield_value)
{
    assert(p_access->p_owner != NULL && p_access->p_member != NULL && p_access->base.c_str != NULL);

    struct osstream value = { 0 };
    bool value_is_floating = false;

    /* value is parenthesized: "(right)" or "(read op right)" */
    ss_fprintf(&value, "(");
    if (op != NULL)
    {
        codegen_emit_bitfield_read(ctx, &value, p_access->base.c_str, p_access->p_owner, p_access->p_member); //lint 35 35 35 assert line 1158
        ss_fprintf(&value, " %s ", op);
    }

    if (p_right)
    {
        if (op != NULL)
            ss_fprintf(&value, "(");
        codegen_visit_expression(ctx, &value, p_right);
        if (op != NULL)
            ss_fprintf(&value, ")");
        value_is_floating = type_is_floating_point(&p_right->object.type);
    }
    else
    {
        ss_fprintf(&value, "1");
    }
    ss_fprintf(&value, ")");

    /* 'a = constant': the new tile bits are computed here */
    const struct object* p_constant = (op == NULL && p_right != NULL) ? &p_right->object : NULL;

    if (value.c_str != NULL)
    {
        if (postfix && yield_value)
        {
            /* (store, wrap(new -+ 1)) */
            struct osstream new_value = { 0 };
            codegen_emit_bitfield_store(ctx, &new_value, p_access->base.c_str, p_access->p_owner, p_access->p_member, value.c_str, false, NULL, true, false); //lint 35 35 35 assert line 1158
            ss_fprintf(&new_value, strcmp(op ? op : "+", "+") == 0 ? " - 1" : " + 1");

            if (p_access->p_member->declarator && p_access->p_member->constant_expression) //lint 33 33 assert line 1158
            {
                const struct type* p_type = &p_access->p_member->declarator->object.type; //lint 33 assert line 1158
                const bool is_unsigned = type_is_bool(p_type) || (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED);
                const int width = (int)object_to_unsigned_long_long(&p_access->p_member->constant_expression->object); //lint 33 assert line 1158
                struct osstream lowered = { 0 };
                codegen_print_bitfield_promoted_type(ctx, &lowered, p_access->p_member); //lint 35 assert line 1158
                if (new_value.c_str != NULL && lowered.c_str != NULL)
                    codegen_emit_wrap_text(ctx, oss, lowered.c_str, width, is_unsigned, new_value.c_str, false, false);
                ss_close(&lowered);
            }
            ss_close(&new_value);
        }
        else
        {
            codegen_emit_bitfield_store(ctx, oss, p_access->base.c_str, p_access->p_owner, p_access->p_member, value.c_str, value_is_floating, p_constant, yield_value, false); //lint 35 35 35 assert line 1158
        }
    }

    ss_close(&value);
}

/*
  The member declarator of member object 'index' of a struct (objects are
  made one per member declarator with a declarator and one per anonymous
  struct, in order; see make_object_ptr_core). NULL for an anonymous struct.
*/
static struct member_declarator* codegen_member_declarator_of_object_index(struct struct_or_union_specifier* p_complete, int index)
{
    int count = 0;
    struct member_declaration* d = p_complete->member_declaration_list.head;
    while (d)
    {
        if (d->member_declarator_list_opt)
        {
            struct member_declarator* md = d->member_declarator_list_opt->head;
            while (md)
            {
                if (md->declarator)
                {
                    if (count == index)
                        return md;
                    count++;
                }
                md = md->next;
            }
        }
        else if (d->specifier_qualifier_list && d->specifier_qualifier_list->struct_or_union_specifier)
        {
            if (count == index)
                return NULL;
            count++;
        }
        d = d->next;
    }
    return NULL;
}

/*
  Prints the generated-code spelling of the path from p_stop (exclusive, NULL
  for the root) to p_object, e.g. ".a.__cake_m0.x". An anonymous struct member has
  the designator of its parent; codegen names it __cake_mN (see struct printing).
*/
static void codegen_print_designator(struct osstream* ss, const struct object* p_object, const struct object* _Opt p_stop)
{
    const struct object* p_parent = p_object->parent;
    const char* designator = p_object->member_designator ? p_object->member_designator : "";
    if (p_parent == NULL)
    {
        ss_fprintf(ss, "%s", designator);
        return;
    }
    if (p_parent != p_stop)
        codegen_print_designator(ss, p_parent, p_stop);

    const char* parent_designator = p_parent->member_designator ? p_parent->member_designator : "";
    const size_t parent_len = strlen(parent_designator);
    const char* suffix = strncmp(designator, parent_designator, parent_len) == 0 ? designator + parent_len : designator;

    if (suffix[0] == '\0' && type_is_struct_or_union(&p_object->type) && type_is_struct_or_union(&p_parent->type))
    {
        int index = 0;
        const struct object* p = p_parent->members.head;
        while (p && p != p_object)
        {
            const char* d = p->member_designator ? p->member_designator : "";
            if (type_is_struct_or_union(&p->type) && strcmp(d, parent_designator) == 0)
                index++;
            p = p->next;
        }
        ss_fprintf(ss, "." CAKE_PREFIX_MEMBER "%d", index);
        return;
    }
    ss_fprintf(ss, "%s", suffix);
}

/* p_object is a member object that is a lowered bitfield: its struct and declarator */
static bool codegen_object_is_lowered_bitfield(const struct codegen_ctx* ctx,
                                               const struct object* p_object,
                                               struct struct_or_union_specifier** pp_owner,
                                               struct member_declarator** pp_member)
{
    /*
       the member declarator says if it is a bitfield: the type of the object
       of an enum bitfield ("enum E e : 2") is not marked as one
    */
    if (!ctx->options.no_bitfields || p_object->parent == NULL)
        return false;

    const struct object* p_parent = p_object->parent;
    if (!type_is_struct_or_union(&p_parent->type) || p_parent->type.struct_or_union_specifier == NULL)
        return false;

    struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier(p_parent->type.struct_or_union_specifier);
    if (p_complete == NULL)
        return false;

    int index = 0;
    const struct object* p = p_parent->members.head;
    while (p && p != p_object)
    {
        index++;
        p = p->next;
    }
    if (p == NULL)
        return false;

    struct member_declarator* p_member = codegen_member_declarator_of_object_index(p_complete, index);
    if (p_member == NULL || !codegen_is_lowered_bitfield(ctx, p_complete, p_member))
        return false;

    *pp_owner = p_complete;
    *pp_member = p_member;
    return true;
}

/*
  Member assignment 'lvalue = value' (initializers). When p_object is a
  lowered bitfield it is emitted as a store and true is returned. lvalue
  ends with ".name", the text before 'name' is the base of the tiles.
*/
static bool codegen_emit_object_bitfield_store(struct codegen_ctx* ctx,
                                               struct osstream* oss,
                                               const char* lvalue,
                                               const struct object* p_object,
                                               const char* value,
                                               bool value_is_floating,
                                               const struct object* _Opt p_constant,
                                               bool yield_value,
                                               bool fresh)
{
    struct struct_or_union_specifier* p_owner = NULL;
    struct member_declarator* p_member = NULL;
    if (!codegen_object_is_lowered_bitfield(ctx, p_object, &p_owner, &p_member) ||
        p_owner == NULL || p_member == NULL)
        return false;

    const char* last_dot = strrchr(lvalue, '.');
    if (last_dot == NULL)
        return false;

    struct osstream base = { 0 };
    struct osstream parenthesized = { 0 };
    ss_fprintf(&base, "%.*s", (int)(last_dot - lvalue) + 1, lvalue);
    ss_fprintf(&parenthesized, "(%s)", value);
    if (base.c_str != NULL && parenthesized.c_str != NULL)
        codegen_emit_bitfield_store(ctx, oss, base.c_str, p_owner, p_member, parenthesized.c_str, value_is_floating, p_constant, yield_value, fresh);
    ss_close(&parenthesized);
    ss_close(&base);
    return true;
}

/*
  Brace initializer of the tiles of a run: one value per tile, built from
  the initializers of the bitfield member objects from p_first on (count of
  them). Constants are combined here; other values are shifted and masked.
*/
static void codegen_print_bitfield_tile_initializers(struct codegen_ctx* ctx,
                                                     struct osstream* ss,
                                                     struct struct_or_union_specifier* p_owner,
                                                     const struct object* p_first,
                                                     int first_index,
                                                     int count,
                                                     bool only_first_tile,
                                                     bool* first)
{
    struct member_declarator* p_first_member = codegen_member_declarator_of_object_index(p_owner, first_index);
    size_t start = 0, end = 0, cap = 0;
    if (p_first_member == NULL || !codegen_bitfield_run(ctx, p_owner, p_first_member, &start, &end, &cap))
        return;

    const int int_bits = ctx->options.platform.int_n_bits;

    size_t pos = start;
    while (pos < end)
    {
        const size_t size = codegen_bitfield_tile_size(ctx, pos, end, cap);
        const size_t tile_first_bit = pos * 8;
        const unsigned long long tile_all = (size >= 8) ? ~0ULL : ((1ULL << (size * 8)) - 1);
        const bool tile_fits_int = size * 8 <= (size_t)int_bits;
        const char* const acc_type = tile_fits_int ? "unsigned" : "unsigned long long";
        const char* const suffix = tile_fits_int ? "U" : "ULL";

        unsigned long long constant_bits = 0;
        struct osstream parts = { 0 };

        const struct object* p_object = p_first;
        for (int i = 0; i < count && p_object; i++, p_object = p_object->next)
        {
            struct member_declarator* p_member = codegen_member_declarator_of_object_index(p_owner, first_index + i);
            if (p_member == NULL || p_member->constant_expression == NULL || p_member->declarator == NULL)
                continue;

            const int width = (int)object_to_unsigned_long_long(&p_member->constant_expression->object);
            const size_t first_bit = p_member->bit_offset;
            if (width == 0 || !(tile_first_bit + size * 8 > first_bit && tile_first_bit < first_bit + (size_t)width))
                continue;

            const unsigned long long field_mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
            const bool shift_left = first_bit >= tile_first_bit;
            const size_t shift = shift_left ? first_bit - tile_first_bit : tile_first_bit - first_bit;
            const unsigned long long tile_mask = (shift_left ? field_mask << shift : field_mask >> shift) & tile_all;

            const struct object* p_value_object = object_is_reference(p_object) ? object_get_referenced(p_object) : p_object;
            const struct expression* p_init = p_value_object->p_init_expression;
            if (p_init == NULL)
                continue;

            const struct object* p_init_value = &p_init->object;
            if (object_has_constant_value(p_init_value) && type_is_integer(&p_init_value->type))
            {
                unsigned long long bits = type_is_signed_integer(&p_init_value->type) ?
                    (unsigned long long)object_to_signed_long_long(p_init_value) :
                    object_to_unsigned_long_long(p_init_value);
                if (type_is_bool(&p_member->declarator->object.type))
                    bits = bits != 0;
                bits &= field_mask;
                constant_bits |= (shift_left ? bits << shift : bits >> shift) & tile_mask;
            }
            else
            {
                struct osstream value = { 0 };
                codegen_visit_expression(ctx, &value, (struct expression*)p_init);
                if (value.c_str != NULL)
                {
                    if (parts.c_str != NULL)
                        ss_fprintf(&parts, " | ");
                    if (shift == 0)
                        ss_fprintf(&parts, "((%s)(%s) & 0x%llx%s)", acc_type, value.c_str, tile_mask, suffix);
                    else
                        ss_fprintf(&parts, "(((%s)(%s) %s %zu) & 0x%llx%s)", acc_type, value.c_str, shift_left ? "<<" : ">>", shift, tile_mask, suffix);
                }
                ss_close(&value);
            }
        }

        if (!(*first))
            ss_fprintf(ss, ",");
        *first = false;

        if (parts.c_str == NULL && constant_bits == 0)
            ss_fprintf(ss, "0");
        else if (parts.c_str == NULL)
            ss_fprintf(ss, "0x%llx%s", constant_bits, suffix);
        else if (constant_bits == 0)
            ss_fprintf(ss, "%s", parts.c_str);
        else
            ss_fprintf(ss, "0x%llx%s | %s", constant_bits, suffix, parts.c_str);

        ss_close(&parts);

        if (only_first_tile)
            break;
        pos += size;
    }
}

/*
  Initializer statement 'prefix<designator> = init;' (or '= 0' when p_init
  is NULL) for a member object. Returns false, emitting nothing, when the
  member is not a lowered bitfield.
*/
static bool codegen_emit_bitfield_init_statement(struct codegen_ctx* ctx,
                                                 struct osstream* ss,
                                                 const char* prefix,
                                                 const struct object* p_object,
                                                 struct expression* _Opt p_init,
                                                 bool fresh)
{
    struct struct_or_union_specifier* p_owner = NULL;
    struct member_declarator* p_member = NULL;
    if (!codegen_object_is_lowered_bitfield(ctx, p_object, &p_owner, &p_member))
        return false;

    struct osstream lvalue = { 0 };
    struct osstream value = { 0 };
    ss_fprintf(&lvalue, "%s", prefix);
    codegen_print_designator(&lvalue, p_object, NULL);

    struct object zero = object_make_unsigned_long_long(&ctx->options.platform, 0);
    if (p_init)
        codegen_visit_expression(ctx, &value, p_init);
    else
        ss_fprintf(&value, "0");

    if (lvalue.c_str != NULL && value.c_str != NULL)
    {
        emit_line_directive(ctx, ss, p_init ? p_init->first_token : ctx->p_init_token);
        print_identation_core(ss, ctx->indentation);
        codegen_emit_object_bitfield_store(ctx, ss, lvalue.c_str, p_object, value.c_str,
                                           p_init ? type_is_floating_point(&p_init->object.type) : false,
                                           p_init ? &p_init->object : &zero,
                                           false, fresh);
        ss_fprintf(ss, ";\n");
    }

    object_destroy(&zero);
    ss_close(&value);
    ss_close(&lvalue);
    return true;
}

/* Emits the operation and returns true when p_left is a lowered bitfield */
static bool codegen_emit_bitfield_operation(struct codegen_ctx* ctx,
                                            struct osstream* oss,
                                            struct expression* p_left,
                                            const char* _Opt op,
                                            struct expression* _Opt p_right,
                                            bool postfix,
                                            bool yield_value)
{
    struct codegen_bitfield_access access = { 0 };
    const bool is_bitfield = codegen_bitfield_access(ctx, &access, p_left);
    if (is_bitfield)
        codegen_emit_bitfield_assignment(ctx, oss, &access, op, p_right, postfix, yield_value);
    ss_close(&access.base);
    return is_bitfield;
}

static const char* _Notnull get_op_by_expression_type(enum expression_type type);

/*
  An expression statement that is an assignment, ++ or -- of a lowered
  bitfield: the same as codegen_emit_bitfield_operation, without the value.
*/
static bool codegen_emit_bitfield_statement(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{
    if (!ctx->options.no_bitfields)
        return false;

    switch (p_expression->expression_type)
    {
    case EXPR_ASSIGNMENT_ASSIGN:
        return p_expression->left != NULL &&
            codegen_emit_bitfield_operation(ctx, oss, p_expression->left, NULL, p_expression->right, false, false);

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
    {
        /* "*=" -> "*" */
        char op[4] = { 0 };
        snprintf(op, sizeof op, "%s", get_op_by_expression_type(p_expression->expression_type));
        op[strlen(op) - 1] = '\0';
        return p_expression->left != NULL &&
            codegen_emit_bitfield_operation(ctx, oss, p_expression->left, op, p_expression->right, false, false);
    }

    case EXPR_POSTFIX_INCREMENT:
    case EXPR_POSTFIX_DECREMENT:
        return p_expression->left != NULL &&
            codegen_emit_bitfield_operation(ctx, oss, p_expression->left,
                                            p_expression->expression_type == EXPR_POSTFIX_INCREMENT ? "+" : "-",
                                            NULL, false, false);

    case EXPR_UNARY_INCREMENT:
    case EXPR_UNARY_DECREMENT:
        return p_expression->right != NULL &&
            codegen_emit_bitfield_operation(ctx, oss, p_expression->right,
                                            p_expression->expression_type == EXPR_UNARY_INCREMENT ? "+" : "-",
                                            NULL, false, false);

    default:
        break;
    }
    return false;
}

/*
  Emits '.name' (or '->name'). Under -no-bitfields a bitfield is emitted as
  its value, so the left operand is printed here too: left_text is it.
*/
static void codegen_emit_member(struct codegen_ctx* ctx,
                                struct osstream* oss,
                                const struct type* p_struct_type,
                                int member_index,
                                const char* left_text,
                                const char* op)
{
    char name[100] = { 0 };
    struct codegen_bitfield_access access = { 0 };
    if (ctx->options.no_bitfields &&
        codegen_bitfield_access_from_member(ctx, &access, p_struct_type, member_index, left_text, op, name))
    {
        assert(access.p_owner != NULL && access.p_member != NULL && access.base.c_str != NULL);
        codegen_emit_bitfield_read(ctx, oss, access.base.c_str, access.p_owner, access.p_member); //lint 35 35 35 assert line 1605
    }
    else if (name[0] != '\0' || find_member_name(p_struct_type, member_index, name, &access.p_member, &access.p_owner) == 0)
    {
        ss_fprintf(oss, "%s%s%s", left_text, op, name);
    }
    else
    {
        ss_fprintf(oss, "%s", left_text);
    }
    ss_close(&access.base);
}

static int il_visit_literal_string2(const struct token* current, struct osstream* oss)
{

    const bool has_u8_prefix =
        current->lexeme[0] == 'u' && current->lexeme[1] == '8';

    /* L"", u"" and U"": one prefix character before the quote */
    const bool has_wide_prefix =
        current->lexeme[0] == 'L' ||
        (current->lexeme[0] == 'u' && current->lexeme[1] == '"') ||
        (current->lexeme[0] == 'U' && current->lexeme[1] == '"');

    unsigned char* psz = (unsigned char*)(current->lexeme + 0);
    if (has_u8_prefix)
    {
        psz = (unsigned char*)(current->lexeme + 2 + 1);
    }
    else if (has_wide_prefix)
    {
        psz = (unsigned char*)(current->lexeme + 1 + 1);
    }
    else
    {
        psz = (unsigned char*)(current->lexeme + 1);
    }

    while (*psz)
    {
        if (*(psz + 1) == '\0')
            break;

        if (*psz >= 128)
        {
            ss_fprintf(oss, "\\%03o", *psz);
        }
        else
        {
            ss_fprintf(oss, "%c", *psz);
        }
        psz++;
    }

    return 0;
}

static void il_print_string(const struct token* first_token, const struct token* last_token, struct osstream* oss)
{
    bool opened = false;
    char wide_prefix = '\0'; /* 'L', 'u' or 'U' */

    const struct token* ptk = first_token;
    do
    {
        if (ptk == NULL)
            break;

        if ((ptk->flags & TK_FLAG_FINAL) &&
            ptk->type == TK_STRING_LITERAL)
        {
            if (!opened)
            {
                wide_prefix = (ptk->lexeme[0] == 'L' ||
                               (ptk->lexeme[0] == 'u' && ptk->lexeme[1] == '"') ||
                               (ptk->lexeme[0] == 'U' && ptk->lexeme[1] == '"')) ? ptk->lexeme[0] : '\0';
                if (wide_prefix)
                    ss_fprintf(oss, "%c", wide_prefix);
                ss_fprintf(oss, "\"");
                opened = true;
            }
            else
            {
                /*
                  Keep literals separated: "\x7f" "ELF" must not
                  become "\x7fELF" (escape would absorb 'E' and 'F')
                */
                ss_fprintf(oss, "\" ");
                if (wide_prefix)
                    ss_fprintf(oss, "%c", wide_prefix);
                ss_fprintf(oss, "\"");
            }
            il_visit_literal_string2(ptk, oss);
        }

        if (ptk == last_token)
            break;

        ptk = ptk->next;
    } while (ptk);
    ss_fprintf(oss, "\"");

}

static const char* _Notnull get_op_by_expression_type(enum expression_type type)
{
    switch (type)
    {
    case EXPR_ASSIGNMENT_ASSIGN:
        return "=";
    case EXPR_ASSIGNMENT_PLUS_ASSIGN:
        return "+=";
    case EXPR_ASSIGNMENT_MINUS_ASSIGN:
        return "-=";
    case EXPR_ASSIGNMENT_MULTI_ASSIGN:
        return "*=";
    case EXPR_ASSIGNMENT_DIV_ASSIGN:
        return "/=";
    case EXPR_ASSIGNMENT_MOD_ASSIGN:
        return "%=";
    case EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN:
        return "<<=";
    case EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN:
        return ">>=";
    case EXPR_ASSIGNMENT_AND_ASSIGN:
        return "&=";
    case EXPR_ASSIGNMENT_OR_ASSIGN:
        return "|=";
    case EXPR_ASSIGNMENT_NOT_ASSIGN:
        return "^=";

    default:
        break;
    }
    assert(false);
    return "";
}

static void codegen_visit_compound_statement_2(const char* _Opt var_name, struct codegen_ctx* ctx, struct osstream* oss, struct compound_statement* p_compound_statement);

/*
   Emits the runtime value of one VM array dimension.

   A dimension that belongs to a DECLARED type (VLA object, VM pointer, VM
   parameter, VM typedef) was snapshotted into `__cake_vmN` at its declaration,
   which is in an enclosing block, so the id is in ctx->vm_snapshot_ids and
   the snapshot is what C semantics require (`int a[n]; n = 9; sizeof(a)`
   keeps the old n).

   A dimension of a TYPE-NAME (`sizeof(int[n])`, `_Countof(int[n])`) has no
   declaration: C evaluates it every time the enclosing expression is, so it
   is emitted inline. This also keeps it correct inside loop conditions,
   where a hoisted snapshot would run only once.
*/
static void vm_emit_dim(struct codegen_ctx* ctx, struct osstream* oss, const struct type* p_type)
{
    bool snapshotted = false;
    for (int i = 0; i < ctx->vm_snapshot_count; i++)
    {
        if (ctx->vm_snapshot_ids[i] == p_type->vm_dim_id) //lint 33
        {
            snapshotted = true;
            break;
        }
    }

    if (snapshotted)
    {
        ss_fprintf(oss, CAKE_PREFIX_VM "%d", p_type->vm_dim_id);
    }
    else
    {
        assert(p_type->p_array_num_elements_expression != NULL);
        ss_fprintf(oss, "(%s)(", ctx->size_t_type_name);
        codegen_visit_expression(ctx, oss, (struct expression*)p_type->p_array_num_elements_expression); //lint 35 assert
        ss_fprintf(oss, ")");
    }
}

static enum sizeof_result vm_emit_sizeof_expr_core(struct codegen_ctx* ctx,
                                                   struct osstream* oss,
                                                   const struct type* p_type,
                                                   size_t* size)
{
    *size = 0; //out
    const struct platform* const target = &ctx->options.platform;
    const enum type_category category = type_get_category(p_type);

    if (category == TYPE_CATEGORY_ARRAY &&
        !(p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER))
    {
        unsigned long long arraysize;

        if (p_type->array_num_elements <= 0)
        {
            if (oss->size > 0)
                ss_fprintf(oss, " * ");
            vm_emit_dim(ctx, oss, p_type);
            arraysize = 1;
        }
        else
        {
            arraysize = p_type->array_num_elements;
        }

        struct type type = get_array_item_type(p_type);
        size_t sz = 0;
        const enum sizeof_result er = vm_emit_sizeof_expr_core(ctx,
                                                               oss,
                                                               &type,
                                                               &sz);

        if (er != SIZEOF_RESULT_OK)
        {
            sz = 1;
        }
        type_destroy(&type);

        unsigned long long result = 0;
        if (unsigned_long_long_mul(&result, sz, arraysize))
        {
            if (result > SIZE_MAX)
            {
                return SIZEOF_RESULT_OVERLOW;
            }

            //
            *size = (size_t)result;
        }
        else
        {
            return SIZEOF_RESULT_OVERLOW;
        }
        return SIZEOF_RESULT_OK;
    }
    assert(p_type->next == NULL);
    size_t sz2 = 0;
    enum sizeof_result r = type_get_sizeof(p_type, &sz2, target);
    *size = sz2;
    assert(r != SIZEOF_RESULT_RUNTIME);
    return r;
}

static void vm_emit_sizeof_expr(struct codegen_ctx* ctx,
                                struct osstream* oss,
                                const struct type* p_type)
{
    struct osstream local = { 0 };
    size_t sz = 0;
    vm_emit_sizeof_expr_core(ctx,
                             &local,
                             p_type,
                             &sz);
    ss_fprintf(oss, "(%zu", sz);

    /* a pointer to a VM type (sizeof p) has no runtime dimension: still close the parenthesis */
    if (local.size > 0)
        ss_fprintf(oss, " * %s", empty_if_null(local.c_str));
    ss_fprintf(oss, ")");

    ss_close(&local);
}

static void codegen_emit_stable_lvalue(struct codegen_ctx* ctx, struct osstream* text, struct expression* p_lvalue);

/*
  lvalue_text: when not NULL it is the text of p_ptr_expr (already evaluated
  once by the caller), so an operand with side effects is not evaluated again.
*/
static void codegen_vm_ptr_advance_text(struct codegen_ctx* ctx, struct osstream* oss,
                                        struct expression* p_ptr_expr, const char* _Opt lvalue_text, const char* op, struct expression* _Opt p_count_expr)
{
    /* an array operand ("a + 1" with "int a[n][m]") is the pointer it decays to */
    struct type pointer_type = type_lvalue_conversion(&p_ptr_expr->object.type, &ctx->options.platform);

    ss_fprintf(oss, "(");
    d_print_type(ctx, oss, &pointer_type, NULL, false, false);
    ss_fprintf(oss, ")((char*)");
    if (lvalue_text)
        ss_fprintf(oss, "%s", lvalue_text);
    else
        codegen_visit_expression(ctx, oss, p_ptr_expr);
    ss_fprintf(oss, " %s ", op);

    if (p_count_expr != NULL)
    {
        ss_fprintf(oss, "(");
        codegen_visit_expression(ctx, oss, p_count_expr);
        ss_fprintf(oss, ") * ");
    }

    struct type pointee = type_remove_pointer(&pointer_type);
    vm_emit_sizeof_expr(ctx, oss, &pointee);
    type_destroy(&pointee);
    type_destroy(&pointer_type);

    ss_fprintf(oss, ")");
}

static void codegen_vm_ptr_advance(struct codegen_ctx* ctx, struct osstream* oss,
                                   struct expression* p_ptr_expr, const char* op, struct expression* _Opt p_count_expr)
{
    codegen_vm_ptr_advance_text(ctx, oss, p_ptr_expr, NULL, op, p_count_expr);
}

/* p += n and p -= n: p is written, so it is evaluated once */
static void codegen_vm_ptr_assign_step(struct codegen_ctx* ctx, struct osstream* oss,
                                       struct expression* p_ptr_expr, const char* op, struct expression* _Opt p_count_expr)
{
    struct osstream lvalue = { 0 };
    codegen_emit_stable_lvalue(ctx, &lvalue, p_ptr_expr);
    ss_fprintf(oss, "(%s = ", empty_if_null(lvalue.c_str));
    codegen_vm_ptr_advance_text(ctx, oss, p_ptr_expr, lvalue.c_str, op, p_count_expr);
    ss_fprintf(oss, ")");
    ss_close(&lvalue);
}

/*
    Prefix ++p/--p: the expression's value IS the new pointer, so no temp is
    needed -- the assignment expression itself yields it.
*/
static void codegen_vm_ptr_prefix_step(struct codegen_ctx* ctx, struct osstream* oss,
                                       struct expression* p_ptr_expr, const char* op)
{
    codegen_vm_ptr_assign_step(ctx, oss, p_ptr_expr, op, NULL);
}

/*
    Postfix p++/p--: the expression's value is the OLD pointer, which is no
    longer readable once p has been advanced. Hoist a hidden temp (same
    pattern as EXPR_CHECKED above) to hold it, hand the temp back as the
    expression's value, and move the read+advance statements into
    ctx->add_this_before so they run before the enclosing statement.
*/
static void codegen_vm_ptr_postfix_step(struct codegen_ctx* ctx, struct osstream* oss,
                                        struct expression* p_ptr_expr, const char* op)
{
    char name[100] = { 0 };
    generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

    struct osstream decl = { 0 };
    print_identation_core(&decl, ctx->indentation);
    print_tmp_storage(ctx, &decl, &p_ptr_expr->object.type);
    d_print_type(ctx, &decl, &p_ptr_expr->object.type, name, false, false);
    ss_fprintf(&decl, ";\n");
    ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
    ss_close(&decl);

    /* the operand is evaluated once, the read and the write use the same text */
    struct osstream lvalue = { 0 };
    codegen_emit_stable_lvalue(ctx, &lvalue, p_ptr_expr);

    struct osstream add_this_before = { 0 };

    print_identation_core(&add_this_before, ctx->indentation);
    ss_fprintf(&add_this_before, "%s = %s;\n", name, empty_if_null(lvalue.c_str));

    print_identation_core(&add_this_before, ctx->indentation);
    ss_fprintf(&add_this_before, "%s = ", empty_if_null(lvalue.c_str));
    codegen_vm_ptr_advance_text(ctx, &add_this_before, p_ptr_expr, lvalue.c_str, op, NULL);
    ss_fprintf(&add_this_before, ";\n");

    ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(add_this_before.c_str));
    ss_close(&add_this_before);
    ss_close(&lvalue);

    ss_fprintf(oss, "%s", name);
}

/*
    True when p_type is a pointer whose pointee's size is only known at
    runtime -- e.g. `int (*)[n]`. type_is_vm walks through the POINTER
    category into ->next on its own, so this only adds the "is a pointer at
    all" guard (a plain VM array object, not a pointer to one, must not take
    this path -- ++/--/+ on an array isn't valid C to begin with).
*/
static bool codegen_is_vm_pointer(const struct type* p_type)
{
    return type_is_pointer(p_type) && type_is_vm(p_type);
}

/*
  An operand of + or - that is a pointer to a variably modified type, or an
  array that decays to one: "int a[n][m]" is "int (*)[m]" in "a + 1" and
  in "p - a".
*/
static bool codegen_is_vm_pointer_operand(const struct type* p_type)
{
    if (type_is_pointer(p_type))
        return type_is_vm(p_type);

    if (type_is_array(p_type))
    {
        struct type item = get_array_item_type(p_type);
        const bool item_is_vm = type_is_vm(&item);
        type_destroy(&item);
        return item_is_vm;
    }
    return false;
}

static bool codegen_is_pointer_operand(const struct type* p_type)
{
    return type_is_pointer(p_type) || type_is_array(p_type);
}

/*
   Emit `((ELEM*)expr)` where ELEM is expr's pointee type with every array
   level stripped down to the innermost scalar/struct type.

   A VM ARRAY OBJECT (`int a[n][m]`) is already emitted as a flat `int *a`
   by its own declaration codegen (see the `a = _alloca(...)` codegen for
   VM declarators), so `a[flat_offset]` in the EXPR_POSTFIX_ARRAY flattening
   below just works. A VM POINTER (`int (*p)[m]`) is NOT flattened the same
   way -- it keeps its `int (*p)[]` shape (pointer to an INCOMPLETE array
   type, dimension erased) -- so emitting `p[flat_offset]` directly is
   indexing through an incomplete array type, which isn't legal C and
   silently miscompiles. Cast to the flat element pointer first, the same
   way codegen_vm_ptr_advance already does for p++/p+1.
   See github.com/thradams/cake/issues/423.
*/
static void codegen_emit_flattened_vm_pointer(struct codegen_ctx* ctx, struct osstream* oss,
                                              struct expression* p_expr)
{
    struct type t1 = type_remove_pointer(&p_expr->object.type);
    while (type_is_array(&t1))
    {
        struct type t0 = get_array_item_type(&t1);
        type_swap(&t0, &t1);
        type_destroy(&t0);
    }
    struct type t2 = type_add_pointer(&t1);

    ss_fprintf(oss, "((");
    d_print_type(ctx, oss, &t2, NULL, false, false);
    ss_fprintf(oss, ")");
    codegen_visit_expression(ctx, oss, p_expr);
    ss_fprintf(oss, ")");

    type_destroy(&t1);
    type_destroy(&t2);
}

static void vm_emit_countof_expr(struct codegen_ctx* ctx,
    struct osstream* oss,
    const struct type* p_type)
{
    if (p_type->p_array_num_elements_expression != NULL &&
        p_type->array_num_elements <= 0)
    {
        vm_emit_dim(ctx, oss, p_type);
    }
    else if (p_type->array_num_elements > 0)
    {
        ss_fprintf(oss, "%zu", p_type->array_num_elements);
    }
}


static bool codegen_expr_is_emitted_runtime_assert(const struct codegen_ctx* ctx, const struct expression* p_expr)
{
    return p_expr->expression_type == EXPR_UNARY_STATIC_ASSERTION &&
        p_expr->static_assertion != NULL &&
        p_expr->static_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT &&
        ctx->options.runtime_asserts;
}

static void codegen_emit_runtime_assert_expr(struct codegen_ctx* ctx, struct osstream* oss, struct static_assertion* p_sa)
{
    const char* file_name = p_sa->first_token->token_origin
        ? p_sa->first_token->token_origin->lexeme : "";
    const int line = p_sa->first_token->line;
    const char* text = p_sa->string_literal_opt
        ? p_sa->string_literal_opt->lexeme : "\"\"";

    /*
        Wrap the whole conditional in parentheses: the ?: operator has low
        precedence, so without them it could bind incorrectly when the
        _Assert appears inside a larger expression.
    */
    assert(p_sa->constant_expression != NULL); /* only static_debug() has none */
    ss_fprintf(oss, "((");
    codegen_visit_expression(ctx, oss, p_sa->constant_expression); //lint 35 assert line 2058
    ss_fprintf(oss, ") ? (void)0 : %s(\"%s\", %d, %s))",
               ctx->runtime_assert_function_name, file_name, line, text);
    ctx->runtime_assert_used = true;
}


/*
  _BitInt(N) is lowered to a standard integer with at least N bits, so the
  generated code has to wrap values to N bits itself.

  "exact" widths (N is the width of the lowered type, e.g. _BitInt(32)) need
  no wrap on conversions because the standard conversion already does it.
  Arithmetic results still need it when the lowered type is narrower than
  int, since the operation is computed in int after promotion.
*/
static bool codegen_bitint_is_exact(const struct codegen_ctx* ctx, const struct type* p_type)
{
    size_t lowered_size = 0;
    type_get_sizeof(p_type, &lowered_size, &ctx->options.platform);
    return (size_t)p_type->bitint_width == lowered_size * 8;
}

static bool codegen_bitint_conversion_needs_wrap(const struct codegen_ctx* ctx, const struct type* p_type)
{
    return type_is_bitint(p_type) && !codegen_bitint_is_exact(ctx, p_type);
}

static bool codegen_bitint_result_needs_wrap(const struct codegen_ctx* ctx, const struct type* p_type)
{
    if (!type_is_bitint(p_type))
    {
        return false;
    }
    return !codegen_bitint_is_exact(ctx, p_type) ||
        p_type->bitint_width < ctx->options.platform.int_n_bits;
}

/*
  Emits 'text' wrapped to the N bits of p_type and converted to the lowered type.

  unsigned: (T)((unsigned long long)(text) & MASK)
  signed:   (T)(((long long)((unsigned long long)(text) & MASK) ^ SIGN) - SIGN)

  The signed form is two's complement sign extension written with in-range
  values only: after the mask the value is below 2^63, the xor flips the sign
  bit and the subtraction moves the upper half of the range to the negatives.
  A floating source goes through long long first, the conversion of a negative
  double to an unsigned type is undefined.

  Also used to read bitfields under -no-bitfields: 'text' is then the storage
  shifted down to the field's first bit.
*/
static void codegen_emit_wrap_text(const struct codegen_ctx* ctx,
                                   struct osstream* oss,
                                   const char* lowered,
                                   int width,
                                   bool is_unsigned,
                                   const char* text,
                                   bool source_is_floating,
                                   bool text_is_unsigned)
{
    /* when N is below the target int width the whole computation fits in int */
    const bool use_int = width < ctx->options.platform.int_n_bits;

    /* above a long long it is done in the 128-bit type, that has no literals */
    const bool use_wide = width > ctx->options.platform.long_long_n_bits;

    const char* const u_type = use_int ? "unsigned" : use_wide ? "unsigned __int128" : "unsigned long long";
    const char* const s_type = use_int ? "int" : use_wide ? "__int128" : "long long";

    char mask_text[INTEGER128_TO_C_TEXT_MIN_SIZE] = { 0 };
    char sign_text[INTEGER128_TO_C_TEXT_MIN_SIZE + 16] = { 0 };
    if (use_wide)
    {
        const struct integer128 mask = integer128_wrap_u(integer128_from_signed(-1), width);
        const struct integer128 sign = integer128_shl(integer128_from_unsigned(1), width - 1);
        integer128_to_c_text(mask, mask_text, sizeof mask_text);
        /* 2^(N - 1) with N below 128 is a positive __int128 */
        char sign_value_text[INTEGER128_TO_C_TEXT_MIN_SIZE] = { 0 };
        integer128_to_c_text(sign, sign_value_text, sizeof sign_value_text);
        snprintf(sign_text, sizeof sign_text, "((__int128)%s)", sign_value_text);
    }
    else
    {
        const unsigned long long mask = (width >= 64) ? ~0ULL : ((1ULL << width) - 1);
        const unsigned long long sign = 1ULL << (width - 1);
        snprintf(mask_text, sizeof mask_text, "0x%llx%s", mask, use_int ? "U" : "ULL");
        snprintf(sign_text, sizeof sign_text, "0x%llx%s", sign, use_int ? "" : "LL");
    }

    /* text & MASK; a text that is already an unsigned value needs no cast */
    struct osstream masked = { 0 };
    if (source_is_floating)
        ss_fprintf(&masked, "(%s)(long long)(%s) & %s", u_type, text, mask_text);
    else if (text_is_unsigned)
        ss_fprintf(&masked, "%s & %s", text, mask_text);
    else
        ss_fprintf(&masked, "(%s)(%s) & %s", u_type, text, mask_text);

    if (masked.c_str == NULL)
        return;

    if (is_unsigned)
        ss_fprintf(oss, "((%s)(%s))", lowered, masked.c_str);
    else
        ss_fprintf(oss, "((%s)(((%s)(%s) ^ %s) - %s))",
                   lowered, s_type, masked.c_str, sign_text, sign_text);

    ss_close(&masked);
}

static void codegen_emit_bitint_wrap_text(struct codegen_ctx* ctx,
                                          struct osstream* oss,
                                          struct type* p_type,
                                          const char* text,
                                          bool source_is_floating)
{
    if (p_type->bitint_width > ctx->options.platform.long_long_n_bits &&
        !codegen_require_int128(ctx, NULL, "_BitInt arithmetic"))
    {
        return;
    }

    struct osstream lowered = { 0 };
    d_print_type(ctx, &lowered, p_type, NULL, false, false);
    if (lowered.c_str != NULL)
    {
        codegen_emit_wrap_text(ctx, oss, lowered.c_str, p_type->bitint_width,
                               (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED) != 0,
                               text, source_is_floating, false);
    }
    ss_close(&lowered);
}

/*
  Same as codegen_emit_bitint_wrap_text when the source is an integer constant:
  the wrap is done at compile time and only the resulting value is emitted.
  Returns false (nothing emitted) if the source is not an integer constant.
*/
static bool codegen_emit_bitint_wrap_constant(struct codegen_ctx* ctx,
                                              struct osstream* oss,
                                              struct type* p_type,
                                              const struct object* p_source)
{
    if (!object_has_constant_value(p_source) || !type_is_integer(&p_source->type))
    {
        return false;
    }

    const int width = p_type->bitint_width;

    if (width > ctx->options.platform.long_long_n_bits)
    {
        /* the 128-bit value, wrapped by the cast; written from its halves when it has no literal */
        struct object wrapped = object_cast(&ctx->options.platform, type_to_object_type(p_type, &ctx->options.platform), p_source);
        const struct integer128 v = wrapped.value.host_integer128;
        object_destroy(&wrapped);

        struct osstream lowered = { 0 };
        d_print_type(ctx, &lowered, p_type, NULL, false, false);

        const bool is_unsigned = (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED) != 0;
        const bool fits = is_unsigned ?
            integer128_fits_ull(v) :
            integer128_fits_ll(v) && integer128_to_ll(v) != LLONG_MIN;

        if (fits && is_unsigned)
            ss_fprintf(oss, "((%s)%lluULL)", empty_if_null(lowered.c_str), integer128_to_ull(v));
        else if (fits)
            ss_fprintf(oss, "((%s)%lldLL)", empty_if_null(lowered.c_str), integer128_to_ll(v));
        else
        {
            char text[INTEGER128_TO_C_TEXT_MIN_SIZE] = { 0 };
            if (!codegen_require_int128(ctx, NULL, "a 128-bit constant"))
            {
                ss_close(&lowered);
                return true;
            }
            integer128_to_c_text(v, text, sizeof text);
            ss_fprintf(oss, "((%s)%s)", empty_if_null(lowered.c_str), text);
        }

        ss_close(&lowered);
        return true;
    }

    const unsigned long long bits = type_is_signed_integer(&p_source->type) ?
        (unsigned long long)object_to_signed_long_long(p_source) :
        object_to_unsigned_long_long(p_source);

    struct osstream lowered = { 0 };
    d_print_type(ctx, &lowered, p_type, NULL, false, false);

    if (p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED)
    {
        struct object wrapped = object_make_unsigned_bitint(width, bits);
        ss_fprintf(oss, "((%s)%lluU)", empty_if_null(lowered.c_str), integer128_to_ull(wrapped.value.host_integer128));
        object_destroy(&wrapped);
    }
    else
    {
        struct object wrapped = object_make_signed_bitint(width, (long long)bits);
        const long long value = integer128_to_ll(wrapped.value.host_integer128);
        object_destroy(&wrapped);
        if (value == LLONG_MIN)
            ss_fprintf(oss, "((%s)(-%lld - 1))", empty_if_null(lowered.c_str), LLONG_MAX);
        else
            ss_fprintf(oss, "((%s)%lld)", empty_if_null(lowered.c_str), value);
    }

    ss_close(&lowered);
    return true;
}

/*
  Emits 'text', an expression already lowered to C, converted to p_target_type.
  The lowered types cannot do every conversion by themselves: bool is an
  unsigned char (256 must become 1) and _BitInt(N) is a wider integer (the
  value must be wrapped to N bits).
*/
static void codegen_emit_converted_text(struct codegen_ctx* ctx,
                                        struct osstream* oss,
                                        struct type* p_target_type,
                                        const char* text,
                                        bool source_is_floating)
{
    if (type_is_bool(p_target_type))
    {
        ss_fprintf(oss, "((%s) != 0)", text);
    }
    else if (codegen_bitint_conversion_needs_wrap(ctx, p_target_type))
    {
        codegen_emit_bitint_wrap_text(ctx, oss, p_target_type, text, source_is_floating);
    }
    else
    {
        ss_fprintf(oss, "%s", text);
    }
}

/*
  Emits p_expression converted to p_target_type (assignment, initialization,
  argument passing, return and cast). See codegen_emit_converted_text.
*/
static void codegen_emit_converted_expression(struct codegen_ctx* ctx,
                                              struct osstream* oss,
                                              struct type* p_target_type,
                                              struct expression* p_expression)
{
    /* abstract struct: the implicit upcast (pointer to a listed struct -> pointer to the abstract struct) gets a cast */
    bool is_short_struct_upcast = false;
    if (type_is_pointer(p_target_type) && type_is_pointer(&p_expression->object.type))
    {
        struct type target_pointed = type_remove_pointer(p_target_type);
        struct type source_pointed = type_remove_pointer(&p_expression->object.type);
        if (target_pointed.struct_or_union_specifier && source_pointed.struct_or_union_specifier)
        {
            is_short_struct_upcast =
                short_struct_has_member(target_pointed.struct_or_union_specifier, source_pointed.struct_or_union_specifier);
        }
        type_destroy(&source_pointed);
        type_destroy(&target_pointed);
    }

    if (is_short_struct_upcast)
    {
        ss_fprintf(oss, "(");
        d_print_type(ctx, oss, p_target_type, "", false, false);
        ss_fprintf(oss, ")(");
        codegen_visit_expression(ctx, oss, p_expression);
        ss_fprintf(oss, ")");
    }
    else if (type_is_bool(p_target_type))
    {
        expression_to_bool_value(ctx, oss, p_expression);
    }
    else if (codegen_bitint_conversion_needs_wrap(ctx, p_target_type) &&
             !(type_is_bitint(&p_expression->object.type) &&
                 p_expression->object.type.bitint_width == p_target_type->bitint_width &&
                 (p_expression->object.type.type_specifier_flags & TYPE_SPECIFIER_UNSIGNED) == (p_target_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED)))
    {
        /* a value that already has this _BitInt type is in range, no wrap */
        if (codegen_emit_bitint_wrap_constant(ctx, oss, p_target_type, &p_expression->object))
        {
            return;
        }
        struct osstream text = { 0 };
        codegen_visit_expression(ctx, &text, p_expression);
        if (text.c_str != NULL)
        {
            codegen_emit_bitint_wrap_text(ctx, oss, p_target_type, text.c_str, type_is_floating_point(&p_expression->object.type));
        }
        ss_close(&text);
    }
    else
    {
        codegen_visit_expression(ctx, oss, p_expression);
    }
}

/*
  'a op= b' and '++a' on a bool or a non exact _BitInt(N): the lowered type
  cannot convert the result of the operation, so it is emitted as
  '(a = convert(a op b))'. The left operand is written twice, so an lvalue
  with side effects ("a[i++]") is evaluated once (codegen_emit_stable_lvalue);
  left_text is that text when the caller already has it.
*/
static void codegen_emit_converted_compound_assignment(struct codegen_ctx* ctx,
                                                       struct osstream* oss,
                                                       struct expression* p_left,
                                                       const char* op,
                                                       struct expression* _Opt p_right,
                                                       const struct type* p_operation_type,
                                                       const char* _Opt left_text)
{
    struct osstream left = { 0 };
    struct osstream operation = { 0 };

    if (left_text)
        ss_fprintf(&left, "%s", left_text);
    else
        codegen_emit_stable_lvalue(ctx, &left, p_left);

    if (left.c_str != NULL)
    {
        ss_fprintf(&operation, "%s %s ", left.c_str, op);
        if (p_right)
        {
            /* the right operand is parenthesized: a *= b + c is a * (b + c) */
            ss_fprintf(&operation, "(");
            codegen_visit_expression(ctx, &operation, p_right);
            ss_fprintf(&operation, ")");
        }
        else
        {
            ss_fprintf(&operation, "1");
        }
    }

    if (left.c_str != NULL && operation.c_str != NULL)
    {
        ss_fprintf(oss, "(%s = ", left.c_str);
        codegen_emit_converted_text(ctx, oss, &p_left->object.type, operation.c_str, type_is_floating_point(p_operation_type));
        ss_fprintf(oss, ")");
    }

    ss_close(&left);
    ss_close(&operation);
}

static bool codegen_compound_assignment_needs_conversion(const struct codegen_ctx* ctx, const struct type* p_left_type)
{
    return type_is_bool(p_left_type) || codegen_bitint_conversion_needs_wrap(ctx, p_left_type);
}

/*
  a++ and a-- on a bool or a non exact _BitInt(N). The value is the old one.
  bool: the old value is 0 or 1, a++ is (a ? 1 : (a = 1, 0)) and a-- is
  (a ? (a = 0, 1) : (a = 1, 0)) -- the new value of a bool is never above 1.
  _BitInt: (a = wrap(a + 1), wrap(a - 1)). The operand is evaluated once.
*/
static void codegen_emit_converted_postfix(struct codegen_ctx* ctx,
                                           struct osstream* oss,
                                           struct expression* p_expression,
                                           bool is_increment)
{
    struct expression* p_left = p_expression->left;
    struct osstream left = { 0 };
    codegen_emit_stable_lvalue(ctx, &left, p_left); //lint 35

    if (left.c_str != NULL)
    {
        if (type_is_bool(&p_left->object.type)) //lint 33
        {
            if (is_increment)
                ss_fprintf(oss, "(%s ? 1 : (%s = 1, 0))", left.c_str, left.c_str);
            else
                ss_fprintf(oss, "(%s ? (%s = 0, 1) : (%s = 1, 0))", left.c_str, left.c_str, left.c_str);
        }
        else
        {
            ss_fprintf(oss, "(");
            codegen_emit_converted_compound_assignment(ctx, oss, p_left, is_increment ? "+" : "-", NULL, &p_expression->object.type, left.c_str); //lint 35
            ss_fprintf(oss, ", ");

            struct osstream old_value = { 0 };
            ss_fprintf(&old_value, "%s %s 1", left.c_str, is_increment ? "-" : "+");
            codegen_emit_bitint_wrap_text(ctx, oss, &p_left->object.type, old_value.c_str, false); //lint 33 35
            ss_close(&old_value);
            ss_fprintf(oss, ")");
        }
    }
    ss_close(&left);
}

/*
  Operations on _Atomic objects call static helpers, declared once per type at the top and defined at the end, like memcpy.
  kind is "load", "cas", "store" or the binary operator of a compound assignment, ++ or --.
  load and cas are the target primitives; store and the operators are a compare-exchange loop over them.
*/
static void codegen_atomic_helper(struct codegen_ctx* ctx,
                                  const struct type* p_atomic_type,
                                  const char* kind,
                                  const struct type* _Opt p_operand_type,
                                  bool return_old,
                                  char helper_name[100])
{
    struct type value_type = type_lvalue_conversion(p_atomic_type, &ctx->options.platform);
    struct osstream value_type_text = { 0 };
    struct osstream operand_text = { 0 };
    struct osstream key = { 0 };

    d_print_type(ctx, &value_type_text, &value_type, NULL, false, false);
    if (p_operand_type)
    {
        struct type operand_type = type_lvalue_conversion(p_operand_type, &ctx->options.platform);
        d_print_type(ctx, &operand_text, &operand_type, "v", false, false);
        type_destroy(&operand_type);
    }
    else
    {
        d_print_type(ctx, &operand_text, &value_type, "v", false, false);
    }

    ss_fprintf(&key, "%s|%s|%s|%d", kind, empty_if_null(value_type_text.c_str), empty_if_null(operand_text.c_str), return_old ? 1 : 0);

    struct map_entry* p_entry = NULL;
    if (key.c_str != NULL)
    {
        p_entry = hashmap_find(&ctx->atomic_helpers, key.c_str);
    }

    if (key.c_str == NULL)
    {
        /* out of memory */
    }
    else if (p_entry != NULL)
    {
        snprintf(helper_name, 100, "%s", p_entry->data.p_text);
    }
    else
    {
        const bool is_msvc = ctx->options.platform.code_msvc_like_atomics;
        const bool is_tcc = ctx->options.platform.code_tcc_like_atomics;
        const bool is_load = strcmp(kind, "load") == 0;
        const bool is_cas = strcmp(kind, "cas") == 0;
        const bool is_store = strcmp(kind, "store") == 0;
        const bool is_xchg = strcmp(kind, "xchg") == 0;

        char load_name[100] = { 0 };
        char cas_name[100] = { 0 };
        if (!is_load && !is_cas)
        {
            codegen_atomic_helper(ctx, p_atomic_type, "load", NULL, false, load_name);
            codegen_atomic_helper(ctx, p_atomic_type, "cas", NULL, false, cas_name);
        }

        /* descriptive name: __cake_atomic_<type>_<operation>, e.g. __cake_atomic_int_fetch_add */
        const char* operation_name = kind;
        if (!is_load && !is_cas && !is_store && !is_xchg)
        {
            static const char* const operation_names[][3] = {
                { "+", "fetch_add", "add_fetch" }, { "-", "fetch_sub", "sub_fetch" },
                { "*", "fetch_mul", "mul_fetch" }, { "/", "fetch_div", "div_fetch" },
                { "%", "fetch_mod", "mod_fetch" }, { "&", "fetch_and", "and_fetch" },
                { "|", "fetch_or", "or_fetch" }, { "^", "fetch_xor", "xor_fetch" },
                { "<<", "fetch_shl", "shl_fetch" }, { ">>", "fetch_shr", "shr_fetch" },
            };
            operation_name = "op";
            for (int i = 0; i < (int)(sizeof operation_names / sizeof operation_names[0]); i++)
            {
                if (strcmp(kind, operation_names[i][0]) == 0)
                {
                    operation_name = return_old ? operation_names[i][1] : operation_names[i][2];
                    break;
                }
            }
        }

        char type_name[60] = { 0 };
        int type_name_length = 0;
        for (const char* p_char = value_type_text.c_str; p_char != NULL && *p_char != '\0'; p_char++)
        {
            const char* part = NULL;
            char one_char[2] = { *p_char, '\0' };
            if (*p_char == '*')
            {
                part = "ptr";
            }
            else if ((*p_char >= 'a' && *p_char <= 'z') || (*p_char >= 'A' && *p_char <= 'Z') || (*p_char >= '0' && *p_char <= '9') || *p_char == '_')
            {
                part = one_char;
            }
            else if (type_name_length > 0 && type_name[type_name_length - 1] != '_')
            {
                part = "_";
            }

            if (part != NULL)
            {
                if (*p_char == '*' && type_name_length > 0 && type_name[type_name_length - 1] != '_')
                {
                    type_name_length += snprintf(type_name + type_name_length, sizeof type_name - type_name_length, "_");
                }
                if (type_name_length < (int)sizeof type_name - 1)
                {
                    type_name_length += snprintf(type_name + type_name_length, sizeof type_name - type_name_length, "%s", part);
                }
                if (type_name_length > (int)sizeof type_name - 1)
                {
                    type_name_length = (int)sizeof type_name - 1;
                }
            }
        }
        while (type_name_length > 0 && type_name[type_name_length - 1] == '_')
        {
            type_name[--type_name_length] = '\0';
        }

        char base_name[100] = { 0 };
        snprintf(base_name, sizeof base_name, CAKE_PREFIX "atomic_%s_%s", type_name, operation_name);
        generate_file_scope_new_name(ctx, base_name, 100, helper_name);

        struct hash_item_set item = { 0 };
        item.text = strdup(helper_name);
        hashmap_set(&ctx->atomic_helpers, key.c_str, &item);
        hash_item_set_destroy(&item);

        /* MSVC primitives use the _InterlockedCompareExchange of the same size, or a spin lock */
        const char* msvc_integer = "";
        const char* msvc_cas = "";
        size_t size = 0;
        if (is_msvc && type_get_sizeof(&value_type, &size, &ctx->options.platform) == SIZEOF_RESULT_OK)
        {
            if (size == 1)
            {
                msvc_integer = "char";
                msvc_cas = "_InterlockedCompareExchange8";
            }
            else if (size == 2)
            {
                msvc_integer = "short";
                msvc_cas = "_InterlockedCompareExchange16";
            }
            else if (size == 4)
            {
                msvc_integer = "long";
                msvc_cas = "_InterlockedCompareExchange";
            }
            else if (size == 8)
            {
                msvc_integer = "__int64";
                msvc_cas = "_InterlockedCompareExchange64";
            }
        }

        /* TCC __atomic_* only take integer sized objects: the others use a spin lock */
        const char* tcc_integer = "";
        if (is_tcc && type_get_sizeof(&value_type, &size, &ctx->options.platform) == SIZEOF_RESULT_OK)
        {
            if (size == 1) tcc_integer = "unsigned char";
            else if (size == 2) tcc_integer = "unsigned short";
            else if (size == 4) tcc_integer = "unsigned int";
            else if (size == 8) tcc_integer = "unsigned long long";
        }

        char lock_text[200] = { 0 };
        char unlock_text[200] = { 0 };
        if (is_tcc)
        {
            snprintf(lock_text, sizeof lock_text, "    { long z = 0; long one = 1; while (!__atomic_compare_exchange(&%s, &z, &one, 0, 5, 5)) z = 0; }\n", ctx->atomic_lock_name);
            snprintf(unlock_text, sizeof unlock_text, "    { long zero = 0; __atomic_store(&%s, &zero, 5); }\n", ctx->atomic_lock_name);
        }
        else
        {
            snprintf(lock_text, sizeof lock_text, "    while (_InterlockedCompareExchange(&%s, 1, 0) != 0) {}\n", ctx->atomic_lock_name);
            snprintf(unlock_text, sizeof unlock_text, "    _InterlockedCompareExchange(&%s, 0, 1);\n", ctx->atomic_lock_name);
        }

        if (is_tcc && tcc_integer[0] == '\0' && !ctx->atomic_helpers_msvc_declared)
        {
            ctx->atomic_helpers_msvc_declared = true;
            ss_fprintf(&ctx->atomic_helpers_declarations, "static long %s;\n\n", ctx->atomic_lock_name);
        }

        if (is_msvc && !ctx->atomic_helpers_msvc_declared)
        {
            ctx->atomic_helpers_msvc_declared = true;
            ss_fprintf(&ctx->atomic_helpers_declarations,
                       "char _InterlockedCompareExchange8(char volatile * p, char exchange, char comparand);\n"
                       "short _InterlockedCompareExchange16(short volatile * p, short exchange, short comparand);\n"
                       "long _InterlockedCompareExchange(long volatile * p, long exchange, long comparand);\n"
                       "__int64 _InterlockedCompareExchange64(__int64 volatile * p, __int64 exchange, __int64 comparand);\n"
                       "#pragma intrinsic(_InterlockedCompareExchange8, _InterlockedCompareExchange16, _InterlockedCompareExchange, _InterlockedCompareExchange64)\n"
                       "static long %s;\n\n", ctx->atomic_lock_name);
        }

        struct osstream signature_name = { 0 };
        struct osstream signature = { 0 };
        struct osstream d_param = { 0 };
        struct osstream r_decl = { 0 };
        struct osstream o_decl = { 0 };
        struct osstream n_decl = { 0 };
        struct osstream v_member = { 0 };
        struct osstream q_decl = { 0 };
        struct osstream pe_decl = { 0 };

        /* the output has no typedef, so every declaration spells the type */
        d_print_type(ctx, &d_param, &value_type, "d", false, false);
        d_print_type(ctx, &r_decl, &value_type, "r", false, false);
        d_print_type(ctx, &o_decl, &value_type, "o", false, false);
        d_print_type(ctx, &n_decl, &value_type, "n", false, false);
        d_print_type(ctx, &v_member, &value_type, "v", false, false);
        {
            struct type pointer_type = type_add_pointer(&value_type);
            d_print_type(ctx, &q_decl, &pointer_type, "q", false, false);
            d_print_type(ctx, &pe_decl, &pointer_type, "pe", false, false);
            type_destroy(&pointer_type);
        }

        if (is_load)
        {
            ss_fprintf(&signature_name, "%s(void * p)", helper_name);
        }
        else if (is_cas)
        {
            ss_fprintf(&signature_name, "%s(void * p, void * e, %s)", helper_name, empty_if_null(d_param.c_str));
        }
        else
        {
            ss_fprintf(&signature_name, "%s(void * p, %s)", helper_name, empty_if_null(operand_text.c_str));
        }

        if (is_cas)
        {
            ss_fprintf(&signature, "int %s", empty_if_null(signature_name.c_str));
        }
        else
        {
            d_print_type(ctx, &signature, &value_type, signature_name.c_str, false, false);
        }

        ss_fprintf(&ctx->atomic_helpers_declarations, "static %s;\n", empty_if_null(signature.c_str));
        ss_fprintf(&ctx->atomic_helpers_text, "static %s\n{\n", empty_if_null(signature.c_str));

        if (is_load && !is_msvc && !is_tcc)
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    %s;\n"
                       "    q = p;\n"
                       "    __atomic_load(q, &r, 5);\n"
                       "    return r;\n",
                       empty_if_null(q_decl.c_str), empty_if_null(r_decl.c_str));
        }
        else if (is_cas && !is_msvc && !is_tcc)
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    %s;\n"
                       "    q = p;\n"
                       "    pe = e;\n"
                       "    return __atomic_compare_exchange(q, pe, &d, 0, 5, 5);\n",
                       empty_if_null(q_decl.c_str), empty_if_null(pe_decl.c_str));
        }
        else if (is_load && tcc_integer[0] != '\0')
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    union { %s; %s i; } u;\n"
                       "    __atomic_load((%s *)p, &u.i, 5);\n"
                       "    return u.v;\n",
                       empty_if_null(v_member.c_str), tcc_integer, tcc_integer);
        }
        else if (is_cas && tcc_integer[0] != '\0')
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    union { %s; %s i; } x, y;\n"
                       "    %s;\n"
                       "    pe = e;\n"
                       "    x.v = *pe;\n"
                       "    y.v = d;\n"
                       "    if (__atomic_compare_exchange((%s *)p, &x.i, &y.i, 0, 5, 5)) return 1;\n"
                       "    *pe = x.v;\n"
                       "    return 0;\n",
                       empty_if_null(v_member.c_str), tcc_integer, empty_if_null(pe_decl.c_str), tcc_integer);
        }
        else if (is_load && msvc_cas[0] != '\0')
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    union { %s; %s i; } u;\n"
                       "    u.i = %s((%s volatile *)p, 0, 0);\n"
                       "    return u.v;\n",
                       empty_if_null(v_member.c_str), msvc_integer, msvc_cas, msvc_integer);
        }
        else if (is_cas && msvc_cas[0] != '\0')
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    union { %s; %s i; } x, y;\n"
                       "    %s;\n"
                       "    %s old;\n"
                       "    pe = e;\n"
                       "    x.v = *pe;\n"
                       "    y.v = d;\n"
                       "    old = %s((%s volatile *)p, y.i, x.i);\n"
                       "    if (old == x.i) return 1;\n"
                       "    x.i = old;\n"
                       "    *pe = x.v;\n"
                       "    return 0;\n",
                       empty_if_null(v_member.c_str), msvc_integer, empty_if_null(pe_decl.c_str), msvc_integer, msvc_cas, msvc_integer);
        }
        else if (is_load)
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    %s;\n"
                       "    q = p;\n"
                       "%s"
                       "    r = *q;\n"
                       "%s"
                       "    return r;\n",
                       empty_if_null(q_decl.c_str), empty_if_null(r_decl.c_str), lock_text, unlock_text);
        }
        else if (is_cas)
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    %s;\n"
                       "    unsigned char * a;\n"
                       "    unsigned char * b;\n"
                       "    unsigned int i;\n"
                       "    int equal;\n"
                       "    q = p;\n"
                       "    pe = e;\n"
                       "%s"
                       "    a = (unsigned char *)p;\n"
                       "    b = (unsigned char *)e;\n"
                       "    equal = 1;\n"
                       "    for (i = 0; i < sizeof(d); i++) if (a[i] != b[i]) equal = 0;\n"
                       "    if (equal) *q = d; else *pe = *q;\n"
                       "%s"
                       "    return equal;\n",
                       empty_if_null(q_decl.c_str), empty_if_null(pe_decl.c_str), lock_text, unlock_text);
        }
        else if (is_store || is_xchg)
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    o = %s(p);\n"
                       "    while (!%s(p, &o, v)) {}\n"
                       "    return %s;\n",
                       empty_if_null(o_decl.c_str), load_name, cas_name, is_xchg ? "o" : "v");
        }
        else
        {
            ss_fprintf(&ctx->atomic_helpers_text,
                       "    %s;\n"
                       "    %s;\n"
                       "    o = %s(p);\n"
                       "    do { n = o %s v; } while (!%s(p, &o, n));\n"
                       "    return %s;\n",
                       empty_if_null(o_decl.c_str), empty_if_null(n_decl.c_str), load_name, kind, cas_name, return_old ? "o" : "n");
        }

        ss_fprintf(&ctx->atomic_helpers_text, "}\n\n");

        ss_close(&signature_name);
        ss_close(&signature);
        ss_close(&d_param);
        ss_close(&r_decl);
        ss_close(&o_decl);
        ss_close(&n_decl);
        ss_close(&v_member);
        ss_close(&q_decl);
        ss_close(&pe_decl);
    }

    type_destroy(&value_type);
    ss_close(&value_type_text);
    ss_close(&operand_text);
    ss_close(&key);
}

static void codegen_visit_expression_core(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression);

/*
  Unary - and +. "- -x" must not become "--x" (decrement) and "+ +x" must not
  become "++x": a space is added when the operand starts with the same sign.
*/
static void codegen_emit_unary_sign(struct codegen_ctx* ctx, struct osstream* oss, char sign, struct expression* p_operand)
{
    struct osstream operand = { 0 };
    codegen_visit_expression(ctx, &operand, p_operand);
    ss_fprintf(oss, "%c", sign);
    if (operand.c_str != NULL && operand.c_str[0] == sign)
        ss_fprintf(oss, " ");
    ss_fprintf(oss, "%s", empty_if_null(operand.c_str));
    ss_close(&operand);
}

/*
  Visits p_expression into 'text'. The statements it hoists (ctx->add_this_before)
  are not left in the context: they go to 'hoisted', so the caller can decide
  where they run (a conditional branch, a loop condition...). The statements
  pending before the call are kept.
*/
static void codegen_visit_expression_captured(struct codegen_ctx* ctx,
                                              struct osstream* text,
                                              struct osstream* hoisted,
                                              struct expression* p_expression)
{
    struct osstream saved = { 0 };
    ss_swap(&saved, &ctx->add_this_before);
    codegen_visit_expression(ctx, text, p_expression);
    ss_swap(hoisted, &ctx->add_this_before);
    ss_swap(&ctx->add_this_before, &saved);
    ss_close(&saved);
}

/*
  An lvalue that the generated code reads more than once (a op= b converted,
  p++ of a VM pointer, a bitfield store). With side effects ("a[i++]") it is
  evaluated once: its address goes to a hidden pointer and "(*name)" is the text.
*/
static void codegen_emit_stable_lvalue(struct codegen_ctx* ctx, struct osstream* text, struct expression* p_lvalue)
{
    if (!expression_has_side_effects(p_lvalue))
    {
        codegen_visit_expression(ctx, text, p_lvalue);
        return;
    }

    char name[100] = { 0 };
    generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

    struct type pointer_type = type_add_pointer(&p_lvalue->object.type);
    struct osstream decl = { 0 };
    print_identation_core(&decl, ctx->indentation);
    print_tmp_storage(ctx, &decl, &pointer_type);
    d_print_type(ctx, &decl, &pointer_type, name, false, false);
    ss_fprintf(&decl, ";\n");
    ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
    ss_close(&decl);
    type_destroy(&pointer_type);

    struct osstream address = { 0 };
    codegen_visit_expression(ctx, &address, p_lvalue);

    struct osstream hoisted = { 0 };
    print_identation_core(&hoisted, ctx->indentation);
    ss_fprintf(&hoisted, "%s = &(%s);\n", name, empty_if_null(address.c_str));
    ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(hoisted.c_str));
    ss_close(&hoisted);
    ss_close(&address);

    ss_fprintf(text, "(*%s)", name);
}

/* a && b and a || b: the code hoisted by b must run only when b is evaluated */
static void codegen_emit_logical(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{
    const bool is_and = p_expression->expression_type == EXPR_LOGICAL_AND;

    struct osstream left = { 0 };
    struct osstream right = { 0 };
    struct osstream right_hoisted = { 0 };

    codegen_visit_expression(ctx, &left, p_expression->left); //lint 35
    codegen_visit_expression_captured(ctx, &right, &right_hoisted, p_expression->right); //lint 35

    if (right_hoisted.size == 0)
    {
        ss_fprintf(oss, "%s %s %s", empty_if_null(left.c_str), is_and ? "&&" : "||", empty_if_null(right.c_str));
    }
    else
    {
        char name[100] = { 0 };
        generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

        print_identation_core(&ctx->block_scope_declarators, ctx->indentation);
        ss_fprintf(&ctx->block_scope_declarators, "%sint %s;\n", ctx->options.no_register_temporaries ? "" : "register ", name);

        struct osstream* b = &ctx->add_this_before;
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "%s = (%s) != 0;\n", name, empty_if_null(left.c_str));
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, is_and ? "if (%s)\n" : "if (!%s)\n", name);
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "{\n");
        ss_fprintf(b, "%s", empty_if_null(right_hoisted.c_str));
        print_identation_core(b, ctx->indentation + 1);
        ss_fprintf(b, "%s = (%s) != 0;\n", name, empty_if_null(right.c_str));
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "}\n");

        ss_fprintf(oss, "%s", name);
    }

    ss_close(&left);
    ss_close(&right);
    ss_close(&right_hoisted);
}

/* a ? b : c: the code hoisted by b or c must run only in its own branch */
static void codegen_emit_conditional(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{
    struct osstream condition = { 0 };
    struct osstream left = { 0 };
    struct osstream right = { 0 };
    struct osstream left_hoisted = { 0 };
    struct osstream right_hoisted = { 0 };

    codegen_visit_expression(ctx, &condition, p_expression->condition_expr); //lint 35
    codegen_visit_expression_captured(ctx, &left, &left_hoisted, p_expression->left); //lint 35
    codegen_visit_expression_captured(ctx, &right, &right_hoisted, p_expression->right); //lint 35

    if (left_hoisted.size == 0 && right_hoisted.size == 0)
    {
        ss_fprintf(oss, "%s ? %s : %s", empty_if_null(condition.c_str), empty_if_null(left.c_str), empty_if_null(right.c_str));
    }
    else
    {
        const bool is_void = type_is_void(&p_expression->object.type);
        char name[100] = { 0 };
        generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

        if (!is_void)
        {
            struct type result_type = type_lvalue_conversion(&p_expression->object.type, &ctx->options.platform);
            struct osstream decl = { 0 };
            print_identation_core(&decl, ctx->indentation);
            print_tmp_storage(ctx, &decl, &result_type);
            d_print_type(ctx, &decl, &result_type, name, false, false);
            ss_fprintf(&decl, ";\n");
            ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
            ss_close(&decl);
            type_destroy(&result_type);
        }

        struct osstream* b = &ctx->add_this_before;
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "if (%s)\n", empty_if_null(condition.c_str));
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "{\n");
        ss_fprintf(b, "%s", empty_if_null(left_hoisted.c_str));
        print_identation_core(b, ctx->indentation + 1);
        if (is_void)
            ss_fprintf(b, "%s;\n", empty_if_null(left.c_str));
        else
            ss_fprintf(b, "%s = %s;\n", name, empty_if_null(left.c_str));
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "}\n");
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "else\n");
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "{\n");
        ss_fprintf(b, "%s", empty_if_null(right_hoisted.c_str));
        print_identation_core(b, ctx->indentation + 1);
        if (is_void)
            ss_fprintf(b, "%s;\n", empty_if_null(right.c_str));
        else
            ss_fprintf(b, "%s = %s;\n", name, empty_if_null(right.c_str));
        print_identation_core(b, ctx->indentation);
        ss_fprintf(b, "}\n");

        ss_fprintf(oss, is_void ? "(void)0" : "%s", name);
    }

    ss_close(&condition);
    ss_close(&left);
    ss_close(&right);
    ss_close(&left_hoisted);
    ss_close(&right_hoisted);
}

static void codegen_visit_expression(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{
    /*
      Arithmetic that produces a _BitInt(N) value is computed in the lowered
      type and wrapped to N bits here, so every expression of a _BitInt type
      holds an in-range value.
    */
    bool wrap = false;
    switch (p_expression->expression_type)
    {
    case EXPR_ADDITIVE_PLUS:
    case EXPR_ADDITIVE_MINUS:
    case EXPR_MULTIPLICATIVE_MULT:
    case EXPR_SHIFT_LEFT:
    case EXPR_UNARY_NEG:
    case EXPR_UNARY_BITNOT:
        wrap = codegen_bitint_result_needs_wrap(ctx, &p_expression->object.type);
        break;
    default:
        break;
    }

    const bool atomic_lvalue = ctx->atomic_lvalue;
    ctx->atomic_lvalue = false;

    const bool parenthesis_not_needed = ctx->parenthesis_not_needed;
    ctx->parenthesis_not_needed = false;

    const bool atomic_load =
        !atomic_lvalue &&
        (p_expression->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) &&
        !type_is_array(&p_expression->object.type) &&
        !object_has_constant_value(&p_expression->object) &&
        (p_expression->expression_type == EXPR_PRIMARY_DECLARATOR ||
         p_expression->expression_type == EXPR_POSTFIX_DOT ||
         p_expression->expression_type == EXPR_POSTFIX_ARROW ||
         p_expression->expression_type == EXPR_POSTFIX_ARRAY ||
         p_expression->expression_type == EXPR_UNARY_CONTENT);

    if (p_expression->expression_type == EXPR_PRIMARY_PARENTHESIS)
    {
        /* (a) is the same lvalue as a */
        ctx->atomic_lvalue = atomic_lvalue;
        ctx->parenthesis_not_needed = parenthesis_not_needed;
        codegen_visit_expression_core(ctx, oss, p_expression);
        ctx->atomic_lvalue = false;
        ctx->parenthesis_not_needed = false;
    }
    else if (atomic_load)
    {
        char helper_name[100] = { 0 };
        codegen_atomic_helper(ctx, &p_expression->object.type, "load", NULL, false, helper_name);
        ss_fprintf(oss, "%s(&", helper_name);
        codegen_visit_expression_core(ctx, oss, p_expression);
        ss_fprintf(oss, ")");
    }
    else if (wrap && codegen_emit_bitint_wrap_constant(ctx, oss, &p_expression->object.type, &p_expression->object))
    {
    }
    else if (wrap)
    {
        struct osstream text = { 0 };
        codegen_visit_expression_core(ctx, &text, p_expression);
        if (text.c_str != NULL)
        {
            codegen_emit_bitint_wrap_text(ctx, oss, &p_expression->object.type, text.c_str, false);
        }
        ss_close(&text);
    }
    else
    {
        codegen_visit_expression_core(ctx, oss, p_expression);
    }
}

static void codegen_visit_expression_core(struct codegen_ctx* ctx, struct osstream* oss, struct expression* p_expression)
{

    try
    {
        if (p_expression->expression_type == EXPR_CHECKED)
        {

            assert(p_expression->left);

            struct osstream add_this_before = { 0 };

            char name[100] = { 0 };
            generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

            struct osstream decl = { 0 };
            print_identation_core(&decl, ctx->indentation);
            print_tmp_storage(ctx, &decl, &p_expression->object.type);
            d_print_type(ctx, &decl,
                         &p_expression->object.type, name, false, false);
            ss_fprintf(&decl, ";\n");
            ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
            ss_close(&decl);

            print_identation_core(&add_this_before, ctx->indentation);
            ss_fprintf(&add_this_before, "%s = ", name);
            codegen_visit_expression(ctx, &add_this_before, p_expression->left); //lint 35 assert line 2757
            ss_fprintf(&add_this_before, ";\n");


            if (ctx->p_current_try_statement)
            {
                print_identation_core(&add_this_before, ctx->indentation);
                ss_fprintf(&add_this_before, "if (!%s)\n", name);
                print_identation_core(&add_this_before, ctx->indentation);
                ss_fprintf(&add_this_before, "{\n");

                ctx->indentation++;

                il_print_defer_list(ctx, &add_this_before, &p_expression->defer_list, p_expression->last_token);
                print_identation_core(&add_this_before, ctx->indentation);
                ss_fprintf(&add_this_before, "goto " CAKE_PREFIX_LABEL "%d;\n", ctx->p_current_try_statement->catch_label_id);
                ctx->indentation--;

                print_identation_core(&add_this_before, ctx->indentation);
                ss_fprintf(&add_this_before, "}\n");
            }
            ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(add_this_before.c_str));
            ss_fprintf(oss, "%s", name);
            ss_close(&add_this_before);
            return;
        }

        if (!ctx->address_of_argument &&
            p_expression->expression_type != EXPR_PRIMARY_STATEMENT_EXPRESSION &&
            p_expression->expression_type != EXPR_ASSIGNMENT_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_PLUS_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_MINUS_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_MULTI_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_DIV_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_MOD_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_AND_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_OR_ASSIGN &&
            p_expression->expression_type != EXPR_ASSIGNMENT_NOT_ASSIGN &&
            /* (f(), 1): the value is known but f() still has to run */
            (p_expression->expression_type != EXPR_EXPRESSION || !expression_has_side_effects(p_expression)) &&

            object_has_constant_value(&p_expression->object))
        {
            if (type_is_void_ptr(&p_expression->object.type) ||
                type_is_nullptr_t(&p_expression->object.type))
            {
                if (object_is_zero(&p_expression->object))
                {
                    if (ctx->define_nullptr)
                    {
                        ss_fprintf(oss, "NULL");
                        ctx->null_pointer_constant_used = true;
                    }
                    else
                    {
                        ss_fprintf(oss, "0");
                        //object_print_value(&ctx->options.platform, oss, &p_expression->object);
                    }
                    return;
                }
            }
            else if (type_is_arithmetic(&p_expression->object.type))
            {
                object_print_value(&ctx->options.platform, oss, &p_expression->object);
                return;
            }
        }
        ctx->address_of_argument = false;

        switch (p_expression->expression_type)
        {
        case EXPR_INVALID:
            assert(false);
            break;

        case EXPR_PRIMARY__FUNC__:
        {
            assert(ctx->p_current_function_opt);

            /* declared on the first __func__ of the function: __cake_func_f, __cake_func_f_add, __cake_func_literal */
            if (ctx->func_variable_name[0] == '\0')
            {
                char func_name[200] = { 0 };
                if (ctx->p_current_function_opt->name_opt) //lint 33 33 33 assert line 2851
                {
                    /* local functions are renamed; __func__ is the source name (N3884) */
                    const char* source_name = ctx->p_current_function_opt->original_name ?
                        ctx->p_current_function_opt->original_name :
                        ctx->p_current_function_opt->name_opt->lexeme; //lint 33 assert line 2851
                    snprintf(func_name, sizeof func_name, "%s", source_name);
                }
                else
                {
                    snprintf(func_name, sizeof func_name, "unnamed");
                }

                char base_name[220] = { 0 };
                snprintf(base_name, sizeof base_name, FUNC_NAME_BASE_NAME "%s", generated_function_name_part(ctx->p_current_function_opt));
                generate_file_scope_new_name(ctx, base_name, sizeof ctx->func_variable_name, ctx->func_variable_name);
                ss_fprintf(&ctx->add_this_before_external_decl, "static char %s[] = \"%s\";\n", ctx->func_variable_name, func_name);
            }
            ss_fprintf(oss, "%s", ctx->func_variable_name);

        }
        break;

        case EXPR_PRIMARY_DECLARATOR:
        {
            assert(p_expression->declarator != NULL && p_expression->declarator->declaration_specifiers != NULL);

            const char* declarator_name = "";
            if (p_expression->declarator->name_opt) //lint 33 assert line 2884
                declarator_name = p_expression->declarator->name_opt->lexeme; //lint 33 assert line 2884

            bool is_function = type_is_function(&p_expression->declarator->object.type); //lint 33 assert line 2884

            if (is_function &&
            p_expression->declarator->function_body == NULL &&
            strcmp(declarator_name, "__assert_fail") == 0) //lint 33 assert line 2884
            {
                ctx->assert_fail_used = true;
            }

            if (is_function &&
            p_expression->declarator->function_body == NULL &&
            strcmp(declarator_name, "__assert_rtn") == 0) //lint 33 assert line 2884
            {
                ctx->assert_rtn_used = true;
            }

            if (is_function &&
            (p_expression->declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)) //lint 33 assert line 2884
            {

                /*
          Function parameters are pointers.
          Example:

          void f(void callback(void* data)) {
            callback(0);
          }

        */
                is_function = false;
            }

            if (p_expression->declarator->name_opt == NULL) throw; //lint 33 assert line 2884

            bool is_local_function_definition = false;
            if (is_function)
            {
                is_local_function_definition =
                    p_expression->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE &&
                    p_expression->declarator->function_body != NULL; //lint 33 assert line 2884
            }

            const bool is_static =
                p_expression->declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC; //lint 33 33 assert line 2884, 2885

            const bool is_auto =
                p_expression->declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO; //lint 33 33 assert line 2884, 2885

            const bool is_extern = p_expression->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN;

            const bool is_local =
                (!is_static && !is_extern) &&
                p_expression->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE;

            if (is_function)
            {
                ss_fprintf(oss, "%s", p_expression->declarator->name_opt->lexeme); //lint 33 assert line 2884

                struct map_entry* p = hashmap_find(&ctx->file_scope_declarator_map, declarator_name);

                /*
                  __builtin_* functions are known by the target compiler and
                  cannot be redeclared, so no prototype is generated for them.
                */
                const bool is_compiler_builtin =
                    strncmp(declarator_name, "__builtin_", sizeof("__builtin_") - 1) == 0 ||
                    strncmp(declarator_name, "__atomic_", sizeof("__atomic_") - 1) == 0 ||
                    strncmp(declarator_name, "__c11_atomic_", sizeof("__c11_atomic_") - 1) == 0;

                const bool needs_declaration =
                    !is_compiler_builtin &&
                    ((p == NULL) ||
                     (!is_static && p->type == TAG_TYPE_NUMBER && p->data.number == DECLARATOR_GENERATED));

                if (needs_declaration)
                {
                    struct hash_item_set i = { 0 };
                    i.number = DECLARATOR_PROTOTYPE_GENERATED;
                    hashmap_set(&ctx->file_scope_declarator_map, declarator_name, &i);
                    hash_item_set_destroy(&i);

                    if (p != NULL && p->type == TAG_TYPE_NUMBER)
                    {
                        /*
                      hashmap_set does not overwrite an existing NUMBER
                      entry's value (see hashmap.c), so upgrade it here
                      directly through the entry we already found.
                    */
                        p->data.number = DECLARATOR_PROTOTYPE_GENERATED;
                    }

                    struct osstream ss = { 0 };

                    assert(p_expression->declarator != NULL);

                    struct declarator* p_function_defined = declarator_get_function_definition(p_expression->declarator); //lint 35 assert line 2987

                    /*
                        extern prototype, then a static (inline) definition - accepted
                        for TCC, whose mingw headers do it: the definition decides
                    */
                    const bool defined_static_or_inline =
                        p_function_defined != NULL &&
                        p_function_defined->declaration_specifiers != NULL &&
                        ((p_function_defined->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) ||
                         (p_function_defined->declaration_specifiers->function_specifier_flags & FUNCTION_SPECIFIER_INLINE));

                    if ((defined_static_or_inline || is_local_function_definition || is_auto) && !is_static)
                    {
                        ss_fprintf(&ss, "static ");
                    }
                    /* the static of the definition replaces the extern of the first declaration */
                    const bool print_storage = !(defined_static_or_inline && !is_static);
                    d_print_type(ctx, &ss, &p_expression->object.type, declarator_name, print_storage, false);
                    ss_fprintf(&ctx->add_this_before_external_decl, "%s", empty_if_null(ss.c_str));
                    ss_fprintf(&ctx->add_this_before_external_decl, ";\n");

                    /* a definition without static or inline is generated at its own place */
                    if (p_function_defined && (defined_static_or_inline || is_auto || is_local_function_definition))
                    {
                        //We need to find the function..

                        struct osstream local3 = { 0 };
                        struct osstream local4 = { 0 };
                        d_print_type(ctx, &local4, &p_function_defined->object.type, declarator_name, false, true);

                        emit_line_directive(ctx, &local3, p_function_defined->first_token_opt);
                        ss_fprintf(&local3, "static %s\n", empty_if_null(local4.c_str));

                        codegen_visit_function_body(ctx, &local3, p_function_defined);

                        assert(ss.c_str);
                        assert(oss->c_str);

                        ss_fprintf(&ctx->add_this_after_external_decl, "\n");
                        ss_fprintf(&ctx->add_this_after_external_decl, "%s", empty_if_null(local3.c_str));

                        ss_close(&local3);
                        ss_close(&local4);
                    }

                    ss_close(&ss);
                }
            }
            else if (is_local)
            {
                ss_fprintf(oss, "%s", p_expression->declarator->name_opt->lexeme); //lint 33 assert line 2884
            }
            else
            {
                /*
           local static declarators are generated on-demand.
        */

                void* p = hashmap_find(&ctx->file_scope_declarator_map, declarator_name);
                if (p == NULL)
                {
                    /* first time, let´s generate it */

            /* insert in a map to avoid generating it again */
                    const bool has_initializer =
                        p_expression->p_init_declarator != NULL &&
                        p_expression->p_init_declarator->initializer != NULL;

                    struct hash_item_set i = { 0 };
                    i.number = has_initializer ? DECLARATOR_INITIALIZED : DECLARATOR_GENERATED;
                    hashmap_set(&ctx->file_scope_declarator_map, declarator_name, &i);

                    assert(p_expression->declarator && p_expression->declarator->name_opt);

                    struct osstream ss = { 0 };

                    d_print_type(ctx, &ss, &p_expression->object.type, declarator_name, true, false);

                    if (p_expression->p_init_declarator &&
                    p_expression->p_init_declarator->initializer)
                    {
                        print_initializer(ctx, &ss, p_expression->p_init_declarator, true);
                        assert(ss.c_str);
                        ss_fprintf(&ctx->add_this_before_external_decl, "%s\n", empty_if_null(ss.c_str));
                    }
                    else
                    {
                        assert(ss.c_str);
                        ss_fprintf(&ctx->add_this_before_external_decl, "%s;\n", ss.c_str);
                    }

                    ss_close(&ss);
                    hash_item_set_destroy(&i);
                }

                ss_fprintf(oss, "%s", p_expression->declarator->name_opt->lexeme); //lint 33 assert line 2884
            }

        }
        break;

        case EXPR_PRIMARY_STRING_LITERAL:
            il_print_string(p_expression->first_token, p_expression->last_token, oss);
            break;

        case EXPR_PRIMARY_ENUMERATOR:
        case EXPR_PRIMARY_CHAR_LITERAL:
        case EXPR_PRIMARY_NUMBER:
        case EXPR_PRIMARY_PREDEFINED_CONSTANT:
            object_print_value(&ctx->options.platform, oss, &p_expression->object);
            break;

        case EXPR_PRIMARY_PARENTHESIS:

            assert(p_expression->right != NULL);
            const bool parenthesis_not_needed = ctx->parenthesis_not_needed;
            ctx->parenthesis_not_needed = false;

            bool child_needs_parenthesis = true;
            if (parenthesis_not_needed)
            {
                /* keep if ((a = b)), the usual way to silence the assignment warning */
                switch (p_expression->right->expression_type) //lint 33 assert line 3112
                {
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
                    child_needs_parenthesis = true;
                    break;

                default:
                    child_needs_parenthesis = false;
                    break;
                }
            }
            else switch (p_expression->right->expression_type) //lint 33 assert line 3112
            {
            case EXPR_PRIMARY_PARENTHESIS:
            case EXPR_PRIMARY_STRING_LITERAL:
            case EXPR_PRIMARY__FUNC__:
            case EXPR_PRIMARY_CHAR_LITERAL:
            case EXPR_PRIMARY_PREDEFINED_CONSTANT:
            case EXPR_PRIMARY_GENERIC:
            case EXPR_PRIMARY_NUMBER:
            case EXPR_POSTFIX_FUNCTION_CALL:
            case EXPR_POSTFIX_ARRAY:
            case EXPR_POSTFIX_DOT:
            case EXPR_POSTFIX_ARROW:
            case EXPR_POSTFIX_INCREMENT:
            case EXPR_POSTFIX_DECREMENT:
                child_needs_parenthesis = false;
                break;

            case EXPR_PRIMARY_ENUMERATOR:
            case EXPR_PRIMARY_DECLARATOR:
                /* a constant may print as -1 */
                child_needs_parenthesis = object_has_constant_value(&p_expression->right->object); //lint 33 assert line 3112
                break;

            default:
                break;
            }

            if (!child_needs_parenthesis)
            {
                /* primary and postfix children never need ( ) */
                ctx->parenthesis_not_needed = parenthesis_not_needed;
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3112
            }
            else
            {
                ss_fprintf(oss, "(");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3112
                ss_fprintf(oss, ")");
            }

            break;

        case EXPR_PRIMARY_STATEMENT_EXPRESSION:
        {
            assert(p_expression->compound_statement);

            if (type_is_void(&p_expression->object.type))
            {
                /*
                    A void statement-expression (e.g. `({ ... });` with no
                    trailing value, or ending in a void expression) has no
                    result to hoist into a temporary. Declaring `void name;`
                    is not valid C, so just emit the compound statement's
                    side effects here. But this expression can still be used
                    as a subexpression (e.g. the right side of a comma
                    operator), so `oss` still needs a syntactically valid
                    void placeholder value instead of nothing.
                */
                struct osstream local = { 0 };

                codegen_visit_compound_statement_2(NULL, ctx, &local, p_expression->compound_statement); //lint 35 assert line 3186

                ss_fprintf(&ctx->add_this_before, "%s", local.c_str);
                ss_close(&local);

                ss_fprintf(oss, "(void)0");
            }
            else
            {
                char name[100] = { 0 };
                generate_name(ctx, CAKE_PREFIX_LOCAL, sizeof name, name);

                struct osstream local = { 0 };

                ss_swap(&ctx->block_scope_declarators, &local);
                print_identation_core(&local, ctx->indentation);
                d_print_type(ctx, &local, &p_expression->object.type, name, false, false);
                ss_fprintf(&local, ";\n", name);
                ss_fprintf(&ctx->block_scope_declarators, "%s", local.c_str);

                ss_clear(&local);

                //we need to change the last statment
                codegen_visit_compound_statement_2(name, ctx, &local, p_expression->compound_statement); //lint 35 assert line 3186

                ss_fprintf(&ctx->add_this_before, "%s", local.c_str);
                ss_close(&local);
                ss_fprintf(oss, "%s", name);
            }
        }
        break;

        case EXPR_PRIMARY_GENERIC:
            assert(p_expression->generic_selection != NULL);

            if (p_expression->generic_selection->p_view_selected_expression) //lint 33 assert line 3235
            {
                codegen_visit_expression(ctx, oss, p_expression->generic_selection->p_view_selected_expression); //lint 33 assert line 3235
            }
            break;

        case EXPR_UNARY_STATIC_ASSERTION:
            if (p_expression->static_assertion &&
            p_expression->static_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT &&
            ctx->options.runtime_asserts)
            {
                codegen_emit_runtime_assert_expr(ctx, oss, p_expression->static_assertion);
            }
            else
            {
                /*
                    compile_assert / static_assert (and _Assert without the
                    -runtime-asserts flag) are compile-time only: a void no-op.
                */
                ss_fprintf(oss, "(void)0");
            }
            break;

        case EXPR_UNARY_GCC__BUILTIN_OFFSETOF:

            if (p_expression->offsetof_member_designator == NULL) throw;

            if (object_has_constant_value(&p_expression->object))
            {
                /* offset computed at compile time */
                object_print_value(&ctx->options.platform, oss, &p_expression->object);
            }
            else
            {
                /*
                  n3958: some array index is not a constant expression.
                  Emit  (constant_part + (index1) * elem_size1 + ...)
                  folding every constant designator into constant_part.
                */
                unsigned long long constant_part = 0;
                struct offsetof_designator* p_designator = p_expression->offsetof_member_designator;
                while (p_designator)
                {
                    if (p_designator->identifier != NULL)
                    {
                        constant_part += p_designator->member_offset;
                    }
                    else if (p_designator->index != NULL &&
                             object_has_constant_value(&p_designator->index->object))
                    {
                        constant_part += object_to_unsigned_long_long(&p_designator->index->object) * p_designator->element_size;
                    }
                    p_designator = p_designator->next;
                }

                ss_fprintf(oss, "((");
                d_print_type(ctx, oss, &p_expression->object.type, NULL, false, false);
                ss_fprintf(oss, ")%llu", constant_part);

                p_designator = p_expression->offsetof_member_designator;
                while (p_designator)
                {
                    if (p_designator->index != NULL &&
                        !object_has_constant_value(&p_designator->index->object))
                    {
                        ss_fprintf(oss, " + (");
                        d_print_type(ctx, oss, &p_expression->object.type, NULL, false, false);
                        ss_fprintf(oss, ")(");
                        codegen_visit_expression(ctx, oss, p_designator->index);
                        ss_fprintf(oss, ") * %zu", p_designator->element_size);
                    }
                    p_designator = p_designator->next;
                }
                ss_fprintf(oss, ")");
            }
            break;

        case EXPR_UNARY_GCC__BUILTIN_VA_START:
            assert(p_expression->left != NULL);

            if (p_expression->right != NULL)
            {
                ss_fprintf(oss, "__builtin_va_start(");
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3315
                ss_fprintf(oss, ", ");
                codegen_visit_expression(ctx, oss, p_expression->right);
                ss_fprintf(oss, ")");
            }
            else
            {
                /*
                  The second argument is optional in C23. Before C23 it is
                  the last named parameter, so we insert it.
                */
                const struct param* p_last_param =
                    ctx->p_current_function_opt ? ctx->p_current_function_opt->object.type.params.tail : NULL;

                if (p_last_param && p_last_param->type.name_opt)
                {
                    ss_fprintf(oss, "__builtin_va_start(");
                    codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3315
                    ss_fprintf(oss, ", %s)", p_last_param->type.name_opt);
                }
                else
                {
                    /*
                      f(...) has no named parameter (C23 only), or it is
                      unnamed. The generated code needs a C23 compiler
                      (warning W_VA_START_REQUIRES_C23).
                    */
                    ss_fprintf(oss, "__builtin_c23_va_start(");
                    codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3315
                    ss_fprintf(oss, ")");
                }
            }
            break;

        case EXPR_UNARY_GCC__BUILTIN_VA_END:
            assert(p_expression->left != NULL);
            ss_fprintf(oss, "__builtin_va_end(");
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3355
            ss_fprintf(oss, ")");
            break;

        case EXPR_UNARY_GCC__BUILTIN_VA_COPY:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);

            ss_fprintf(oss, "__builtin_va_copy(");
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3362
            ss_fprintf(oss, ", ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3363
            ss_fprintf(oss, ")");
            break;

        case EXPR_UNARY_GCC__BUILTIN_VA_ARG:
            assert(p_expression->left != NULL);

            ss_fprintf(oss, "__builtin_va_arg(");
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3373

            if (p_expression->type_name)
            {
                ss_fprintf(oss, ", ");
                d_print_type(ctx, oss, &p_expression->type_name->type, NULL, false, false);
            }
            ss_fprintf(oss, ")");
            break;

        case EXPR_POSTFIX_DOT:
        {
            assert(p_expression->left != NULL);

            struct osstream left = { 0 };
            codegen_visit_expression(ctx, &left, p_expression->left); //lint 35 assert line 3388
            codegen_emit_member(ctx, oss, &p_expression->left->object.type, p_expression->member_index, left.c_str ? left.c_str : "", "."); //lint 33 assert line 3388
            ss_close(&left);
        }
        break;

        case EXPR_POSTFIX_ARROW:
        {
            assert(p_expression->left != NULL);

            struct osstream left = { 0 };
            codegen_visit_expression(ctx, &left, p_expression->left); //lint 35 assert line 3399

            /* the left side can be an array: block->l with CHAR64LONG16 block[1] */
            struct type t = type_is_array(&p_expression->left->object.type) ?
                get_array_item_type(&p_expression->left->object.type) :
                type_remove_pointer(&p_expression->left->object.type); //lint 33 33 33 assert line 3399

            codegen_emit_member(ctx, oss, &t, p_expression->member_index, left.c_str ? left.c_str : "", "->");
            type_destroy(&t);
            ss_close(&left);

        }
        break;

        case EXPR_POSTFIX_INCREMENT:
            assert(p_expression->left != NULL);

            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->left, "+", NULL, true, true)) //lint 35 assert line 3417
            {
            }
            else if (p_expression->left->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 assert line 3417
            {
                struct type int_type = type_make_int_bool_like();
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->left->object.type, "+", &int_type, true, helper_name); //lint 33 assert line 3417
                type_destroy(&int_type);
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3417
                ss_fprintf(oss, ", 1)");
            }
            else if (codegen_is_vm_pointer(&p_expression->left->object.type)) //lint 33 assert line 3417
            {
                codegen_vm_ptr_postfix_step(ctx, oss, p_expression->left, "+"); //lint 35 assert line 3417
            }
            else if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->left->object.type))
            {
                codegen_emit_converted_postfix(ctx, oss, p_expression, true);
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3417
                ss_fprintf(oss, "++");
            }
            break;

        case EXPR_POSTFIX_DECREMENT:
            assert(p_expression->left != NULL);

            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->left, "-", NULL, true, true)) //lint 35 assert line 3463
            {
            }
            else if (p_expression->left->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 assert line 3463
            {
                struct type int_type = type_make_int_bool_like();
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->left->object.type, "-", &int_type, true, helper_name); //lint 33 assert line 3463
                type_destroy(&int_type);
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3463
                ss_fprintf(oss, ", 1)");
            }
            else if (codegen_is_vm_pointer(&p_expression->left->object.type)) //lint 33 assert line 3463
            {
                codegen_vm_ptr_postfix_step(ctx, oss, p_expression->left, "-"); //lint 35 assert line 3463
            }
            else if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->left->object.type))
            {
                codegen_emit_converted_postfix(ctx, oss, p_expression, false);
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3463
                ss_fprintf(oss, "--");
            }
            break;

        case EXPR_POSTFIX_ARRAY:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);

            /*
           We need to check if A is VM,
              A[i0][i1][i2]...[ik]
           if it is we have a [flat_index]
        */

            struct expression* expr0 = p_expression;
            while (expr0 && expr0->expression_type == EXPR_POSTFIX_ARRAY)
            {
                expr0 = expr0->left;
            }

            if (expr0 && type_is_vm(&expr0->object.type))
            {
                /*
               A[i0][i1][i2]...[ik]

               Lower to:

               offset =
                   i0 * (d1*d2*...*dk)
                 + i1 * (d2*d3*...*dk)
                 + ...
                 + ik

               A[offset]
            */

                struct osstream offset_flat = { 0 };

                struct expression* expr = p_expression;
                while (expr && expr->expression_type == EXPR_POSTFIX_ARRAY)
                {
                    assert(expr->right != NULL);
                    if (offset_flat.size > 0)
                        ss_fprintf(&offset_flat, " + ");

                    if (is_primary_expression(expr->right->expression_type)) //lint 33 assert line 3545
                    {
                        codegen_visit_expression(ctx, &offset_flat, expr->right); //lint 35 35 assert line 3545
                    }
                    else
                    {
                        ss_fprintf(&offset_flat, "(");
                        codegen_visit_expression(ctx, &offset_flat, expr->right); //lint 35 35 assert line 3545
                        ss_fprintf(&offset_flat, ")");
                    }

                    assert(expr->left);
                    struct type* p_type = expr->left->object.type.next; //lint 33 assert line 3560
                    while (p_type && type_is_array(p_type))
                    {
                        if (p_type->array_num_elements > 0)
                        {
                            ss_fprintf(&offset_flat, " * %zu", p_type->array_num_elements);
                        }
                        else
                        {
                            ss_fprintf(&offset_flat, " * ");
                            vm_emit_dim(ctx, &offset_flat, p_type);
                        }
                        p_type = p_type->next;
                    }

                    expr = expr->left;
                }

                if (expr == NULL)
                {
                    ss_close(&offset_flat);
                    throw;
                }

                /*
                   When the chain stops short of the innermost dimension
                   (`a[1]` on `int a[n][m]`) the C expression is a
                   sub-array that decays to a pointer to its first
                   element. The flattened `A[offset]` is that first
                   ELEMENT, so take its address -- `&A[offset]` -- to get
                   what the decay would have produced. Every consumer is
                   then correct: `int* r = a[1]`, `*a[1]`, `a[1] + k`,
                   `f(a[1])`, and `&a[1]` (EXPR_UNARY_ADDRESSOF casts
                   this same pointer to the pointer-to-array type).
                */
                if (type_is_array(&p_expression->object.type))
                {
                    ss_fprintf(oss, "&");
                }

                if (type_is_pointer(&expr->object.type))
                {
                    codegen_emit_flattened_vm_pointer(ctx, oss, expr);
                }
                else
                {
                    codegen_visit_expression(ctx, oss, expr);
                }
                ss_fprintf(oss, "[");
                ss_fprintf(oss, "%s", empty_if_null(offset_flat.c_str));
                ss_fprintf(oss, "]");
                ss_close(&offset_flat);
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3509
                ss_fprintf(oss, "[");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3510
                ss_fprintf(oss, "]");
            }

            break;

        case EXPR_POSTFIX_FUNCTION_CALL:
        {
            assert(p_expression->left != NULL);

            /* the __c11_atomic and __atomic builtins used by <stdatomic.h> call the same helpers as _Atomic operators */
            struct argument_expression* p_first_argument = p_expression->argument_expression_list.head;
            const char* atomic_builtin = NULL;
            if (p_expression->left->expression_type == EXPR_PRIMARY_DECLARATOR &&
                p_expression->left->declarator &&
                p_expression->left->declarator->name_opt &&
                p_first_argument) //lint 33 33 33 assert line 3626
            {
                atomic_builtin = p_expression->left->declarator->name_opt->lexeme; //lint 33 assert line 3626
            }

            const char* atomic_kind = NULL;
            bool atomic_return_old = false;
            int atomic_expected_index = -1;
            int atomic_value_index = -1;
            bool atomic_value_by_pointer = false;
            int atomic_result_index = -1;
            bool atomic_is_fence = false;
            bool atomic_is_lock_free = false;

            if (atomic_builtin == NULL)
            {
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_load") == 0 || strcmp(atomic_builtin, "__atomic_load_n") == 0)
            {
                atomic_kind = "load";
            }
            else if (strcmp(atomic_builtin, "__atomic_load") == 0)
            {
                atomic_kind = "load";
                atomic_result_index = 1;
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_store") == 0 || strcmp(atomic_builtin, "__atomic_store_n") == 0 ||
                     strcmp(atomic_builtin, "__c11_atomic_init") == 0)
            {
                atomic_kind = "store";
                atomic_value_index = 1;
            }
            else if (strcmp(atomic_builtin, "__atomic_store") == 0)
            {
                atomic_kind = "store";
                atomic_value_index = 1;
                atomic_value_by_pointer = true;
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_exchange") == 0 || strcmp(atomic_builtin, "__atomic_exchange_n") == 0)
            {
                atomic_kind = "xchg";
                atomic_value_index = 1;
            }
            else if (strcmp(atomic_builtin, "__atomic_exchange") == 0)
            {
                atomic_kind = "xchg";
                atomic_value_index = 1;
                atomic_value_by_pointer = true;
                atomic_result_index = 2;
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_compare_exchange_strong") == 0 ||
                     strcmp(atomic_builtin, "__c11_atomic_compare_exchange_weak") == 0 ||
                     strcmp(atomic_builtin, "__atomic_compare_exchange_n") == 0)
            {
                atomic_kind = "cas";
                atomic_expected_index = 1;
                atomic_value_index = 2;
            }
            else if (strcmp(atomic_builtin, "__atomic_compare_exchange") == 0)
            {
                atomic_kind = "cas";
                atomic_expected_index = 1;
                atomic_value_index = 2;
                atomic_value_by_pointer = true;
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_thread_fence") == 0 || strcmp(atomic_builtin, "__atomic_thread_fence") == 0 ||
                     strcmp(atomic_builtin, "__c11_atomic_signal_fence") == 0 || strcmp(atomic_builtin, "__atomic_signal_fence") == 0)
            {
                atomic_is_fence = true;
            }
            else if (strcmp(atomic_builtin, "__c11_atomic_is_lock_free") == 0 || strcmp(atomic_builtin, "__atomic_is_lock_free") == 0 ||
                     strcmp(atomic_builtin, "__atomic_always_lock_free") == 0)
            {
                atomic_is_lock_free = true;
            }
            else
            {
                static const char* const fetch_builtins[][3] = {
                    { "__c11_atomic_fetch_add", "+", "old" }, { "__atomic_fetch_add", "+", "old" }, { "__atomic_add_fetch", "+", "new" },
                    { "__c11_atomic_fetch_sub", "-", "old" }, { "__atomic_fetch_sub", "-", "old" }, { "__atomic_sub_fetch", "-", "new" },
                    { "__c11_atomic_fetch_and", "&", "old" }, { "__atomic_fetch_and", "&", "old" }, { "__atomic_and_fetch", "&", "new" },
                    { "__c11_atomic_fetch_or", "|", "old" }, { "__atomic_fetch_or", "|", "old" }, { "__atomic_or_fetch", "|", "new" },
                    { "__c11_atomic_fetch_xor", "^", "old" }, { "__atomic_fetch_xor", "^", "old" }, { "__atomic_xor_fetch", "^", "new" },
                };
                for (int i = 0; i < (int)(sizeof fetch_builtins / sizeof fetch_builtins[0]); i++)
                {
                    if (strcmp(atomic_builtin, fetch_builtins[i][0]) == 0)
                    {
                        atomic_kind = fetch_builtins[i][1];
                        atomic_return_old = strcmp(fetch_builtins[i][2], "old") == 0;
                        atomic_value_index = 1;
                        break;
                    }
                }
            }

            const bool is_msvc = ctx->options.platform.code_msvc_like_atomics;

            if (atomic_is_lock_free && p_first_argument)
            {
                /* the helpers of sizes 1, 2, 4 and 8 have no lock; the others (3, 5, 6, 7...) use the spin lock */
                if (object_has_constant_value(&p_first_argument->expression->object) &&
                    type_is_integer(&p_first_argument->expression->object.type))
                {
                    const unsigned long long size = object_to_unsigned_long_long(&p_first_argument->expression->object);
                    ss_fprintf(oss, (size == 1 || size == 2 || size == 4 || size == 8) ? "1" : "0");
                    break;
                }

                ss_fprintf(oss, "(");
                codegen_visit_expression(ctx, oss, p_first_argument->expression);
                ss_fprintf(oss, " <= 8)");
                break;
            }

            if (atomic_is_fence && is_msvc)
            {
                /* an interlocked operation is a full barrier */
                struct type int_type = type_make_int_bool_like();
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &int_type, "load", NULL, false, helper_name);
                type_destroy(&int_type);
                ss_fprintf(oss, "%s(&%s)", helper_name, ctx->atomic_lock_name);
                break;
            }

            if (atomic_kind != NULL &&
                p_first_argument &&
                type_is_pointer(&p_first_argument->expression->object.type))
            {
                struct argument_expression* arguments[6] = { 0 };
                int argument_count = 0;
                for (struct argument_expression* p_argument = p_expression->argument_expression_list.head;
                     p_argument != NULL && argument_count < 6;
                     p_argument = p_argument->next)
                {
                    arguments[argument_count++] = p_argument;
                }

                struct type atomic_type = type_remove_pointer(&p_first_argument->expression->object.type);
                struct type* p_operand_type = NULL;
                if (atomic_value_index >= 0 && atomic_value_index < argument_count && !atomic_value_by_pointer &&
                    strcmp(atomic_kind, "store") != 0 && strcmp(atomic_kind, "xchg") != 0 && strcmp(atomic_kind, "cas") != 0)
                {
                    p_operand_type = &arguments[atomic_value_index]->expression->object.type;
                }

                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &atomic_type, atomic_kind, p_operand_type, atomic_return_old, helper_name);
                type_destroy(&atomic_type);

                if (atomic_result_index >= 0 && atomic_result_index < argument_count)
                {
                    ss_fprintf(oss, "(*(");
                    codegen_visit_expression(ctx, oss, arguments[atomic_result_index]->expression);
                    ss_fprintf(oss, ") = ");
                }

                ss_fprintf(oss, "%s(", helper_name);
                codegen_visit_expression(ctx, oss, p_first_argument->expression);

                if (atomic_expected_index >= 0 && atomic_expected_index < argument_count)
                {
                    ss_fprintf(oss, ", ");
                    codegen_visit_expression(ctx, oss, arguments[atomic_expected_index]->expression);
                }

                if (atomic_value_index >= 0 && atomic_value_index < argument_count)
                {
                    ss_fprintf(oss, atomic_value_by_pointer ? ", *(" : ", ");
                    codegen_visit_expression(ctx, oss, arguments[atomic_value_index]->expression);
                    if (atomic_value_by_pointer)
                    {
                        ss_fprintf(oss, ")");
                    }
                }

                ss_fprintf(oss, ")");

                if (atomic_result_index >= 0 && atomic_result_index < argument_count)
                {
                    ss_fprintf(oss, ")");
                }
                break;
            }

            /* tcc on macOS does not know __builtin_inf and __builtin_fabs */
            const char* builtin_name = NULL;
            if (p_expression->left->expression_type == EXPR_PRIMARY_DECLARATOR &&
                p_expression->left->declarator &&
                p_expression->left->declarator->name_opt) //lint 33 33 33 assert line 3626
            {
                builtin_name = p_expression->left->declarator->name_opt->lexeme; //lint 33 assert line 3626
            }

            const char* builtin_cast = NULL;
            bool builtin_is_inf = false;
            if (builtin_name == NULL || !ctx->options.platform.code_tcc_like_no_builtin_inf)
            {
            }
            else if (strcmp(builtin_name, "__builtin_inf") == 0)
            {
                builtin_cast = "(double)";
                builtin_is_inf = true;
            }
            else if (strcmp(builtin_name, "__builtin_inff") == 0)
            {
                builtin_cast = "(float)";
                builtin_is_inf = true;
            }
            else if (strcmp(builtin_name, "__builtin_infl") == 0)
            {
                builtin_cast = "(long double)";
                builtin_is_inf = true;
            }
            else if (strcmp(builtin_name, "__builtin_fabs") == 0)
            {
                builtin_cast = "(double)";
            }
            else if (strcmp(builtin_name, "__builtin_fabsf") == 0)
            {
                builtin_cast = "(float)";
            }
            else if (strcmp(builtin_name, "__builtin_fabsl") == 0)
            {
                builtin_cast = "(long double)";
            }

            if (builtin_cast != NULL && builtin_is_inf)
            {
                /* same overflowing product used for infinity constants */
                ss_fprintf(oss, "(%s(1e+300 * 1e+300))", builtin_cast);
                break;
            }

            if (builtin_cast != NULL && p_first_argument && p_first_argument->next == NULL)
            {
                /* the argument is evaluated twice */
                ss_fprintf(oss, "(%s(", builtin_cast);
                codegen_visit_expression(ctx, oss, p_first_argument->expression);
                ss_fprintf(oss, ") < 0 ? -%s(", builtin_cast);
                codegen_visit_expression(ctx, oss, p_first_argument->expression);
                ss_fprintf(oss, ") : %s(", builtin_cast);
                codegen_visit_expression(ctx, oss, p_first_argument->expression);
                ss_fprintf(oss, "))");
                break;
            }

            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 3626

            /*
              The parameters live in the function type: for a call through a
              pointer (cb(5) with void (*cb)(bool)) it is behind the pointer.
              The conversions of the arguments (bool, _BitInt, VM) need them.
            */
            const struct type* p_function_type = &p_expression->left->object.type; //lint 33
            while (p_function_type != NULL && p_function_type->category != TYPE_CATEGORY_FUNCTION)
                p_function_type = p_function_type->next;

            struct param* param = p_function_type ? p_function_type->params.head : NULL;

            ss_fprintf(oss, "(");
            struct argument_expression* arg = p_expression->argument_expression_list.head;

            while (arg)
            {
                bool to_bool = param &&
                    type_is_bool(&param->type) &&
                    !(type_is_bool(&arg->expression->object.type) ||
                        type_is_essential_bool(&arg->expression->object.type));

                if (param &&
                    type_is_vm(&param->type) &&
                    !type_is_pointer(&arg->expression->object.type) &&
                    !expression_is_null_pointer_constant(arg->expression))
                {
                    print_cast_array_to_vm(ctx, oss, &param->type);
                }

                if (to_bool)
                {
                    expression_to_bool_value(ctx, oss, arg->expression);
                }
                else if (param)
                {
                    codegen_emit_converted_expression(ctx, oss, &param->type, arg->expression);
                }
                else
                {
                    codegen_visit_expression(ctx, oss, arg->expression);
                }

                if (param)
                    param = param->next;

                if (arg->next)
                    ss_fprintf(oss, ", ");
                arg = arg->next;
            }
            ss_fprintf(oss, ")");
        }
        break;

        case EXPR_UNARY_ADDRESSOF:
        {
            //bool address_of_argument = ctx->address_of_argument;
            assert(p_expression->right != NULL);

            if (type_is_array(&p_expression->right->object.type) &&
            type_is_vm(&p_expression->right->object.type)) //lint 33 33 assert line 3923
            {
                /*
                    A VLA object (e.g. `int a[n]`) is already lowered to a
                    plain pointer holding its base address, so `&a` is just
                    that pointer value -- not the address of the pointer
                    variable -- cast to the pointer-to-array type expected
                    here. The same holds for every other VM array-typed
                    operand: a sub-array `a[1]` / `p[1]` is emitted as
                    `&A[offset]` (see EXPR_POSTFIX_ARRAY) and `*p` on
                    `int (*p)[]` decays, so all of them already denote the
                    element pointer and only need the cast.
                */
                ss_fprintf(oss, "(");
                d_print_type(ctx, oss, &p_expression->object.type, NULL, false, false);
                ss_fprintf(oss, ")");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3923
                break;
            }

            ss_fprintf(oss, "&");
            ctx->address_of_argument = true;
            ctx->atomic_lvalue = true;
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 3923
            ctx->address_of_argument = false;
        }
        break;

        case EXPR_POSTFIX_FUNCTION_LITERAL:
        {
            assert(p_expression->type_name != NULL);

            char new_name[200] = { 0 };

            struct osstream function_literal_nameless = { 0 };
            d_print_type(ctx, &function_literal_nameless, &p_expression->object.type, NULL, false, false);

            assert(p_expression->compound_statement != NULL);

            /* the body is another function: a try, a break target or a catch of the enclosing function are not visible */
            struct try_statement* p_saved_try_statement = ctx->p_current_try_statement;
            struct break_reference saved_break_reference = ctx->break_reference;
            struct break_reference no_break_reference = { 0 };
            ctx->p_current_try_statement = NULL;
            ctx->break_reference = no_break_reference;
            const struct declarator* p_current_function_opt = ctx->p_current_function_opt;
            ctx->p_current_function_opt = p_expression->type_name->abstract_declarator; //lint 33 assert line 3956
            /* __func__ of the literal is not the __func__ of the enclosing function */
            char saved_func_variable_name[sizeof ctx->func_variable_name] = { 0 };
            snprintf(saved_func_variable_name, sizeof saved_func_variable_name, "%s", ctx->func_variable_name);
            ctx->func_variable_name[0] = '\0';
            const int current_indentation = ctx->indentation;
            ctx->indentation = 0;
            struct osstream function_literal_body = { 0 };
            codegen_visit_compound_statement(ctx, &function_literal_body, p_expression->compound_statement, NULL, NULL); //lint 35 assert line 3965
            ctx->p_current_function_opt = p_current_function_opt;
            snprintf(ctx->func_variable_name, sizeof ctx->func_variable_name, "%s", saved_func_variable_name);
            ctx->indentation = current_indentation;
            ctx->p_current_try_statement = p_saved_try_statement;
            ctx->break_reference = saved_break_reference;

            struct osstream function_literal = { 0 };
            ss_fprintf(&function_literal, "%s%s", empty_if_null(function_literal_nameless.c_str), empty_if_null(function_literal_body.c_str));

            assert(function_literal_nameless.c_str);

            if (function_literal.c_str == NULL)
            {
                ss_close(&function_literal_nameless);
                ss_close(&function_literal_body);
                ss_close(&function_literal);
                throw;
            }

            struct map_entry* l = hashmap_find(&ctx->instantiated_function_literals, function_literal.c_str);
            if (l != NULL)
            {
                snprintf(new_name, sizeof(new_name), "%s", l->data.p_text);
            }
            else
            {
                generate_file_scope_new_name(ctx, LITERAL_FUNCTION_BASE_NAME, _Countof(new_name), new_name);
                struct hash_item_set i = { 0 };
                i.text = strdup(new_name);
                hashmap_set(&ctx->instantiated_function_literals, function_literal.c_str, &i);
                hash_item_set_destroy(&i);
                struct osstream lambda_sig = { 0 };
                d_print_type(ctx, &lambda_sig, &p_expression->object.type, new_name, false, false);

                ss_fprintf(&ctx->add_this_before_external_decl, "static %s;\n", empty_if_null(lambda_sig.c_str));

                ss_fprintf(&ctx->add_this_after_external_decl, "\n");
                emit_line_directive(ctx, &ctx->add_this_after_external_decl, p_expression->first_token);
                ss_fprintf(&ctx->add_this_after_external_decl, "static %s\n%s", empty_if_null(lambda_sig.c_str), empty_if_null(function_literal_body.c_str));
                ss_close(&lambda_sig);
            }

            ss_fprintf(oss, "%s", new_name);
            ss_close(&function_literal_nameless);
            ss_close(&function_literal);
            ss_close(&function_literal_body);
        }
        break;

        case EXPR_POSTFIX_COMPOUND_LITERAL:
        {
            char name[100] = { 0 };

            const bool is_static = (p_expression->p_storage_class_specifiers != NULL);

            if (is_static || !ctx->is_local)
            {
                generate_file_scope_new_name(ctx, COMPOUND_LITERAL_BASE_NAME, sizeof(name), name);

                struct osstream local = { 0 };
                ss_fprintf(&local, "static ");
                d_print_type(ctx, &local, &p_expression->object.type, name, false, false);
                bool first = true;
                ss_fprintf(&local, " = {");
                const bool saved_define_nullptr = ctx->define_nullptr;
                ctx->define_nullptr = false; /* NULL is a variable, not a constant */
                object_print_initialization_list(ctx, &local, &p_expression->object, &first, true);
                ctx->define_nullptr = saved_define_nullptr;
                ss_fprintf(&local, "};\n");
                ss_fprintf(&ctx->add_this_before_external_decl, "%s", empty_if_null(local.c_str));
                ss_close(&local);
                ss_fprintf(oss, "%s", name);
            }
            else
            {
                generate_name(ctx, CAKE_PREFIX_LOCAL, sizeof name, name);

                /* block-scope compound literal — automatic storage duration */
                struct osstream local = { 0 };
                ss_swap(&ctx->block_scope_declarators, &local);
                print_identation_core(&local, ctx->indentation);
                d_print_type(ctx, &local, &p_expression->object.type, name, false, false);
                ss_fprintf(&local, ";\n", name);
                ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(local.c_str));

                ss_clear(&local);

                const struct token* p_old_init_token = ctx->p_init_token;
                ctx->p_init_token = p_expression->first_token;

                if (is_all_zero(&p_expression->object))
                {
                    emmit_clear_declarator(ctx, &local, name, &p_expression->object.type);
                }
                else
                {
                    assign_each_member_from_initialization(ctx, &local, &p_expression->object, name, true, true);
                }
                ctx->p_init_token = p_old_init_token;
                assert(local.c_str);
                ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(local.c_str));
                ss_close(&local);
                ss_fprintf(oss, "%s", name);
            }
        }
        break;

        case EXPR_UNARY_SIZEOF_EXPRESSION:
            if (p_expression->right != NULL &&
            type_is_vm(&p_expression->right->object.type))
            {
                if (type_is_vla(&p_expression->right->object.type) &&
                    expression_has_side_effects(p_expression->right))
                {
                    /* 6.5.3.4p2: a VLA operand is evaluated, sizeof(*p++) advances p */
                    ss_fprintf(oss, "((void)(");
                    codegen_visit_expression(ctx, oss, p_expression->right);
                    ss_fprintf(oss, "), ");
                    vm_emit_sizeof_expr(ctx, oss, &p_expression->right->object.type);
                    ss_fprintf(oss, ")");
                }
                else
                {
                    vm_emit_sizeof_expr(ctx, oss, &p_expression->right->object.type);
                }
            }
            else
            {
                object_print_value(&ctx->options.platform, oss, &p_expression->object);
            }
            break;

        case EXPR_UNARY_SIZEOF_TYPE:
            if (p_expression->type_name != NULL &&
            type_is_vm(&p_expression->type_name->type))
            {
                /*
                    no snapshot: a type-name's dimensions are evaluated
                    right here, every time (see vm_emit_dim)
                */
                ss_fprintf(oss, "(");
                vm_emit_sizeof_expr(ctx, oss, &p_expression->type_name->type);
                ss_fprintf(oss, ")");
            }
            else
            {
                object_print_value(&ctx->options.platform, oss, &p_expression->object);
            }
            break;

        case EXPR_UNARY_ALIGNOF_EXPRESSION:
        case EXPR_UNARY_ALIGNOF_TYPE:
            object_print_value(&ctx->options.platform, oss, &p_expression->object);
            break;

        case EXPR_UNARY_COUNTOF:
            if (p_expression->right != NULL &&
            type_is_vm(&p_expression->right->object.type))
            {
                vm_emit_countof_expr(ctx, oss, &p_expression->right->object.type);
            }
            else if (p_expression->type_name != NULL &&
            type_is_vm(&p_expression->type_name->type))
            {
                vm_emit_countof_expr(ctx, oss, &p_expression->type_name->type);
            }
            else
            {
                object_print_value(&ctx->options.platform, oss, &p_expression->object);
            }
            break;

        case EXPR_UNARY_INCREMENT:
            assert(p_expression->right != NULL);
            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->right, "+", NULL, false, true)) //lint 35 assert line 4128
            {
            }
            else if (p_expression->right->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 assert line 4128
            {
                struct type int_type = type_make_int_bool_like();
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->right->object.type, "+", &int_type, false, helper_name); //lint 33 assert line 4128
                type_destroy(&int_type);
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4128
                ss_fprintf(oss, ", 1)");
            }
            else if (codegen_is_vm_pointer(&p_expression->right->object.type)) //lint 33 assert line 4128
            {
                codegen_vm_ptr_prefix_step(ctx, oss, p_expression->right, "+"); //lint 35 assert line 4128
            }
            else if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->right->object.type)) //lint 33 assert line 4128
            {
                codegen_emit_converted_compound_assignment(ctx, oss, p_expression->right, "+", NULL, &p_expression->object.type, NULL); //lint 35 assert line 4128
            }
            else
            {
                ss_fprintf(oss, "++");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4128
            }
            break;

        case EXPR_UNARY_DECREMENT:
            assert(p_expression->right != NULL);
            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->right, "-", NULL, false, true)) //lint 35 assert line 4159
            {
            }
            else if (p_expression->right->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 assert line 4159
            {
                struct type int_type = type_make_int_bool_like();
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->right->object.type, "-", &int_type, false, helper_name); //lint 33 assert line 4159
                type_destroy(&int_type);
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4159
                ss_fprintf(oss, ", 1)");
            }
            else if (codegen_is_vm_pointer(&p_expression->right->object.type)) //lint 33 assert line 4159
            {
                codegen_vm_ptr_prefix_step(ctx, oss, p_expression->right, "-"); //lint 35 assert line 4159
            }
            else if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->right->object.type)) //lint 33 assert line 4159
            {
                codegen_emit_converted_compound_assignment(ctx, oss, p_expression->right, "-", NULL, &p_expression->object.type, NULL); //lint 35 assert line 4159
            }
            else
            {
                ss_fprintf(oss, "--");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4159
            }
            break;

        case EXPR_UNARY_NOT:
            assert(p_expression->right != NULL);
            ss_fprintf(oss, "!");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4190
            break;

        case EXPR_UNARY_BITNOT:
            assert(p_expression->right != NULL);
            ss_fprintf(oss, "~");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4196
            break;

        case EXPR_UNARY_NEG:

            assert(p_expression->right != NULL);
            codegen_emit_unary_sign(ctx, oss, '-', p_expression->right); //lint 35
            break;
        case EXPR_UNARY_PLUS:

            assert(p_expression->right != NULL);
            codegen_emit_unary_sign(ctx, oss, '+', p_expression->right); //lint 35
            break;

        case EXPR_UNARY_CONTENT:
            assert(p_expression->right != NULL);
            ss_fprintf(oss, "*");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4215
            break;

        case EXPR_UNARY_ASSERT:
            break;

        case EXPR_ADDITIVE_MINUS:
            if (p_expression->left == NULL || p_expression->right == NULL)
            {
                assert(false);
                throw;
            }
            if (codegen_is_vm_pointer_operand(&p_expression->left->object.type) &&
            !codegen_is_pointer_operand(&p_expression->right->object.type))
            {
                /* pointer - integer */
                codegen_vm_ptr_advance(ctx, oss, p_expression->left, "-", p_expression->right);
            }
            else if (codegen_is_vm_pointer_operand(&p_expression->left->object.type) ||
            codegen_is_vm_pointer_operand(&p_expression->right->object.type))
            {
                /*
                    pointer - pointer (at least one VLA pointee, the other
                    one compatible): byte distance divided by the
                    (runtime-known) pointee size.
                */
                const struct expression* p_vm_side =
                    codegen_is_vm_pointer_operand(&p_expression->left->object.type) ? p_expression->left : p_expression->right;
                ss_fprintf(oss, "(((char*)");
                codegen_visit_expression(ctx, oss, p_expression->left);
                ss_fprintf(oss, " - (char*)");
                codegen_visit_expression(ctx, oss, p_expression->right);
                ss_fprintf(oss, ") / ");
                struct type left_pointer = type_lvalue_conversion(&p_vm_side->object.type, &ctx->options.platform);
                struct type pointee = type_remove_pointer(&left_pointer);
                vm_emit_sizeof_expr(ctx, oss, &pointee);
                type_destroy(&pointee);
                type_destroy(&left_pointer);
                ss_fprintf(oss, ")");
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left);
                ss_fprintf(oss, " - ");
                codegen_visit_expression(ctx, oss, p_expression->right);
            }
            break;

        case EXPR_ADDITIVE_PLUS:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            if (codegen_is_vm_pointer_operand(&p_expression->left->object.type) &&
               !codegen_is_pointer_operand(&p_expression->right->object.type)) //lint 33 33 33 assert line 4258, 4259
            {
                codegen_vm_ptr_advance(ctx, oss, p_expression->left, "+", p_expression->right); //lint 35 assert line 4258
            }
            else if (codegen_is_vm_pointer_operand(&p_expression->right->object.type) &&
                 !codegen_is_pointer_operand(&p_expression->left->object.type)) //lint 33 assert line 4258, 4259
            {
                /* `1 + p` (commutative form). */
                codegen_vm_ptr_advance(ctx, oss, p_expression->right, "+", p_expression->left); //lint 35 assert line 4259
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4258
                ss_fprintf(oss, " + ");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4259
            }
            break;

        case EXPR_MULTIPLICATIVE_MULT:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4280
            ss_fprintf(oss, " * ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4281
            break;
        case EXPR_MULTIPLICATIVE_DIV:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4287
            ss_fprintf(oss, " / ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4288
            break;

        case EXPR_MULTIPLICATIVE_MOD:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4295
            ss_fprintf(oss, "%s", " % ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4296
            break;

        case EXPR_EXPRESSION:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            if (p_expression->left->expression_type != EXPR_UNARY_STATIC_ASSERTION ||
            codegen_expr_is_emitted_runtime_assert(ctx, p_expression->left)) //lint 35 33 assert line 4303
            {
                /*
                   a, b: there is a sequence point after a, so what b hoists
                   (the assignments of a compound literal that can read what a
                   wrote) runs after a. Then a becomes a statement before them.
                */
                struct osstream left = { 0 };
                struct osstream right = { 0 };
                struct osstream right_hoisted = { 0 };

                codegen_visit_expression(ctx, &left, p_expression->left); //lint 35 assert line 4303
                codegen_visit_expression_captured(ctx, &right, &right_hoisted, p_expression->right); //lint 35 assert line 4304

                if (right_hoisted.size == 0)
                {
                    ss_fprintf(oss, "%s, %s", empty_if_null(left.c_str), empty_if_null(right.c_str));
                }
                else
                {
                    print_identation_core(&ctx->add_this_before, ctx->indentation);
                    ss_fprintf(&ctx->add_this_before, "%s;\n", empty_if_null(left.c_str));
                    ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(right_hoisted.c_str));
                    ss_fprintf(oss, "%s", empty_if_null(right.c_str));
                }

                ss_close(&left);
                ss_close(&right);
                ss_close(&right_hoisted);
                break;
            }
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4304
            break;

        case EXPR_ASSIGNMENT_ASSIGN:

            if (p_expression->left == NULL || p_expression->right == NULL)
              throw;

            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->left, NULL, p_expression->right, false, true)) 
                break;

            if (p_expression->left->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) 
            {
                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->left->object.type, "store", NULL, false, helper_name); 
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->left); 
                ss_fprintf(oss, ", ");
                codegen_emit_converted_expression(ctx, oss, &p_expression->left->object.type, p_expression->right);
                ss_fprintf(oss, ")");
                break;
            }

            if (type_is_struct_or_union(&p_expression->left->object.type) &&
            object_has_all_members_constants(&p_expression->right->object) &&
            !expression_has_side_effects(p_expression->right) &&
            !(p_expression->right->expression_type == EXPR_PRIMARY_DECLARATOR &&
              p_expression->right->declarator != NULL &&
              !type_is_constexpr(&p_expression->right->declarator->object.type))) /* a non-constexpr object (static const s = {0}) is emitted and copied: issue 562 */ /* the text of the right operand is not emitted here: (g(), c) would lose g() */ 
            {
                /*
                    The destination is turned into text here and each
                    ".member"/"[i]" is appended to it below, so it has to be
                    parenthesized unless it can already take such a suffix -
                    otherwise `*p = c` emits "*p.m", which reparses as
                    "*(p.m)". See codegen_expr_takes_postfix_suffix().
                */
                struct osstream dest_prefix = { 0 };
                const bool needs_parenthesis =
                    !codegen_expr_takes_postfix_suffix(p_expression->left); 

                if (needs_parenthesis)
                    ss_fprintf(&dest_prefix, "(");

                codegen_visit_expression(ctx, &dest_prefix, p_expression->left); 

                if (needs_parenthesis)
                    ss_fprintf(&dest_prefix, ")");

                if (dest_prefix.c_str == NULL) throw;


                ss_fprintf(oss, "(");
                bool first = true;
                codegen_emit_member_assignments_from_constexpr(ctx, oss,
                                                               dest_prefix.c_str, &p_expression->left->object, &p_expression->right->object, &first); 
                ss_fprintf(oss, ")");

                ss_close(&dest_prefix);
                break;
            }

            codegen_visit_expression(ctx, oss, p_expression->left);
            ss_fprintf(oss, " %s ", get_op_by_expression_type(p_expression->expression_type));

            if (type_is_vm(&p_expression->left->object.type) &&
                           !type_is_pointer(&p_expression->right->object.type) &&
                           !expression_is_null_pointer_constant(p_expression->right)
            ) 
            {
                print_cast_array_to_vm(ctx, oss, &p_expression->left->object.type); 
            }

            codegen_emit_converted_expression(ctx, oss, &p_expression->left->object.type, p_expression->right); 

            break;

        case EXPR_ASSIGNMENT_PLUS_ASSIGN:
        case EXPR_ASSIGNMENT_MINUS_ASSIGN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            if (codegen_emit_bitfield_operation(ctx, oss, p_expression->left,
                p_expression->expression_type == EXPR_ASSIGNMENT_PLUS_ASSIGN ? "+" : "-",
                p_expression->right, false, true)) //lint 35 assert line 4387
                break;
            if (p_expression->left->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 33 assert line 4387
            {
                /* "*=" -> "*" */
                char op[4] = { 0 };
                snprintf(op, sizeof op, "%s", get_op_by_expression_type(p_expression->expression_type));
                op[strlen(op) - 1] = '\0';

                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->left->object.type, op, &p_expression->right->object.type, false, helper_name); //lint 33 assert line 4387, 4388
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4387
                ss_fprintf(oss, ", ");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4388
                ss_fprintf(oss, ")");
                break;
            }
            if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->left->object.type)) //lint 33 assert line 4387
            {
                const char* op = p_expression->expression_type == EXPR_ASSIGNMENT_PLUS_ASSIGN ? "+" : "-";
                codegen_emit_converted_compound_assignment(ctx, oss, p_expression->left, op, p_expression->right, &p_expression->object.type, NULL); //lint 35 assert line 4387
                break;
            }

            if (codegen_is_vm_pointer(&p_expression->left->object.type) &&
            !type_is_pointer(&p_expression->right->object.type)) //lint 33 33 assert line 4387, 4388
            {
                /*
                    `p += n` / `p -= n` on a pointer to a VM array must scale
                    by the (runtime-known) pointee size, same as p+n/p++.
                */
                const char* op = p_expression->expression_type == EXPR_ASSIGNMENT_PLUS_ASSIGN ? "+" : "-";
                codegen_vm_ptr_assign_step(ctx, oss, p_expression->left, op, p_expression->right); //lint 35
                break;
            }
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4387
            ss_fprintf(oss, " %s ", get_op_by_expression_type(p_expression->expression_type));
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4388
            break;

        case EXPR_ASSIGNMENT_MULTI_ASSIGN:
        case EXPR_ASSIGNMENT_DIV_ASSIGN:
        case EXPR_ASSIGNMENT_MOD_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN:
        case EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN:
        case EXPR_ASSIGNMENT_AND_ASSIGN:
        case EXPR_ASSIGNMENT_OR_ASSIGN:
        case EXPR_ASSIGNMENT_NOT_ASSIGN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            {
                /* "*=" -> "*" */
                char op[4] = { 0 };
                snprintf(op, sizeof op, "%s", get_op_by_expression_type(p_expression->expression_type));
                op[strlen(op) - 1] = '\0';
                if (codegen_emit_bitfield_operation(ctx, oss, p_expression->left, op, p_expression->right, false, true)) //lint 35 assert line 4445
                    break;
            }
            if (p_expression->left->object.type.type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) //lint 33 33 assert line 4445
            {
                /* "*=" -> "*" */
                char op[4] = { 0 };
                snprintf(op, sizeof op, "%s", get_op_by_expression_type(p_expression->expression_type));
                op[strlen(op) - 1] = '\0';

                char helper_name[100] = { 0 };
                codegen_atomic_helper(ctx, &p_expression->left->object.type, op, &p_expression->right->object.type, false, helper_name); //lint 33 assert line 4445, 4446
                ss_fprintf(oss, "%s(&", helper_name);
                ctx->atomic_lvalue = true;
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4445
                ss_fprintf(oss, ", ");
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4446
                ss_fprintf(oss, ")");
                break;
            }
            if (codegen_compound_assignment_needs_conversion(ctx, &p_expression->left->object.type)) //lint 33 assert line 4445
            {
                /* "*=" -> "*" */
                char op[4] = { 0 };
                snprintf(op, sizeof op, "%s", get_op_by_expression_type(p_expression->expression_type));
                op[strlen(op) - 1] = '\0';
                codegen_emit_converted_compound_assignment(ctx, oss, p_expression->left, op, p_expression->right, &p_expression->object.type, NULL); //lint 35 assert line 4445
            }
            else
            {
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4445
                ss_fprintf(oss, " %s ", get_op_by_expression_type(p_expression->expression_type));
                codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4446
            }
            break;

        case EXPR_CAST:
        {
            assert(p_expression->left != NULL);

            struct osstream local2 = { 0 };

            if (type_is_vm(&p_expression->object.type))
            {
                vm_emit_snapshot_decls(ctx, &ctx->add_this_before, &p_expression->object.type);
            }

            d_print_type(ctx, &local2, &p_expression->object.type, NULL, false, false);
            if (type_is_bool(&p_expression->object.type) ||
                codegen_bitint_conversion_needs_wrap(ctx, &p_expression->object.type))
            {
                /*
                  (bool)256 is 1 and (_BitInt(12))4096 is 0, the lowered cast alone gives the wrong value.
                  The _BitInt wrap already casts to the lowered type, bool needs the cast ('!= 0' is int).
                */
                if (type_is_bool(&p_expression->object.type))
                    ss_fprintf(oss, "(%s)", empty_if_null(local2.c_str));
                codegen_emit_converted_expression(ctx, oss, &p_expression->object.type, p_expression->left); //lint 35 assert line 4490
            }
            else
            {
                ss_fprintf(oss, "(%s)", empty_if_null(local2.c_str));
                codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4490
            }
            ss_close(&local2);
        }
        break;

        case EXPR_SHIFT_RIGHT:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4521
            ss_fprintf(oss, " >> ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4522
            break;

        case EXPR_SHIFT_LEFT:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4529
            ss_fprintf(oss, " << ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4530
            break;

        case EXPR_RELATIONAL_BIGGER_THAN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4537
            ss_fprintf(oss, " > ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4538
            break;

        case EXPR_RELATIONAL_LESS_THAN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);

            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4545
            ss_fprintf(oss, " < ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4546

            break;
        case EXPR_EQUALITY_EQUAL:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4554
            ss_fprintf(oss, " == ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4555
            break;

        case EXPR_EQUALITY_NOT_EQUAL:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4562
            ss_fprintf(oss, " != ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4563
            break;

        case EXPR_AND:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4570
            ss_fprintf(oss, " & ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4571
            break;

        case EXPR_EXCLUSIVE_OR:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4578
            ss_fprintf(oss, " ^ ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4579
            break;

        case EXPR_INCLUSIVE_OR:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4586
            ss_fprintf(oss, " | ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4587
            break;

        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4594
            ss_fprintf(oss, " <= ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4595
            break;

        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_visit_expression(ctx, oss, p_expression->left); //lint 35 assert line 4602
            ss_fprintf(oss, " >= ");
            codegen_visit_expression(ctx, oss, p_expression->right); //lint 35 assert line 4603
            break;

        case EXPR_LOGICAL_AND:
        case EXPR_LOGICAL_OR:
            assert(p_expression->left != NULL);
            assert(p_expression->right != NULL);
            codegen_emit_logical(ctx, oss, p_expression);
            break;

        case EXPR_UNARY_TRAITS:
        case EXPR_UNARY_IS_SAME:
        case EXPR_UNARY_DECLARATOR_ATTRIBUTE:
            break;

        case EXPR_CONDITIONAL:
            if (p_expression->condition_expr == NULL || p_expression->right == NULL)
            {
                assert(false);
                throw;
            }

            if (p_expression->left == NULL)
            {
                /* a ?: b -- the temporary has the type of the result, not of a */
                const bool cond_is_stmtexpr =
                    p_expression->condition_expr->expression_type == EXPR_PRIMARY_STATEMENT_EXPRESSION;
                const bool right_is_stmtexpr =
                    p_expression->right->expression_type == EXPR_PRIMARY_STATEMENT_EXPRESSION;

                struct osstream right_text = { 0 };
                struct osstream right_hoisted = { 0 };
                if (!right_is_stmtexpr)
                    codegen_visit_expression_captured(ctx, &right_text, &right_hoisted, p_expression->right);

                if (cond_is_stmtexpr || right_is_stmtexpr || right_hoisted.size > 0 ||
                    expression_has_side_effects(p_expression->condition_expr))
                {
                    struct osstream add_this_before = { 0 };

                    char name[100] = { 0 };
                    generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

                    struct type result_type = type_lvalue_conversion(&p_expression->object.type, &ctx->options.platform);
                    struct osstream decl = { 0 };
                    print_identation_core(&decl, ctx->indentation);
                    print_tmp_storage(ctx, &decl, &result_type);
                    d_print_type(ctx, &decl, &result_type, name, false, false);
                    ss_fprintf(&decl, ";\n");
                    ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(decl.c_str));
                    ss_close(&decl);
                    type_destroy(&result_type);

                    if (cond_is_stmtexpr)
                    {
                        assert(p_expression->condition_expr->compound_statement != NULL);
                        struct osstream stmtexpr_body = { 0 };
                        codegen_visit_compound_statement_2(name, ctx, &stmtexpr_body,
                                                           p_expression->condition_expr->compound_statement); //lint 35
                        ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(stmtexpr_body.c_str));
                        ss_close(&stmtexpr_body);
                    }
                    else
                    {
                        struct osstream cond_text = { 0 };
                        codegen_visit_expression(ctx, &cond_text, p_expression->condition_expr);
                        print_identation_core(&add_this_before, ctx->indentation);
                        ss_fprintf(&add_this_before, "%s = %s;\n", name, empty_if_null(cond_text.c_str));
                        ss_close(&cond_text);
                    }

                    print_identation_core(&add_this_before, ctx->indentation);
                    ss_fprintf(&add_this_before, "if (!%s)\n", name);

                    if (right_is_stmtexpr)
                    {
                        assert(p_expression->right->compound_statement != NULL);
                        struct osstream right_body = { 0 };
                        codegen_visit_compound_statement_2(name, ctx, &right_body, p_expression->right->compound_statement); //lint 35
                        ss_fprintf(&add_this_before, "%s", empty_if_null(right_body.c_str));
                        ss_close(&right_body);
                    }
                    else
                    {
                        print_identation_core(&add_this_before, ctx->indentation);
                        ss_fprintf(&add_this_before, "{\n");
                        ss_fprintf(&add_this_before, "%s", empty_if_null(right_hoisted.c_str));
                        print_identation_core(&add_this_before, ctx->indentation + 1);
                        ss_fprintf(&add_this_before, "%s = %s;\n", name, empty_if_null(right_text.c_str));
                        print_identation_core(&add_this_before, ctx->indentation);
                        ss_fprintf(&add_this_before, "}\n");
                    }

                    ss_fprintf(&ctx->add_this_before, "%s", empty_if_null(add_this_before.c_str));
                    ss_fprintf(oss, "%s", name);
                    ss_close(&add_this_before);
                }
                else
                {
                    /* No side effects: safe to repeat the condition */
                    codegen_visit_expression(ctx, oss, p_expression->condition_expr);
                    ss_fprintf(oss, " ? ");
                    codegen_visit_expression(ctx, oss, p_expression->condition_expr);
                    ss_fprintf(oss, " : %s", empty_if_null(right_text.c_str));
                }
                ss_close(&right_text);
                ss_close(&right_hoisted);
            }
            else
            {
                codegen_emit_conditional(ctx, oss, p_expression);
            }

            break;
        case EXPR_CHECKED:
            /*handled before*/
            break;
        }
    }
    catch
    {
        ctx->error = true;
    }
}

static void codegen_visit_declaration(struct codegen_ctx* ctx, struct osstream* oss, struct declaration* p_declaration);

static void codegen_visit_expression_statement(struct codegen_ctx* ctx, struct osstream* oss, struct expression_statement* p_expression_statement)
{

    ss_clear(&ctx->add_this_before);
    struct osstream local = { 0 };

    print_identation(ctx, &local);
    if (p_expression_statement->expression_opt)
    {
        struct expression* p_expr = p_expression_statement->expression_opt;

        if ((p_expr->expression_type == EXPR_POSTFIX_INCREMENT ||
            p_expr->expression_type == EXPR_POSTFIX_DECREMENT) &&
            p_expr->left != NULL &&
            codegen_is_vm_pointer(&p_expr->left->object.type))
        {
            /*
                The old-value temp that codegen_vm_ptr_postfix_step hoists is
                unused here (the statement discards the expression's value),
                so emit the equivalent prefix-style advance directly instead
                of leaving a dead "temp;" statement behind.
            */
            codegen_vm_ptr_prefix_step(ctx, &local, p_expr->left,
                                       p_expr->expression_type == EXPR_POSTFIX_INCREMENT ? "+" : "-");
        }
        else if (codegen_emit_bitfield_statement(ctx, &local, p_expr))
        {
            /* the stored value is not read back */
        }
        else if (p_expr->expression_type != EXPR_UNARY_STATIC_ASSERTION ||
            codegen_expr_is_emitted_runtime_assert(ctx, p_expr))
        {
            codegen_visit_expression(ctx, &local, p_expr);
        }
    }

    if (ctx->add_this_before.size > 0)
    {
        ss_fprintf(oss, "%s", empty_if_null(ctx->add_this_before.c_str));
        ss_clear(&ctx->add_this_before);
    }

    ss_fprintf(oss, "%s;\n", empty_if_null(local.c_str));
    ss_close(&local);
}

static void codegen_visit_jump_statement(struct codegen_ctx* ctx, struct osstream* oss, struct jump_statement* p_jump_statement)
{
    try
    {
        if (p_jump_statement->first_token->type == TK_KEYWORD_CAKE_THROW)
        {
            il_print_defer_list(ctx, oss, &p_jump_statement->defer_list, p_jump_statement->last_token);
            print_identation(ctx, oss);
            ss_fprintf(oss, "goto " CAKE_PREFIX_LABEL "%d; /* throw */\n", p_jump_statement->label_id);
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_RETURN)
        {
            /* a return can only appear inside a function */
            if (ctx->p_current_function_opt == NULL) throw;

            struct type return_type = get_function_return_type(&ctx->p_current_function_opt->object.type);

            //if the return does not have expression, or if it returns a constant
            //we know that is safe do execute defer before returning
            const bool constant_expression_or_void =
                p_jump_statement->expression_opt == NULL ||
                object_has_constant_value(&p_jump_statement->expression_opt->object) ||
                il_defer_count(&p_jump_statement->defer_list) == 0;

            if (constant_expression_or_void)
            {
                il_print_defer_list(ctx, oss, &p_jump_statement->defer_list, p_jump_statement->last_token);
                print_identation(ctx, oss);
                ss_fprintf(oss, "return");

                if (p_jump_statement->expression_opt)
                {
                    ss_fprintf(oss, " ");

                    codegen_emit_converted_expression(ctx, oss, &return_type, p_jump_statement->expression_opt);
                }
                ss_fprintf(oss, ";\n");
            }
            else
            {
                //Interleaved return like in
                //
                // int f() {
                //    int i = 1;
                //    defer { i = 0; }
                //    return i++;
                // }

                char name[100] = { 0 };
                generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

                {
                    struct osstream local = { 0 };
                    print_identation(ctx, &local);
                    print_tmp_storage(ctx, &local, &return_type);
                    d_print_type(ctx, &local, &return_type, name, false, false);
                    ss_fprintf(&local, ";\n", name);
                    ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(local.c_str));
                    ss_close(&local);
                }

                print_identation(ctx, oss);
                ss_fprintf(oss, "%s = ", name);
                if (p_jump_statement->expression_opt)
                {
                    if (type_is_vm(&return_type) &&
                        !type_is_pointer(&p_jump_statement->expression_opt->object.type) &&
                        !expression_is_null_pointer_constant(p_jump_statement->expression_opt))
                    {
                        print_cast_array_to_vm(ctx, oss, &return_type);
                    }

                    codegen_emit_converted_expression(ctx, oss, &return_type, p_jump_statement->expression_opt);
                }
                ss_fprintf(oss, ";\n");

                il_print_defer_list(ctx, oss, &p_jump_statement->defer_list, p_jump_statement->last_token);
                print_identation(ctx, oss);

                ss_fprintf(oss, "return %s;\n", name);
            }

            type_destroy(&return_type);
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_BREAK ||
            p_jump_statement->first_token->type == TK_KEYWORD_CONTINUE)
        {
            il_print_defer_list(ctx, oss, &p_jump_statement->defer_list, p_jump_statement->last_token);
            print_identation(ctx, oss);

            if (p_jump_statement->first_token->type == TK_KEYWORD_BREAK)
            {
                if (ctx->break_reference.p_selection_statement)
                {
                    ctx->break_reference.end_label_used = true;
                    ss_fprintf(oss, "goto " CAKE_PREFIX_LABEL "%d; /* break */\n\n", ctx->break_reference.p_selection_statement->label_id);
                }
                else
                {
                    ss_fprintf(oss, "break;\n");
                }
            }
            else
            {
                ss_fprintf(oss, "continue;\n");
            }
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_GOTO)
        {
            il_print_defer_list(ctx, oss, &p_jump_statement->defer_list, p_jump_statement->last_token);
            print_identation(ctx, oss);

            /* a goto always names its target label */
            if (p_jump_statement->label == NULL) throw;

            ss_fprintf(oss, "goto %s;\n", p_jump_statement->label->lexeme);
        }
        else
        {
            assert(false);
        }
    }
    catch
    {
        ctx->error = true;
    }
}

static void codegen_visit_label(struct codegen_ctx* ctx, struct osstream* oss, const struct label* p_label);

static void codegen_visit_labeled_statement(struct codegen_ctx* ctx, struct osstream* oss, struct labeled_statement* p_labeled_statement)
{
    assert(p_labeled_statement->label != NULL);

    emit_line_directive(ctx, oss, p_labeled_statement->label->p_first_token);
    codegen_visit_label(ctx, oss, p_labeled_statement->label);

    codegen_visit_statement(ctx, oss, p_labeled_statement->statement);
}

static void codegen_visit_statement(struct codegen_ctx* ctx, struct osstream* oss, struct statement* p_statement)
{
    if (p_statement->labeled_statement)
    {
        codegen_visit_labeled_statement(ctx, oss, p_statement->labeled_statement);
    }
    else if (p_statement->unlabeled_statement)
    {
        codegen_visit_unlabeled_statement(ctx, oss, p_statement->unlabeled_statement);
    }
}

static void codegen_visit_secondary_block(struct codegen_ctx* ctx, struct osstream* oss, struct secondary_block* p_secondary_block)
{
    if (p_secondary_block->statement &&
        p_secondary_block->statement->unlabeled_statement &&
        p_secondary_block->statement->unlabeled_statement->defer_statement)
    {
        /*
           When defer is the only statement of the secondary block
           if (1) defer a = 1;
        */
        if (p_secondary_block->statement->unlabeled_statement->defer_statement->unlabeled_statement != NULL)
        {
            codegen_visit_unlabeled_statement(ctx, oss, p_secondary_block->statement->unlabeled_statement->defer_statement->unlabeled_statement);
        }
    }
    else if (p_secondary_block->statement)
    {
        codegen_visit_statement(ctx, oss, p_secondary_block->statement);
    }
}

/* the body of a loop: a statement that is not a block gets braces, it can generate several statements */
static void codegen_visit_loop_body(struct codegen_ctx* ctx, struct osstream* oss, struct secondary_block* p_secondary_block)
{
    const bool compound =
        p_secondary_block->statement &&
        p_secondary_block->statement->unlabeled_statement &&
        p_secondary_block->statement->unlabeled_statement->primary_block &&
        p_secondary_block->statement->unlabeled_statement->primary_block->compound_statement;

    if (!compound)
    {
        print_identation(ctx, oss);
        ss_fprintf(oss, "{\n");
        ctx->indentation++;
    }

    emit_line_directive(ctx, oss, p_secondary_block->first_token);
    codegen_visit_secondary_block(ctx, oss, p_secondary_block);

    if (!compound)
    {
        ctx->indentation--;
        print_identation(ctx, oss);
        ss_fprintf(oss, "}\n");
    }
}

/*
  "if (!(cond)) break;" at the top of a loop that was rewritten as
  while (1) / for (;;): the code hoisted by the condition (or by the increment
  of a for) has to run at every iteration, not once before the loop.
*/
static void codegen_emit_loop_exit_test(struct codegen_ctx* ctx, struct osstream* oss, const struct osstream* hoisted, const struct osstream* cond)
{
    ss_fprintf(oss, "%s", empty_if_null(hoisted->c_str));
    print_identation(ctx, oss);
    ss_fprintf(oss, "if (!(%s))\n", empty_if_null(cond->c_str));
    ctx->indentation++;
    print_identation(ctx, oss);
    ss_fprintf(oss, "break;\n");
    ctx->indentation--;
}

static void codegen_visit_iteration_statement(struct codegen_ctx* ctx, struct osstream* oss, struct iteration_statement* p_iteration_statement)
{
    struct break_reference old = ctx->break_reference;
    ctx->break_reference.p_iteration_statement = p_iteration_statement;
    ctx->break_reference.p_selection_statement = NULL;

    /* snapshot ids visible before the `for` declaration block opens */
    int vm_snapshot_count = ctx->vm_snapshot_count;

    try
    {
        if (p_iteration_statement->secondary_block == NULL)
           throw;

        print_identation(ctx, oss);
        if (p_iteration_statement->first_token->type == TK_KEYWORD_WHILE)
        {
            struct osstream cond = { 0 };
            struct osstream hoisted = { 0 };
            if (p_iteration_statement->expression1)
            {
                ctx->parenthesis_not_needed = true;
                codegen_visit_expression_captured(ctx, &cond, &hoisted, p_iteration_statement->expression1);
            }

            if (hoisted.size == 0)
            {
                ss_fprintf(oss, "while (%s)\n", empty_if_null(cond.c_str)); //one statement per line
                codegen_visit_loop_body(ctx, oss, p_iteration_statement->secondary_block);
            }
            else
            {
                ss_fprintf(oss, "while (1)\n");
                print_identation(ctx, oss);
                ss_fprintf(oss, "{\n");
                ctx->indentation++;
                codegen_emit_loop_exit_test(ctx, oss, &hoisted, &cond);
                codegen_visit_secondary_block(ctx, oss, p_iteration_statement->secondary_block);
                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
            }
            ss_close(&cond);
            ss_close(&hoisted);
        }
        else if (p_iteration_statement->first_token->type == TK_KEYWORD_DO)
        {
            assert(p_iteration_statement->expression1);

            struct osstream cond = { 0 };
            struct osstream hoisted = { 0 };
            ctx->parenthesis_not_needed = true;
            codegen_visit_expression_captured(ctx, &cond, &hoisted, p_iteration_statement->expression1); //lint 35

            if (hoisted.size == 0)
            {
                ss_fprintf(oss, "do\n");

                codegen_visit_loop_body(ctx, oss, p_iteration_statement->secondary_block);

                emit_line_directive(ctx, oss, p_iteration_statement->expression1->first_token); //lint 33
                print_identation(ctx, oss);
                ss_fprintf(oss, "while (%s);\n", empty_if_null(cond.c_str));
            }
            else
            {
                /*
                  do body while (cond) where cond hoists code: the test runs
                  at the top of every iteration but the first; continue goes
                  to the test as well.
                */
                char flag[100] = { 0 };
                generate_name(ctx, CAKE_PREFIX_FLAG, sizeof flag, flag);
                print_identation_core(&ctx->block_scope_declarators, ctx->indentation);
                ss_fprintf(&ctx->block_scope_declarators, "int %s;\n", flag);

                ss_fprintf(oss, "%s = 0;\n", flag);
                print_identation(ctx, oss);
                ss_fprintf(oss, "while (1)\n");
                print_identation(ctx, oss);
                ss_fprintf(oss, "{\n");
                ctx->indentation++;
                print_identation(ctx, oss);
                ss_fprintf(oss, "if (%s)\n", flag);
                print_identation(ctx, oss);
                ss_fprintf(oss, "{\n");
                ctx->indentation++;
                codegen_emit_loop_exit_test(ctx, oss, &hoisted, &cond);
                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
                print_identation(ctx, oss);
                ss_fprintf(oss, "%s = 1;\n", flag);
                codegen_visit_secondary_block(ctx, oss, p_iteration_statement->secondary_block);
                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
            }
            ss_close(&cond);
            ss_close(&hoisted);
        }
        else if (p_iteration_statement->first_token->type == TK_KEYWORD_FOR)
        {
            struct osstream init = { 0 };

            if (p_iteration_statement->declaration)
            {
                ss_fprintf(oss, "{\n");
                ctx->indentation++;

                struct osstream block_scope_declarators = { 0 };
                ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);
                vm_snapshot_count = ctx->vm_snapshot_count;

                struct osstream local = { 0 };
                emit_line_directive(ctx, &local, p_iteration_statement->declaration->first_token);
                codegen_visit_declaration(ctx, &local, p_iteration_statement->declaration);

                codegen_print_block_scope_declarators(ctx, oss, ctx->indentation);

                if (local.c_str)
                    ss_fprintf(oss, "%s", local.c_str);

                ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);

                emit_line_directive(ctx, oss, p_iteration_statement->first_token);
                ss_close(&block_scope_declarators);
                ss_close(&local);
            }
            else
            {
                emit_line_directive(ctx, oss, p_iteration_statement->first_token);
                if (p_iteration_statement->expression0)
                {
                    /*
                       for (k = f((int[]){ 1, 2 }); ...) body;
                       what the init hoists runs once, before the for. It is
                       written here: a body that is an expression statement
                       starts by dropping what is pending.
                    */
                    struct osstream init_hoisted = { 0 };
                    codegen_visit_expression_captured(ctx, &init, &init_hoisted, p_iteration_statement->expression0);
                    if (init_hoisted.c_str != NULL)
                    {
                        /* the leading indentation of this statement is already printed */
                        const char* p_text = init_hoisted.c_str;
                        while (*p_text == ' ')
                            p_text++;
                        ss_fprintf(oss, "%s", p_text);
                        print_identation(ctx, oss);
                    }
                    ss_close(&init_hoisted);
                }
            }

            /* the condition and the increment run at every iteration */
            struct osstream cond = { 0 };
            struct osstream cond_hoisted = { 0 };
            struct osstream incr = { 0 };
            struct osstream incr_hoisted = { 0 };
            if (p_iteration_statement->expression1)
            {
                ctx->parenthesis_not_needed = true;
                codegen_visit_expression_captured(ctx, &cond, &cond_hoisted, p_iteration_statement->expression1);
            }
            if (p_iteration_statement->expression2)
                codegen_visit_expression_captured(ctx, &incr, &incr_hoisted, p_iteration_statement->expression2);

            const bool use_flag = incr_hoisted.size > 0;
            const bool rewrite = cond_hoisted.size > 0 || use_flag;

            char flag[100] = { 0 };
            if (use_flag)
            {
                generate_name(ctx, CAKE_PREFIX_FLAG, sizeof flag, flag);
                print_identation_core(&ctx->block_scope_declarators, ctx->indentation);
                ss_fprintf(&ctx->block_scope_declarators, "int %s;\n", flag);

                /* the leading indentation of a for without declaration is already printed */
                if (p_iteration_statement->declaration)
                    print_identation(ctx, oss);
                ss_fprintf(oss, "%s = 0;\n", flag);
                print_identation(ctx, oss);
            }
            else if (p_iteration_statement->declaration)
            {
                print_identation(ctx, oss);
            }

            ss_fprintf(oss, "for (%s; ", empty_if_null(init.c_str));

            if (!rewrite)
            {
                ss_fprintf(oss, "%s; %s)\n", empty_if_null(cond.c_str), empty_if_null(incr.c_str));
                codegen_visit_loop_body(ctx, oss, p_iteration_statement->secondary_block);
            }
            else
            {
                ss_fprintf(oss, "; %s)\n", use_flag ? "" : empty_if_null(incr.c_str));
                print_identation(ctx, oss);
                ss_fprintf(oss, "{\n");
                ctx->indentation++;

                if (use_flag)
                {
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "if (%s)\n", flag);
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "{\n");
                    ss_fprintf(oss, "%s", empty_if_null(incr_hoisted.c_str));
                    print_identation_core(oss, ctx->indentation + 1);
                    ss_fprintf(oss, "%s;\n", empty_if_null(incr.c_str));
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "}\n");
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "%s = 1;\n", flag);
                }

                if (p_iteration_statement->expression1)
                    codegen_emit_loop_exit_test(ctx, oss, &cond_hoisted, &cond);

                emit_line_directive(ctx, oss, p_iteration_statement->secondary_block->first_token);
                codegen_visit_secondary_block(ctx, oss, p_iteration_statement->secondary_block);

                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
            }

            ss_close(&init);
            ss_close(&cond);
            ss_close(&cond_hoisted);
            ss_close(&incr);
            ss_close(&incr_hoisted);

            if (p_iteration_statement->declaration)
            {
                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
                ctx->vm_snapshot_count = vm_snapshot_count;
            }
        }
    }
    catch
    {
        ctx->error = true;
    }
    //restore
    ctx->break_reference = old;
}

static void codegen_visit_simple_declaration(struct codegen_ctx* ctx, struct osstream* oss, struct simple_declaration* p_simple_declaration)
{
    if (p_simple_declaration->p_declaration_specifiers != NULL)
    {
        enum storage_class_specifier_flags storage_class_specifier_flags =
            p_simple_declaration->p_declaration_specifiers->storage_class_specifier_flags;

        codegen_visit_init_declarator_list(ctx, oss, &p_simple_declaration->init_declarator_list, FUNCTION_SPECIFIER_NONE, storage_class_specifier_flags);
    }
}

static void codegen_visit_init_statement(struct codegen_ctx* ctx, struct osstream* oss, struct init_statement* p_init_statement)
{
    if (p_init_statement->p_expression_statement)
        codegen_visit_expression_statement(ctx, oss, p_init_statement->p_expression_statement);
    if (p_init_statement->p_simple_declaration)
        codegen_visit_simple_declaration(ctx, oss, p_init_statement->p_simple_declaration);
}

static bool is_compound_statement(const struct secondary_block* p_secondary_block)
{
    assert(p_secondary_block->statement != NULL);

    if (p_secondary_block->statement->unlabeled_statement &&
        p_secondary_block->statement->unlabeled_statement->primary_block &&
        p_secondary_block->statement->unlabeled_statement->primary_block->compound_statement)
    {
        return true;
    }

    return false;
}

static void codegen_visit_selection_statement(struct codegen_ctx* ctx, struct osstream* oss, struct selection_statement* p_selection_statement)
{
    struct osstream ss = { 0 };
    struct osstream controlling_expression = { 0 };
    try
    {
        assert(p_selection_statement->condition != NULL);

        const bool is_switch = p_selection_statement->first_token->type == TK_KEYWORD_SWITCH;

        /*
        * C2Y 6.8.5.1 selection-header (N3580):
        *
        *   expression
        *   declaration expression
        *   declaration-condition
        *
        * The prologue below is shared by if and switch. Each declaration gets its
        * own block so the declared object is visible in the secondary block (and in
        * the else) but not after the statement.
        */
        int opened_blocks = 0;

        /* snapshot ids visible before any of those blocks opens */
        const int vm_snapshot_count = ctx->vm_snapshot_count;

        if (p_selection_statement->p_init_statement)
        {
            print_identation(ctx, oss);
            ss_fprintf(oss, "{\n");
            ctx->indentation++;
            opened_blocks++;

            struct osstream block_scope_declarators = { 0 };
            ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);

            struct osstream local2 = { 0 };

            codegen_visit_init_statement(ctx, &local2, p_selection_statement->p_init_statement);

            codegen_print_block_scope_declarators(ctx, oss, ctx->indentation);

            if (local2.c_str)
            {
                ss_fprintf(oss, "%s", local2.c_str);
            }
            ss_close(&local2);

            ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);
            ss_close(&block_scope_declarators);
        }

        if (p_selection_statement->condition->p_init_declarator) //lint 33 assert line 5165
        {
            /*
            * declaration-condition  T D = X  is treated as  T D = X; D
            */
            struct init_declarator* p_init_declarator = p_selection_statement->condition->p_init_declarator; //lint 33 assert line 5165

            print_identation(ctx, oss);
            ss_fprintf(oss, "{\n");
            ctx->indentation++;
            opened_blocks++;

            struct osstream block_scope_declarators = { 0 };
            ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);

            struct osstream local2 = { 0 };

            assert(p_init_declarator->p_declarator->declaration_specifiers);
            enum storage_class_specifier_flags storage_class_specifier_flags =
                p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags; //lint 33 assert line 5232

            codegen_visit_init_declarator(ctx, &local2, p_init_declarator, FUNCTION_SPECIFIER_NONE, storage_class_specifier_flags);

            codegen_print_block_scope_declarators(ctx, oss, ctx->indentation);

            if (local2.c_str)
            {
                ss_fprintf(oss, "%s", local2.c_str);
            }
            ss_close(&local2);

            ss_swap(&block_scope_declarators, &ctx->block_scope_declarators);
            ss_close(&block_scope_declarators);

            emit_line_directive(ctx, oss, p_selection_statement->condition->first_token); //lint 33 assert line 5165

            if (declarator_is_folded_away(p_init_declarator->p_declarator))
            {
                /*
                * codegen_visit_init_declarator does not emit scalar constexpr locals
                * (uses are folded), so the implicit controlling expression D is
                * folded here too.
                */
                char str[50] = { 0 };
                object_to_str(&p_init_declarator->p_declarator->object, sizeof str, str);
                ss_fprintf(&controlling_expression, "%s", str);
            }
            else
            {
                const char* name = p_init_declarator->p_declarator->name_opt ?
                    p_init_declarator->p_declarator->name_opt->lexeme : "";
                ss_fprintf(&controlling_expression, "%s", name);
            }
        }
        else if (p_selection_statement->condition->expression) //lint 33 assert line 5165
        {
            emit_line_directive(ctx, oss, p_selection_statement->condition->expression->first_token); //lint 33 assert line 5165
            ctx->parenthesis_not_needed = true;
            codegen_visit_expression(ctx, &controlling_expression, p_selection_statement->condition->expression); //lint 33 assert line 5165

            /*
               Statements the condition hoisted (VM dimension snapshots for
               `sizeof(int[n])`, the old-value temp of a VM `p++`, the
               EXPR_CHECKED temp, ...) go to ctx->add_this_before and are
               normally flushed by the enclosing block item. They must be
               written out HERE, ahead of the `if`/`switch` header: the
               secondary block's own block items start by clearing
               ctx->add_this_before, which would silently drop them.
            */
            if (ctx->add_this_before.size > 0)
            {
                ss_fprintf(oss, "%s", empty_if_null(ctx->add_this_before.c_str));
                ss_clear(&ctx->add_this_before);
            }
        }
        else
        {
            throw;
        }

        if (is_switch)
        {
            print_identation(ctx, oss);
            struct break_reference old = ctx->break_reference;
            ctx->break_reference.p_iteration_statement = NULL;
            ctx->break_reference.p_selection_statement = p_selection_statement;
            ctx->break_reference.end_label_used = false;

            ss_fprintf(&ss, "/*switch*/\n");
            print_identation(ctx, &ss);
            ss_fprintf(&ss, "{\n");
            ctx->indentation++;

            char name[100] = { 0 };
            generate_name(ctx, CAKE_PREFIX_TMP, sizeof name, name);

            emit_line_directive(ctx, &ss, p_selection_statement->condition->first_token); //lint 33 assert line 5165
            print_identation(ctx, &ss);

            struct type* controlling_type =
                p_selection_statement->condition->p_init_declarator ?
                &p_selection_statement->condition->p_init_declarator->p_declarator->object.type :
                &p_selection_statement->condition->expression->object.type; //lint 33 33 33 assert line 5165

            print_tmp_storage(ctx, &ss, controlling_type);
            d_print_type(ctx, &ss, controlling_type, name, false, false);

            ss_fprintf(&ss, " = ");
            ss_fprintf(&ss, "%s", controlling_expression.c_str ? controlling_expression.c_str : "");
            ss_fprintf(&ss, ";\n");

            struct label* p_label = p_selection_statement->label_list.head;
            struct label* p_label_default = NULL;
            while (p_label)
            {
                if (p_label->p_first_token->type == TK_KEYWORD_DEFAULT)
                {
                    p_label_default = p_label;
                }
                else
                {
                    if (p_label->constant_expression == NULL)
                        throw;

                    emit_line_directive(ctx, &ss, p_selection_statement->condition->first_token); //lint 33 assert line 5165
                    print_identation(ctx, &ss);
                    if (p_label->constant_expression_end == NULL)
                    {
                        char str[50] = { 0 };
                        object_to_str(&p_label->constant_expression->object, 50, str);
                        ss_fprintf(&ss, "if (%s == %s) goto " CAKE_PREFIX_LABEL "%d; /*case %s*/\n", name, str, p_label->label_id, str);

                    }
                    else
                    {
                        char str_begin[50] = { 0 };
                        object_to_str(&p_label->constant_expression->object, 50, str_begin);
                        char str_end[50] = { 0 };
                        object_to_str(&p_label->constant_expression_end->object, 50, str_end);
                        ss_fprintf(&ss, "if (%s >= %s && %s <= %s) goto " CAKE_PREFIX_LABEL "%d; /*case %s ... %s*/\n", name, str_begin, name, str_end, p_label->label_id, str_begin, str_end);
                    }
                }

                p_label = p_label->next;
            }

            emit_line_directive(ctx, &ss, p_selection_statement->condition->first_token); //lint 33 assert line 5165
            print_identation(ctx, &ss);

            if (p_label_default)
            {
                ss_fprintf(&ss, "goto " CAKE_PREFIX_LABEL"%d; /* default */\n", p_label_default->label_id);
            }
            else
            {
                ss_fprintf(&ss, "goto " CAKE_PREFIX_LABEL"%d;\n", p_selection_statement->label_id);
            }

            ss_fprintf(&ss, "\n");

            if (p_selection_statement->secondary_block != NULL)
            {
                codegen_visit_secondary_block(ctx, &ss, p_selection_statement->secondary_block);
            }

            if (p_label_default == NULL || ctx->break_reference.end_label_used)
            {
                print_identation(ctx, &ss);
                ss_fprintf(&ss, CAKE_PREFIX_LABEL "%d:;\n", p_selection_statement->label_id);
            }

            ctx->indentation--;
            print_identation(ctx, &ss);
            ss_fprintf(&ss, "}\n");

            ss_fprintf(oss, "%s", empty_if_null(ss.c_str));

            //restore
            ctx->break_reference = old;
        }
        else
        {
            print_identation(ctx, oss);
            ss_fprintf(oss, "if (");
            ss_fprintf(oss, "%s", controlling_expression.c_str ? controlling_expression.c_str : "");
            ss_fprintf(oss, ")\n");

            if (p_selection_statement->secondary_block == NULL)
                throw;

            if (is_compound_statement(p_selection_statement->secondary_block))
            {
                codegen_visit_secondary_block(ctx, oss, p_selection_statement->secondary_block);
            }
            else
            {
                print_identation(ctx, oss);
                ss_fprintf(oss, "{\n");
                ctx->indentation++;
                codegen_visit_secondary_block(ctx, oss, p_selection_statement->secondary_block);
                ctx->indentation--;
                print_identation(ctx, oss);
                ss_fprintf(oss, "}\n");
            }

            if (p_selection_statement->else_secondary_block_opt)
            {
                print_identation(ctx, oss);
                ss_fprintf(oss, "else\n");

                if (is_compound_statement(p_selection_statement->else_secondary_block_opt))
                {
                    codegen_visit_secondary_block(ctx, oss, p_selection_statement->else_secondary_block_opt);
                }
                else
                {
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "{\n");
                    ctx->indentation++;
                    codegen_visit_secondary_block(ctx, oss, p_selection_statement->else_secondary_block_opt);
                    ctx->indentation--;
                    print_identation(ctx, oss);
                    ss_fprintf(oss, "}\n");
                }
            }
        }

        while (opened_blocks > 0)
        {
            ctx->indentation--;
            print_identation(ctx, oss);
            ss_fprintf(oss, "}\n");
            opened_blocks--;
        }
        ctx->vm_snapshot_count = vm_snapshot_count;
    }
    catch
    {
        ctx->error = true;
    }
    ss_close(&ss);
    ss_close(&controlling_expression);
}

static void codegen_visit_try_statement(struct codegen_ctx* ctx, struct osstream* oss, struct try_statement* p_try_statement)
{
    struct try_statement* p_old_try_statement = ctx->p_current_try_statement;
    ctx->p_current_try_statement = p_try_statement;
    print_identation(ctx, oss);

    if (p_try_statement->first_token->type == TK_KEYWORD_CAKE_TRY)
        ss_fprintf(oss, "if (1) /*try*/\n");
    else if (p_try_statement->first_token->type == TK_KEYWORD_MSVC__TRY)
        ss_fprintf(oss, "__try\n");

    if (p_try_statement->secondary_block != NULL)
    {
        codegen_visit_secondary_block(ctx, oss, p_try_statement->secondary_block);
    }
    print_identation(ctx, oss);

    if (p_try_statement->catch_token_opt)
    {
        if (p_try_statement->catch_token_opt->type == TK_KEYWORD_CAKE_CATCH)
        {
            if (p_try_statement->has_throw)
                ss_fprintf(oss, "else " CAKE_PREFIX_LABEL "%d: /*catch*/ \n", p_try_statement->catch_label_id);
            else
                ss_fprintf(oss, "else /* unreachable catch */ \n");
        }
        else if (p_try_statement->catch_token_opt->type == TK_KEYWORD_MSVC__FINALLY)
        {
            ss_fprintf(oss, "__finally\n");
        }
        else if (p_try_statement->catch_token_opt->type == TK_KEYWORD_MSVC__EXCEPT)
        {
            assert(p_try_statement->msvc_except_expression);
            ss_fprintf(oss, "__except(");
            codegen_visit_expression(ctx, oss, p_try_statement->msvc_except_expression); //lint 35 assert line 5489
            ss_fprintf(oss, ")\n");
        }
    }

    if (p_try_statement->catch_secondary_block_opt)
    {
        codegen_visit_secondary_block(ctx, oss, p_try_statement->catch_secondary_block_opt);
    }

    ctx->p_current_try_statement = p_old_try_statement;

}

static void codegen_visit_primary_block(struct codegen_ctx* ctx, struct osstream* oss, struct primary_block* p_primary_block)
{

    if (p_primary_block->compound_statement)
    {
        codegen_visit_compound_statement(ctx, oss, p_primary_block->compound_statement, NULL, NULL);
    }
    else if (p_primary_block->iteration_statement)
    {
        codegen_visit_iteration_statement(ctx, oss, p_primary_block->iteration_statement);
    }
    else if (p_primary_block->selection_statement)
    {
        codegen_visit_selection_statement(ctx, oss, p_primary_block->selection_statement);
    }
    else if (p_primary_block->try_statement)
    {
        codegen_visit_try_statement(ctx, oss, p_primary_block->try_statement);
    }
    else if (p_primary_block->asm_statement)
    {
        print_identation(ctx, oss);
        struct token* p = p_primary_block->asm_statement->p_first_token;
        while (p)
        {
            ss_fprintf(oss, "%s", p->lexeme);
            if (p == p_primary_block->asm_statement->p_last_token)
                break;
            p = p->next;
        }
        ss_fprintf(oss, "\n");
    }
}

static void codegen_visit_unlabeled_statement(struct codegen_ctx* ctx, struct osstream* oss, struct unlabeled_statement* p_unlabeled_statement)
{
    if (p_unlabeled_statement->primary_block)
    {

        struct token* tk = NULL;
        if (p_unlabeled_statement->primary_block->compound_statement)
            tk = p_unlabeled_statement->primary_block->compound_statement->first_token;
        else if (p_unlabeled_statement->primary_block->iteration_statement)
            tk = p_unlabeled_statement->primary_block->iteration_statement->first_token;
        else if (p_unlabeled_statement->primary_block->selection_statement)
            tk = p_unlabeled_statement->primary_block->selection_statement->first_token;
        else if (p_unlabeled_statement->primary_block->try_statement)
            tk = p_unlabeled_statement->primary_block->try_statement->first_token;

        if (tk)
        {
            emit_line_directive(ctx, oss, tk);
        }

        codegen_visit_primary_block(ctx, oss, p_unlabeled_statement->primary_block);
    }
    else if (p_unlabeled_statement->expression_statement)
    {
        if (p_unlabeled_statement->expression_statement->expression_opt &&
            p_unlabeled_statement->expression_statement->expression_opt->first_token)
        {
            emit_line_directive(ctx, oss, p_unlabeled_statement->expression_statement->expression_opt->first_token);
        }
        codegen_visit_expression_statement(ctx, oss, p_unlabeled_statement->expression_statement);
    }
    else if (p_unlabeled_statement->jump_statement)
    {
        emit_line_directive(ctx, oss, p_unlabeled_statement->jump_statement->first_token);
        codegen_visit_jump_statement(ctx, oss, p_unlabeled_statement->jump_statement);
    }
    else if (p_unlabeled_statement->defer_statement)
    {
        /*
           nothing
        */
    }
    else
    {
        assert(false);
    }
}

static void codegen_visit_label(struct codegen_ctx* ctx, struct osstream* oss, const struct label* p_label)
{
    try
    {
        if (p_label->p_first_token->type == TK_KEYWORD_CASE)
        {
            print_identation(ctx, oss);
            ss_fprintf(oss, CAKE_PREFIX_LABEL "%d:", p_label->label_id);

            /* a `case` label always carries its constant expression */
            if (p_label->constant_expression == NULL) throw;

            char str[50] = { 0 };
            object_to_str(&p_label->constant_expression->object, 50, str);
            if (p_label->constant_expression_end == NULL)
            {
                ss_fprintf(oss, " /*case %s*/ ", str);
            }
            else
            {
                char str2[50] = { 0 };
                object_to_str(&p_label->constant_expression_end->object, 50, str2);
                ss_fprintf(oss, " /*case %s ... %s*/ ", str, str2);
            }

            ss_fprintf(oss, "\n");
        }
        else if (p_label->p_first_token->type == TK_IDENTIFIER)
        {
            print_identation(ctx, oss);
            ss_fprintf(oss, "%s:\n", p_label->p_first_token->lexeme);
        }
        else if (p_label->p_first_token->type == TK_KEYWORD_DEFAULT)
        {
            print_identation(ctx, oss);
            ss_fprintf(oss, CAKE_PREFIX_LABEL "%d: /* default */ \n", p_label->label_id);
        }
    }
    catch
    {
        ctx->error = true;
    }
}

static bool block_item_is_empty(const struct codegen_ctx* ctx, const struct block_item* p_block_item)
{
    if (p_block_item->declaration &&
        p_block_item->declaration->static_assertion)
    {
        /*
            With -runtime-asserts, _Assert emits a real runtime check, so
            it is NOT empty. Without the flag (and for every other static
            assertion: static_assert / compile_assert / debug / state / set) it
            is compile-time only and produces no code -- just like compile_assert.
        */
        if (p_block_item->declaration->static_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT &&
            ctx->options.runtime_asserts)
            return false;

        return true;
    }

    if (p_block_item->unlabeled_statement &&
        p_block_item->unlabeled_statement->expression_statement &&
        p_block_item->unlabeled_statement->expression_statement->expression_opt == NULL)
    {
        return true;
    }

    return false;
}

static void codegen_visit_block_item(struct codegen_ctx* ctx, struct osstream* oss, struct block_item* p_block_item)
{
    struct osstream ss0 = { 0 };
    ss_swap(oss, &ss0);

    ss_clear(&ctx->add_this_before);

    if (block_item_is_empty(ctx, p_block_item))
    {

    }
    else
    {

        /*empty statement or static_assert(1)*/
        if (p_block_item->declaration)
        {
            codegen_visit_declaration(ctx, oss, p_block_item->declaration);
        }
        else if (p_block_item->unlabeled_statement)
        {
            codegen_visit_unlabeled_statement(ctx, oss, p_block_item->unlabeled_statement);
        }
        else if (p_block_item->label)
        {
            codegen_visit_label(ctx, oss, p_block_item->label);

            /*
              In C89/C90, a label must be followed by a statement. A declaration
              that generates no statement (typedef, static, constexpr, no
              initializer) leaves the label with nothing after it too.
            */
            if (p_block_item->next == NULL ||
                block_item_is_empty(ctx, p_block_item->next) ||
                p_block_item->next->declaration != NULL)
            {
                print_identation(ctx, oss);
                ss_fprintf(oss, ";\n");
            }
        }
    }

    if (ctx->add_this_before.size > 0)
    {
        ss_fprintf(&ss0, "%s", empty_if_null(ctx->add_this_before.c_str));
        ss_clear(&ctx->add_this_before);

    }
    if (oss->c_str)
    {
        ss_fprintf(&ss0, "%s", oss->c_str);
    }
    ss_swap(oss, &ss0);
    ss_close(&ss0);
}

static void codegen_visit_block_item_list(struct codegen_ctx* ctx, struct osstream* oss, struct block_item_list* p_block_item_list)
{
    struct block_item* p_block_item = p_block_item_list->head;
    while (p_block_item)
    {
        codegen_visit_block_item(ctx, oss, p_block_item);
        p_block_item = p_block_item->next;
    }
}

static void codegen_visit_compound_statement(struct codegen_ctx* ctx,
                                             struct osstream* oss,
                                             struct compound_statement* p_compound_statement,
                                             const struct osstream* _Opt parameters_vars,
                                             const struct osstream* _Opt parameters_init
)
{
    bool is_local = ctx->is_local;
    ctx->is_local = true;

    struct osstream block_scope_declarators = { 0 };
    ss_swap(&ctx->block_scope_declarators, &block_scope_declarators);
    const int vm_snapshot_count = ctx->vm_snapshot_count;
    /* what the enclosing expression hoisted so far must not be lost by the block items below */
    struct osstream pending_before = { 0 };
    ss_swap(&pending_before, &ctx->add_this_before);

    struct osstream local = { 0 };

    ctx->indentation++;
    codegen_visit_block_item_list(ctx, &local, &p_compound_statement->block_item_list);

    bool ends_with_jump = false;

    if (p_compound_statement->block_item_list.tail &&
        p_compound_statement->block_item_list.tail->unlabeled_statement &&
        p_compound_statement->block_item_list.tail->unlabeled_statement->jump_statement != NULL)
    {
        ends_with_jump = true;
    }

    if (!ends_with_jump)
    {
        if (p_compound_statement->last_token)
        {
            il_print_defer_list(ctx, &local, &p_compound_statement->defer_list, p_compound_statement->last_token);
        }
        else
        {
            assert(0);
        }
    }

    ctx->indentation--;

    print_identation(ctx, oss);
    ss_fprintf(oss, "{\n");

    if (parameters_vars && parameters_vars->size > 0)
    {
        ss_fprintf(oss, "%s", empty_if_null(parameters_vars->c_str));
        ss_fprintf(oss, "\n");
    }

    codegen_print_block_scope_declarators(ctx, oss, ctx->indentation + 1);

    if (parameters_init && parameters_init->size > 0)
    {
        ss_fprintf(oss, "%s", empty_if_null(parameters_init->c_str));
        ss_fprintf(oss, "\n");
    }

    if (local.c_str)
        ss_fprintf(oss, "%s", local.c_str);

    print_identation(ctx, oss);
    ss_fprintf(oss, "}\n");
    ctx->is_local = is_local; //restore
    ss_swap(&ctx->block_scope_declarators, &block_scope_declarators);
    ctx->vm_snapshot_count = vm_snapshot_count;
    ss_swap(&ctx->add_this_before, &pending_before); /* give back what the enclosing expression had hoisted */
    ss_close(&pending_before);
    ss_close(&block_scope_declarators);
    ss_close(&local);
}

static void codegen_visit_compound_statement_2(const char* _Opt var_name, struct codegen_ctx* ctx, struct osstream* oss, struct compound_statement* p_compound_statement)
{
    bool is_local = ctx->is_local;
    ctx->is_local = true;

    struct osstream block_scope_declarators = { 0 };
    ss_swap(&ctx->block_scope_declarators, &block_scope_declarators);
    const int vm_snapshot_count = ctx->vm_snapshot_count;
    /* what the enclosing expression hoisted so far must not be lost by the block items below */
    struct osstream pending_before = { 0 };
    ss_swap(&pending_before, &ctx->add_this_before);

    struct osstream local = { 0 };

    ctx->indentation++;

    struct block_item* p_block_item = p_compound_statement->block_item_list.head;
    while (p_block_item)
    {
        if (p_block_item->next == NULL && var_name != NULL)
        {
            /* last */

            /*
                Hoist the result expression into a local: the three-deep member
                chain is re-read at the call otherwise, and the narrowing from
                the guard above does not reach it.
            */
            struct expression* p_result_expression = NULL;
            if (p_block_item->unlabeled_statement &&
                p_block_item->unlabeled_statement->expression_statement)
            {
                p_result_expression =
                    p_block_item->unlabeled_statement->expression_statement->expression_opt;
            }

            if (p_result_expression)
            {
                /* what the expression hoists runs inside this block, before the assignment */
                struct osstream result_text = { 0 };
                codegen_visit_expression(ctx, &result_text, p_result_expression);
                if (ctx->add_this_before.size > 0)
                {
                    ss_fprintf(&local, "%s", empty_if_null(ctx->add_this_before.c_str));
                    ss_clear(&ctx->add_this_before);
                }
                print_identation(ctx, &local);
                ss_fprintf(&local, "%s = %s;\n", var_name, empty_if_null(result_text.c_str));
                ss_close(&result_text);
            }
        }
        else
        {
            /*
                var_name == NULL means this is a void statement-expression:
                there is no result to capture, so the last item (if any) is
                just emitted as a normal statement, like any other item.
            */
            codegen_visit_block_item(ctx, &local, p_block_item);
        }
        p_block_item = p_block_item->next;
    }

    bool ends_with_jump = false;

    if (p_compound_statement->block_item_list.tail &&
        p_compound_statement->block_item_list.tail->unlabeled_statement &&
        p_compound_statement->block_item_list.tail->unlabeled_statement->jump_statement != NULL)
    {
        ends_with_jump = true;
    }

    if (!ends_with_jump)
    {
        if (p_compound_statement->last_token)
        {
            il_print_defer_list(ctx, &local, &p_compound_statement->defer_list, p_compound_statement->last_token);
        }
        else
        {
            assert(0);
        }
    }

    ctx->indentation--;

    print_identation(ctx, oss);
    ss_fprintf(oss, "{\n");

    codegen_print_block_scope_declarators(ctx, oss, ctx->indentation + 1);

    if (local.c_str)
        ss_fprintf(oss, "%s", local.c_str);

    print_identation(ctx, oss);
    ss_fprintf(oss, "}\n");
    ctx->is_local = is_local; //restore
    ss_swap(&ctx->block_scope_declarators, &block_scope_declarators);
    ctx->vm_snapshot_count = vm_snapshot_count;
    ss_swap(&ctx->add_this_before, &pending_before); /* give back what the enclosing expression had hoisted */
    ss_close(&pending_before);
    ss_close(&block_scope_declarators);
    ss_close(&local);
}
static void codegen_visit_function_body(struct codegen_ctx* ctx,
                                        struct osstream* oss,
                                        struct declarator* function_definition)
{

    if (function_definition->function_body == NULL)
    {
        assert(false);
        return;
    }

    const unsigned int saved_cake_local_declarator_number = ctx->cake_local_declarator_number;
    ctx->cake_local_declarator_number = 0; /* reset */

    /*
        vm_dim_id restarts at 0 in every function (see parser), and a
        function body can be emitted on demand from inside another function's
        visit (static functions), so it must start with no visible snapshots
        and leave none behind.
    */
    const int saved_vm_snapshot_count = ctx->vm_snapshot_count;
    ctx->vm_snapshot_count = 0; /* reset */

    int indentation = ctx->indentation;
    ctx->indentation = 0;
    const struct declarator* previous_func = ctx->p_current_function_opt;
    ctx->p_current_function_opt = function_definition;

    /* a function emitted on demand in the middle of another one must not see its try or break target */
    struct try_statement* p_saved_try_statement = ctx->p_current_try_statement;
    struct break_reference saved_break_reference = ctx->break_reference;
    struct break_reference no_break_reference = { 0 };
    ctx->p_current_try_statement = NULL;
    ctx->break_reference = no_break_reference;

    /* each function declares its own __func__ variable */
    char previous_func_variable_name[sizeof ctx->func_variable_name] = { 0 };
    snprintf(previous_func_variable_name, sizeof previous_func_variable_name, "%s", ctx->func_variable_name);
    ctx->func_variable_name[0] = '\0';

    const struct type* func_type = &function_definition->object.type;
    while (func_type && func_type->category != TYPE_CATEGORY_FUNCTION)
        func_type = func_type->next;

    struct osstream snaps = { 0 };

    struct osstream bk = { 0 };
    ss_swap(&bk, &ctx->block_scope_declarators);

    if (func_type != NULL)
    {
        ctx->indentation++;
        const struct param* pa = func_type->params.head;
        while (pa)
        {
            if (type_is_vm(&pa->type))
            {
                vm_emit_snapshot_decls(ctx, &snaps, &pa->type);
            }
            pa = pa->next;
        }
        ctx->indentation--;
    }
    ss_swap(&bk, &ctx->block_scope_declarators);

    assert(function_definition->function_body);
    codegen_visit_compound_statement(ctx, oss, function_definition->function_body, &bk, &snaps);
    ss_close(&bk);
    ss_close(&snaps);
    ctx->p_current_function_opt = previous_func; //restore
    ctx->p_current_try_statement = p_saved_try_statement; //restore
    ctx->break_reference = saved_break_reference; //restore
    snprintf(ctx->func_variable_name, sizeof ctx->func_variable_name, "%s", previous_func_variable_name); //restore
    ctx->indentation = indentation; //restore
    ctx->cake_local_declarator_number = saved_cake_local_declarator_number; //restore
    ctx->vm_snapshot_count = saved_vm_snapshot_count; //restore
}

static void register_struct_types_and_functions(struct codegen_ctx* ctx,
                                                struct type* p_type0,
                                                struct struct_entry* _Opt p_struct_entry0)
{
    try
    {
        struct type* p_type = p_type0;

        while (p_type)
        {
            switch (p_type->category)
            {
            case TYPE_CATEGORY_ITSELF:
            {
                if (p_type->struct_or_union_specifier)
                {
                    struct struct_or_union_specifier* p_complete = get_complete_struct_or_union_specifier2(p_type->struct_or_union_specifier);

                    if (p_complete == NULL)
                    {
                        p_complete = p_type->struct_or_union_specifier;
                    }

                    if (p_complete)
                    {
                        char unique_id[100] = { 0 };
                        snprintf(unique_id, sizeof unique_id, "%d", p_complete->unique_id);

                        struct map_entry* p = hashmap_find(&ctx->structs_map, unique_id);
                        if (p == NULL)
                        {
                            struct map_entry* p_name = hashmap_find(&ctx->tag_names, p_complete->tag_name);
                            if (p_name != NULL)
                            {
                                /*
                        *   We already have a file scope tag with the same name
                        */
                                char new_name[220] = { 0 };
                                snprintf(new_name, sizeof new_name, CAKE_PREFIX "tag_%s_%d", p_complete->tag_name, p_complete->unique_id);
                                snprintf(p_complete->tag_name, sizeof p_complete->tag_name, "%s", new_name);

                                struct hash_item_set i = { 0 };
                                i.number = 1;
                                hashmap_set(&ctx->tag_names, new_name, &i);
                                hash_item_set_destroy(&i);
                            }
                            else
                            {
                                struct hash_item_set i = { 0 };
                                i.number = 1;
                                hashmap_set(&ctx->tag_names, p_complete->tag_name, &i);
                                hash_item_set_destroy(&i);
                            }

                            struct struct_entry* _Owner p_struct_entry = calloc(1, sizeof * p_struct_entry);
                            if (p_struct_entry == NULL)
                                throw;

                            p_struct_entry->p_struct_or_union_specifier = p_complete;

                            {
                                struct hash_item_set i = { 0 };
                                i.p_struct_entry = p_struct_entry;
                                hashmap_set(&ctx->structs_map, unique_id, &i);
                                hash_item_set_destroy(&i);
                            }

                            if (p_struct_entry0 && p_struct_entry0 != p_struct_entry)
                            {
                                struct_entry_list_push_back(&p_struct_entry0->soft_dependencies, p_struct_entry); //lint 31 BUG in flow
                            }

                            struct member_declaration* member_declaration =
                                p_complete->member_declaration_list.head;

                            while (member_declaration)
                            {
                                struct member_declarator* member_declarator = NULL;

                                if (member_declaration->member_declarator_list_opt)
                                {
                                    member_declarator = member_declaration->member_declarator_list_opt->head;
                                    while (member_declarator)
                                    {
                                        if (member_declarator->declarator)
                                        {
                                            if (type_is_struct_or_union(&member_declarator->declarator->object.type))
                                            {
                                                assert(member_declarator->declarator->object.type.struct_or_union_specifier != NULL);

                                                struct struct_or_union_specifier* p_complete_member =
                                                    get_complete_struct_or_union_specifier(member_declarator->declarator->object.type.struct_or_union_specifier); //lint 35

                                                if (p_complete_member == NULL)
                                                    throw;

                                                char name2[100] = { 0 };
                                                snprintf(name2, sizeof name2, "%d", p_complete_member->unique_id);

                                                register_struct_types_and_functions(ctx, &member_declarator->declarator->object.type, NULL);
                                                struct map_entry* p2 = hashmap_find(&ctx->structs_map, name2);
                                                if (p2 != NULL)
                                                {
                                                    assert(p2->data.p_struct_entry != NULL);
                                                    struct_entry_list_push_back(&p_struct_entry->hard_dependencies, p2->data.p_struct_entry); //lint 35 assert line 6053
                                                }
                                            }
                                            if (type_is_array(&member_declarator->declarator->object.type))
                                            {
                                                /* every dimension is removed: struct B b[2][3] needs B complete */
                                                struct type t = get_array_item_type(&member_declarator->declarator->object.type);
                                                while (type_is_array(&t))
                                                {
                                                    struct type t0 = get_array_item_type(&t);
                                                    type_swap(&t0, &t);
                                                    type_destroy(&t0);
                                                }
                                                if (type_is_struct_or_union(&t))
                                                {
                                                    assert(t.struct_or_union_specifier != NULL);

                                                    struct struct_or_union_specifier* p_complete_member =
                                                        get_complete_struct_or_union_specifier(t.struct_or_union_specifier); //lint 35 assert line 6062

                                                    if (p_complete_member == NULL)
                                                    {
                                                        type_destroy(&t);
                                                        throw;
                                                    }

                                                    char name2[100] = { 0 };
                                                    snprintf(name2, sizeof name2, "%d", p_complete_member->unique_id);

                                                    register_struct_types_and_functions(ctx, &t, NULL);
                                                    struct map_entry* p2 = hashmap_find(&ctx->structs_map, name2);
                                                    if (p2 != NULL)
                                                    {
                                                        assert(p2->data.p_struct_entry != NULL);
                                                        struct_entry_list_push_back(&p_struct_entry->hard_dependencies, p2->data.p_struct_entry); //lint 35 assert line 6080
                                                    }
                                                }
                                                else
                                                {
                                                    register_struct_types_and_functions(ctx, &member_declarator->declarator->object.type, p_struct_entry);
                                                }
                                                type_destroy(&t);
                                            }
                                            else
                                            {
                                                register_struct_types_and_functions(ctx, &member_declarator->declarator->object.type, p_struct_entry);
                                            }
                                        }
                                        member_declarator = member_declarator->next;
                                    }
                                }
                                else if (member_declaration->specifier_qualifier_list != NULL)
                                {
                                    if (member_declaration->specifier_qualifier_list->struct_or_union_specifier)
                                    {
                                        struct type t = { 0 };
                                        t.category = TYPE_CATEGORY_ITSELF;
                                        t.struct_or_union_specifier = member_declaration->specifier_qualifier_list->struct_or_union_specifier;
                                        t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;

                                        //char buffer[200] = { 0 };
                                        //snprintf(buffer, sizeof buffer, ".%s", name);

                                        if (type_is_struct_or_union(&t))
                                        {
                                            assert(t.struct_or_union_specifier != NULL);
                                            struct struct_or_union_specifier* p_complete_member =
                                                get_complete_struct_or_union_specifier(t.struct_or_union_specifier); //lint 35 

                                            if (p_complete_member == NULL)
                                            {
                                                type_destroy(&t);
                                                throw;
                                            }
                                            char name2[100] = { 0 };
                                            snprintf(name2, sizeof name2, "%d", p_complete_member->unique_id);

                                            register_struct_types_and_functions(ctx, &t, p_struct_entry);
                                            struct map_entry* p2 = hashmap_find(&ctx->structs_map, name2);
                                            if (p2 != NULL)
                                            {
                                                assert(p2->data.p_struct_entry != NULL);
                                                struct_entry_list_push_back(&p_struct_entry->hard_dependencies, p2->data.p_struct_entry); //lint 35 assert line 6128
                                            }
                                        }
                                        /* t is the anonymous struct itself, never an array */
                                        register_struct_types_and_functions(ctx, &t, p_struct_entry);

                                        type_destroy(&t);
                                    }
                                }

                                member_declaration = member_declaration->next;
                            }
                        }
                        else
                        {
                            if (p_struct_entry0 && p->data.p_struct_entry && p_struct_entry0 != p->data.p_struct_entry)
                            {
                                struct_entry_list_push_back(&p_struct_entry0->soft_dependencies, p->data.p_struct_entry);
                            }
                        }
                    }
                }
                else
                {
                }
            }
            break;

            case TYPE_CATEGORY_FUNCTION:
            {
                struct param* pa = p_type->params.head;
                while (pa)
                {
                    register_struct_types_and_functions(ctx, &pa->type, p_struct_entry0);
                    pa = pa->next;
                }
            }
            break;

            case TYPE_CATEGORY_ARRAY:
            case TYPE_CATEGORY_POINTER:

                break;
            }
            p_type = p_type->next;
        }
    }
    catch
    {
        ctx->error = true;
    }
}

static void d_print_type_qualifier_flags(struct osstream* ss, bool* first, enum type_qualifier_flags e_type_qualifier_flags)
{
    if (e_type_qualifier_flags & TYPE_QUALIFIER_CONST)
        print_item(ss, first, "const");

    //if (e_type_qualifier_flags & TYPE_QUALIFIER_RESTRICT)
    //  print_item(ss, first, "restrict");

    if (e_type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
        print_item(ss, first, "volatile");
}

/*
  name_unnamed_parameters: true when printing the head of a function
  definition. C23 allows unnamed parameters there, but the generated code
  cannot, so they get a generated name.
*/
static void d_print_type_core(struct codegen_ctx* ctx,
                              struct osstream* ss,
                              struct type* p_type0,
                              const char* _Opt name_opt,
                              bool name_unnamed_parameters)
{
    struct type* p_type = p_type0;

    while (p_type)
    {
        switch (p_type->category)
        {
        case TYPE_CATEGORY_ITSELF:
        {
            struct osstream local = { 0 };
            bool first = true;

            if (ctx->print_qualifiers)
                d_print_type_qualifier_flags(&local, &first, p_type->type_qualifier_flags);

            if (!first)
                ss_fprintf(&local, " ");

            if (p_type->struct_or_union_specifier)
            {
                /* volatile is kept: the host compiler must not optimize the accesses */
                if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
                    ss_fprintf(&local, "volatile ");

                struct struct_or_union_specifier* p_complete =
                    get_complete_struct_or_union_specifier2(p_type->struct_or_union_specifier);
                if (p_complete)
                {
                    if (struct_or_union_specifier_is_union(p_type->struct_or_union_specifier))
                        ss_fprintf(&local, "union %s", p_complete->tag_name);
                    else
                        ss_fprintf(&local, "struct %s", p_complete->tag_name);
                    first = false;
                }
                else
                {
                    if (struct_or_union_specifier_is_union(p_type->struct_or_union_specifier))
                        ss_fprintf(&local, "union %s", p_type->struct_or_union_specifier->tag_name);
                    else
                        ss_fprintf(&local, "struct %s", p_type->struct_or_union_specifier->tag_name);
                    first = false;
                }

            }
            else if (p_type->enum_specifier && !type_is_enumerator(p_type))
            {
                if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
                    ss_fprintf(&local, "volatile ");

                enum type_specifier_flags enum_type_specifier_flags =
                    get_enum_type_specifier_flags(p_type->enum_specifier);

                if (enum_type_specifier_flags & TYPE_SPECIFIER_BOOL)
                {
                    /* enum e : _Bool: C89 has no _Bool, use the lowered bool type of the target */
                    print_type_specifier_flags(&local,
                                               &first,
                                               object_type_to_type_specifier(ctx->options.platform.bool_type),
                                               0);
                }
                else
                {
                    print_type_specifier_flags(&local, &first, enum_type_specifier_flags, 0);
                }
            }
            else if (p_type->type_specifier_flags & TYPE_SPECIFIER_BOOL)
            {
                if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
                    ss_fprintf(&local, "volatile ");
                bool first0 = true;
                print_type_specifier_flags(&local, &first0, object_type_to_type_specifier(ctx->options.platform.bool_type), 0);
            }
            else
            {
                print_type_alignment_flags(&local, &first, p_type->alignment_specifier_flags, &ctx->options.platform);
                print_msvc_declspec(&local, &first, p_type->msvc_declspec_flags);

                /*we dont print const, only volatile*/
                if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
                {
                    print_item(&local, &first, "volatile");
                }

                if (p_type->type_specifier_flags & TYPE_SPECIFIER_BITINT)
                {
                    /*
                      _BitInt(N) is lowered to the smallest standard integer
                      that holds N bits. Same size and alignment as
                      type_get_sizeof/type_get_alignof report.
                    */
                    const bool is_unsigned = p_type->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED;
                    print_type_specifier_flags(&local,
                                               &first,
                                               bitint_lowered_type_specifier_flags(p_type->bitint_width, is_unsigned, &ctx->options.platform),
                                               0);
                }
                else
                {
                    print_type_specifier_flags(&local, &first, p_type->type_specifier_flags, 0);
                }
            }

            if (name_opt)
            {
                ss_fprintf(ss, "%s", name_opt);
                name_opt = NULL;
            }

            struct osstream local2 = { 0 };
            if (ss->c_str)
                ss_fprintf(&local2, "%s %s", empty_if_null(local.c_str), ss->c_str);
            else
                ss_fprintf(&local2, "%s", empty_if_null(local.c_str));

            ss_swap(ss, &local2);
            ss_close(&local2);
            ss_close(&local);
        }

        break;
        case TYPE_CATEGORY_ARRAY:
        {
            /*
                A variably modified array (any dimension a non-constant
                expression) is flattened to []. An unspecified size (char
                names[][300]) is not VM: it prints [] and the inner
                dimensions are kept.
            */
            struct type* it = p_type;
            bool vm = false;
            while (it && it->category == TYPE_CATEGORY_ARRAY)
            {
                if (type_array_size_is_runtime(it))
                {
                    vm = true;
                }

                it = it->next;
            }

            if (name_opt)
            {
                ss_fprintf(ss, "%s", name_opt);
                name_opt = NULL;
            }
            ss_fprintf(ss, "[");

            bool b = true;

            if (ctx->print_qualifiers)
                d_print_type_qualifier_flags(ss, &b, p_type->type_qualifier_flags);

            if (vm)
            {
                ss_fprintf(ss, "");
            }
            else
            {
                if (p_type->array_num_elements > 0)
                {
                    /* constant-size array dimension */
                    if (!b)
                        ss_fprintf(ss, " ");

                    ss_fprintf(ss, "%zu", p_type->array_num_elements);
                }

            }

            ss_fprintf(ss, "]");
            if (vm)
            {
                p_type = it;
                continue;
            }
        }
        break;

        case TYPE_CATEGORY_FUNCTION:

            if (name_opt)
            {
                //if (first)
                //{
                //  ss_fprintf(ss, " ");
                //first = false;
                //}
                if (p_type->attributes_flags & CAKE_ATTRIBUTE_STDCALL)
                {
                    ss_fprintf(ss, "__stdcall ");
                }
                else if (p_type->attributes_flags & CAKE_ATTRIBUTE_FASTCALL)
                {
                    ss_fprintf(ss, "__fastcall ");
                }
                else if (p_type->attributes_flags & CAKE_ATTRIBUTE_CDECL)
                {
                    ss_fprintf(ss, "__cdecl ");
                }
                ss_fprintf(ss, "%s", name_opt);
                name_opt = NULL;
            }
            ss_fprintf(ss, "(");

            struct param* pa = p_type->params.head;
            int parameter_index = 0;

            while (pa)
            {
                struct osstream sslocal = { 0 };
                struct osstream local2 = { 0 };

                const char* param_name = pa->type.name_opt;
                char generated_name[16] = { 0 };
                if (param_name == NULL && name_unnamed_parameters && !type_is_void(&pa->type))
                {
                    /* not generate_name: the temporaries of the body use the same counter in the scope of the parameters */
                    snprintf(generated_name, sizeof generated_name, CAKE_PREFIX_PARAMETER "%d", parameter_index);
                    param_name = generated_name;
                }

                /*
                    only the parameters of the function itself are named,
                    not those of parameters that are function pointers
                */
                d_print_type_core(ctx, &local2, &pa->type, param_name, false);

                ss_fprintf(&sslocal, "%s", empty_if_null(local2.c_str));
                ss_fprintf(ss, "%s", empty_if_null(sslocal.c_str));
                if (pa->next)
                    ss_fprintf(ss, ", ");
                ss_close(&sslocal);
                pa = pa->next;
                parameter_index++;
                ss_close(&local2);
            }

            if (p_type->params.is_var_args)
            {
                if (p_type->params.head)
                    ss_fprintf(ss, ", ");
                ss_fprintf(ss, "...");
            }

            ss_fprintf(ss, ")");

            break;

        case TYPE_CATEGORY_POINTER:
        {
            struct osstream local = { 0 };
            if (p_type->next && (
                (p_type->next->category == TYPE_CATEGORY_FUNCTION ||
                    (p_type->next->category == TYPE_CATEGORY_ARRAY))))
            {
                ss_fprintf(&local, "(");
            }

            if (p_type->attributes_flags & CAKE_ATTRIBUTE_STDCALL)
            {
                ss_fprintf(&local, "__stdcall ");
            }
            else if (p_type->attributes_flags & CAKE_ATTRIBUTE_FASTCALL)
            {
                ss_fprintf(&local, "__fastcall ");
            }
            else if (p_type->attributes_flags & CAKE_ATTRIBUTE_CDECL)
            {
                ss_fprintf(&local, "__cdecl ");
            }

            ss_fprintf(&local, "*");

            /* int * volatile p: the qualifier of the pointer itself */
            if (p_type->type_qualifier_flags & TYPE_QUALIFIER_VOLATILE)
                ss_fprintf(&local, " volatile");

            bool first = false;
            if (ctx->print_qualifiers)
                d_print_type_qualifier_flags(ss, &first, p_type->type_qualifier_flags);

            if (name_opt)
            {
                if (!first)
                {
                    ss_fprintf(ss, " ");
                }
                ss_fprintf(ss, "%s", name_opt);
                name_opt = NULL;
                first = false;
            }

            if (ss->c_str)
                ss_fprintf(&local, "%s", ss->c_str); //lint 31 BUG in flow

            if (p_type->next &&
            (p_type->next->category == TYPE_CATEGORY_FUNCTION ||
                (p_type->next->category == TYPE_CATEGORY_ARRAY)))
            {
                ss_fprintf(&local, ")", empty_if_null(ss->c_str));
            }

            ss_swap(ss, &local);
            ss_close(&local);

        }
        break;
        }

        p_type = p_type->next;

    }
}

static void d_print_type(struct codegen_ctx* ctx,
                         struct osstream* ss,
                         struct type* p_type,
                         const char* _Opt name_opt,
                         bool print_storage_qualifiers,
                         bool name_unnamed_parameters)
{
    register_struct_types_and_functions(ctx, p_type, NULL);

    struct osstream local = { 0 };

    d_print_type_core(ctx, &local, p_type, name_opt, name_unnamed_parameters);

    if (print_storage_qualifiers && p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN)
        ss_fprintf(ss, "extern ");

    if (print_storage_qualifiers &&
        (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC ||
            p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR_STATIC))
    {
        ss_fprintf(ss, "static ");
    }

    if (p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL)
    {
        const char* ta = ctx->options.platform.code_thread_local_spelling;
        if (ta)
            ss_fprintf(ss, "%s ", ta);
    }

    ss_fprintf(ss, "%s", empty_if_null(local.c_str));

    ss_close(&local);
}

/* returns true if all constant expressions are 0; non-constant expressions are not considered */
static bool is_all_zero(const struct object* object)
{
    if (object_is_reference(object))
    {
        object = object_get_referenced(object);
    }

    if (object->members.head != NULL)
    {
        const struct object* member = object->members.head;
        while (member)
        {
            if (!is_all_zero(member))
                return false;
            member = member->next;
        }
    }

    if (object->p_init_expression)
    {
        if (object_has_constant_value(&object->p_init_expression->object))
        {
            if (object_is_true(&object->p_init_expression->object) != 0)
            {
                return false;
            }
        }
        else
            return false;
    }

    return true;
}

static size_t count_zero_fill_leaves(const struct object* object, size_t* p_total_out)
{
    if (object_is_reference(object))
    {
        object = object_get_referenced(object);
    }

    size_t missing = 0;
    if (type_is_array(&object->type) && object->type.array_num_elements > object->members.count)
    {
        /* elements that were not set are zero */
        missing = object->type.array_num_elements - object->members.count;
        (*p_total_out) += missing;
    }

    if (object->members.head != NULL || missing > 0)
    {
        size_t zero_count = missing;
        const struct object* member = object->members.head;
        while (member)
        {
            zero_count += count_zero_fill_leaves(member, p_total_out);
            member = member->next;
        }
        return zero_count;
    }

    (*p_total_out)++;
    return object->p_init_expression == NULL ? 1 : 0;
}

/* the initializer of an element that was not set: 0, or {0} at the start of an aggregate element */
static void codegen_print_zero_element(struct osstream* ss, const struct type* p_array_type, bool* first)
{
    if (!(*first))
        ss_fprintf(ss, ",");
    *first = false;

    struct type item_type = get_array_item_type(p_array_type);
    ss_fprintf(ss, "%s", type_is_array(&item_type) || type_is_struct_or_union(&item_type) ? "{0}" : "0");
    type_destroy(&item_type);
}

/* one past the index of the last element that is not zero */
static size_t codegen_array_used_end(const struct object* p_array)
{
    size_t end = 0;
    for (const struct object* p = p_array->members.head; p; p = p->next)
    {
        if (!is_all_zero(p))
        {
            end = p->my_index_on_array + 1;
        }
    }
    return end;
}

/*
  The elements before end that were not set are printed as zeros (C89 has no
  designators): too many of them is an error, not a huge output.
*/
static bool codegen_array_zeros_fit(struct codegen_ctx* ctx, const struct object* p_array, size_t end)
{
    const size_t max_zero_elements = 10000;
    size_t set_count = 0;
    for (const struct object* p = p_array->members.head; p && p->my_index_on_array < end; p = p->next)
    {
        set_count++;
    }
    const size_t zero_count = end - set_count;
    if (zero_count > max_zero_elements)
    {
        codegen_error(ctx, ctx->p_init_token,
                      "array initializer needs %zu zero elements in the generated code (more than %zu)",
                      zero_count, max_zero_elements);
        return false;
    }
    return true;
}

/*
 Initializes 'object' (destination) using the constant value from 'source'.
*/
static void assign_each_member_from_constexpr(
    struct codegen_ctx* ctx,
    struct osstream* ss,
    const struct object* object, /* destination - drives structure traversal */
    const struct object* source, /* source      - provides the values        */
    bool* first,
    bool is_top)
{
    /* Resolve any reference indirection on both sides */
    if (object_is_reference(object))
        object = object_get_referenced(object);

    if (object_is_reference(source))
        source = object_get_referenced(source);

    if (type_is_array(&source->type) && source->type.array_num_elements > 0)
    {
        /* only the elements that were set are stored; the others are zero */
        bool inner_first = true;
        bool* p_first = first;
        if (!is_top)
        {
            if (!(*first))
                ss_fprintf(ss, ",");
            *first = false;
            ss_fprintf(ss, "{");
            p_first = &inner_first;
        }

        const size_t end = codegen_array_zeros_fit(ctx, source, codegen_array_used_end(source)) ? codegen_array_used_end(source) : 0;
        const struct object* p = source->members.head;
        for (size_t i = 0; i < end; i++)
        {
            while (p && p->my_index_on_array < i)
            {
                p = p->next;
            }
            if (p && p->my_index_on_array == i)
            {
                assign_each_member_from_constexpr(ctx, ss, p, p, p_first, false);
            }
            else
            {
                codegen_print_zero_element(ss, &source->type, p_first);
            }
        }
        if (*p_first)
        {
            ss_fprintf(ss, "0");
            *p_first = false;
        }

        if (!is_top)
        {
            ss_fprintf(ss, "}");
        }
        return;
    }

    /* --- Composite types: recurse member-by-member --- */
    if (object->members.head != NULL)
    {
        bool inner_first = true;
        bool* p_first = first;
        /* a struct or union inside an object gets its own braces, as an array does */
        if (!is_top)
        {
            if (!(*first))
                ss_fprintf(ss, ",");
            *first = false;
            ss_fprintf(ss, "{");
            p_first = &inner_first;
        }

        if (type_is_union(&object->type))
        {
            /*
             * For unions, C89 only allows initializing the first member.
             * Use the first member of source as well.
             */
            const struct object* dest_member = object->members.head;
            const struct object* source_member = source->members.head;

            if (source_member)
            {
                assign_each_member_from_constexpr(
                    ctx, ss, dest_member, source_member, p_first, false);
            }
        }
        else
        {
            /* Struct / array: walk both member lists in lock-step */
            const struct object* dest_member = object->members.head;
            const struct object* source_member = source->members.head;

            while (dest_member && source_member)
            {
                assign_each_member_from_constexpr(
                    ctx, ss, dest_member, source_member, p_first, false);
                dest_member = dest_member->next;
                source_member = source_member->next;
            }
        }

        if (!is_top)
        {
            if (*p_first)
            {
                ss_fprintf(ss, "0");
                *p_first = false;
            }
            ss_fprintf(ss, "}");
        }
        return;
    }

    /* --- Scalar leaf: emit separator then the source value --- */
    if (!(*first))
        ss_fprintf(ss, ",");
    *first = false;

    if (object_has_constant_value(source))
    {
        /* Source holds a compile-time constant: print it directly */
        if (type_is_pointer(&object->type) && !object_is_zero(source))
        {
            ss_fprintf(ss, "(void*)");
        }
        object_print_value(&ctx->options.platform, ss, source);
    }
    else
    {
        /*should be all const*/
        assert(false);
        /* No value at all: fall back to zero */
        ss_fprintf(ss, "0");
    }
}

/*
    Whether the emitted text of `p_expression` can carry a ".member" or
    "[index]" suffix appended directly to it.

    codegen_emit_member_assignments_from_constexpr() builds each destination by
    string concatenation, and postfix `.`/`[]` bind tighter than every prefix
    operator - so "*p" + ".m" reparses as "*(p.m)". Anything that is not
    already a primary or postfix expression has to be parenthesized first.
*/
static bool codegen_expr_takes_postfix_suffix(const struct expression* p_expression)
{
    switch (p_expression->expression_type)
    {
    case EXPR_PRIMARY_DECLARATOR:
    case EXPR_PRIMARY_ENUMERATOR:
    case EXPR_PRIMARY_PARENTHESIS:
    case EXPR_PRIMARY_GENERIC:
    case EXPR_PRIMARY_STATEMENT_EXPRESSION:
    case EXPR_POSTFIX_FUNCTION_CALL:
    case EXPR_POSTFIX_ARRAY:
    case EXPR_POSTFIX_DOT:
    case EXPR_POSTFIX_ARROW:
    case EXPR_POSTFIX_COMPOUND_LITERAL:
        return true;
    default:
        break;
    }
    return false;
}

static void codegen_emit_member_assignments_from_constexpr(struct codegen_ctx* ctx, struct osstream* oss,
                                                           const char* dest_prefix, const struct object* dest, const struct object* source, bool* first)
{
    try
    {
        if (object_is_reference(dest))
            dest = object_get_referenced(dest);

        if (object_is_reference(source))
            source = object_get_referenced(source);

        if (type_is_array(&source->type) && source->type.array_num_elements > 0)
        {
            /* only the elements that were set are stored: clear, then set them */
            size_t size = 0;
            if (type_get_sizeof(&source->type, &size, &ctx->options.platform) != SIZEOF_RESULT_OK)
                throw;
            if (!(*first))
                ss_fprintf(oss, ", ");
            *first = false;
            ss_fprintf(oss, "%s(&%s, 0, %zu)", ctx->memset_function_name, dest_prefix, size);
            ctx->memset_used = true;

            for (const struct object* p = source->members.head; p; p = p->next)
            {
                if (is_all_zero(p))
                {
                    continue;
                }
                struct osstream member_prefix = { 0 };
                ss_fprintf(&member_prefix, "%s[%zu]", dest_prefix, p->my_index_on_array);
                if (member_prefix.c_str == NULL) throw;
                codegen_emit_member_assignments_from_constexpr(ctx, oss, member_prefix.c_str, p, p, first);
                ss_close(&member_prefix);
            }
            return;
        }

        if (dest->members.head != NULL)
        {
            const struct object* dest_member = dest->members.head;
            const struct object* source_member = source->members.head;

            while (dest_member && source_member)
            {
                struct osstream member_prefix = { 0 };
                ss_fprintf(&member_prefix, "%s", dest_prefix);
                codegen_print_designator(&member_prefix, dest_member, dest);
                if (member_prefix.c_str == NULL) throw;

                codegen_emit_member_assignments_from_constexpr(ctx, oss, member_prefix.c_str, dest_member, source_member, first);

                ss_close(&member_prefix);

                dest_member = dest_member->next;
                source_member = source_member->next;
            }
            return;
        }

        if (!(*first))
            ss_fprintf(oss, ", ");
        *first = false;

        /*
            Leaf: dest_prefix was already built up to the full correct path by
            the recursion above.
        */
        if (object_has_constant_value(source))
        {
            struct osstream value = { 0 };
            object_print_value(&ctx->options.platform, &value, source);
            const bool stored = value.c_str != NULL &&
                codegen_emit_object_bitfield_store(ctx, oss, dest_prefix, dest, value.c_str, false, source, false, false);
            ss_close(&value);
            if (stored)
                return;
        }

        ss_fprintf(oss, "%s = ", dest_prefix);

        if (object_has_constant_value(source))
        {
            /* folded int-to-pointer casts need the cast back */
            if (type_is_pointer(&dest->type) && !object_is_zero(source))
            {
                ss_fprintf(oss, "(void*)");
            }
            object_print_value(&ctx->options.platform, oss, source);
        }
        else
        {
            assert(false); /* caller only takes this path when object_has_all_members_constants(source) */
            ss_fprintf(oss, "0");
        }
    }
    catch
    {

    }
}

static void emmit_clear_declarator(struct codegen_ctx* ctx, struct osstream* ss, const char* name, const struct type* type)
{
    try
    {
        size_t sz = 0;
        if (type_get_sizeof(type, &sz, &ctx->options.platform) != 0)
        {
            throw;
        }
        emit_line_directive(ctx, ss, ctx->p_init_token);
        print_identation_core(ss, ctx->indentation);
        ss_fprintf(ss, "%s(&%s, 0, %zu);\n",
                   ctx->memset_function_name,
                   name,
                   sz);
        ctx->memset_used = true;
    }
    catch
    {
        ctx->error = true;
    }
}

/* size in bytes of one element of an array type (wchar_t s[4] = L"ab" has 4 byte elements) */
static size_t codegen_array_element_size(const struct codegen_ctx* ctx, const struct type* p_array_type)
{
    size_t size = 1;
    struct type item = get_array_item_type(p_array_type);
    if (type_get_sizeof(&item, &size, &ctx->options.platform) != SIZEOF_RESULT_OK || size == 0)
        size = 1;
    type_destroy(&item);
    return size;
}

/* the first initializer of object or of an object inside it, NULL when there is none */
static const struct expression* codegen_object_first_initializer(const struct object* object)
{
    if (object_is_reference(object))
    {
        object = object_get_referenced(object);
    }

    if (object->p_init_expression)
        return object->p_init_expression;

    const struct object* member = object->members.head;
    while (member)
    {
        const struct expression* p = codegen_object_first_initializer(member);
        if (p != NULL)
            return p;
        member = member->next;
    }
    return NULL;
}

/* trim_tail: nothing follows this object in the list, so its trailing zeros can be omitted (issue 562) */
static void object_print_initialization_list(struct codegen_ctx* ctx, struct osstream* ss, struct object* object, bool* first, bool trim_tail)
{
    if (object_is_reference(object))
    {
        object = (struct object*)object_get_referenced(object);
    }

    if (object->p_init_expression &&
        object->p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
    {
        if (!(*first))
            ss_fprintf(ss, ",");
        *first = false;

        il_print_string(object->p_init_expression->first_token, object->p_init_expression->last_token, ss);
        return;
    }

    if (type_is_array(&object->type) && object->type.array_num_elements > 0)
    {
        /* only the elements that were set are stored; the others are zero */
        bool inner_first = true;
        bool* p_first = first;
        /* an array inside an object gets its own braces: then {0} for a missing element is that element, and its trailing zeros can be omitted */
        const bool braced = object->parent != NULL;
        if (braced)
        {
            if (!(*first))
                ss_fprintf(ss, ",");
            *first = false;
            ss_fprintf(ss, "{");
            p_first = &inner_first;
        }

        const size_t end = codegen_array_zeros_fit(ctx, object, codegen_array_used_end(object)) ? codegen_array_used_end(object) : 0;
        struct object* p = object->members.head;
        for (size_t i = 0; i < end; i++)
        {
            while (p && p->my_index_on_array < i)
            {
                p = p->next;
            }
            if (p && p->my_index_on_array == i)
            {
                object_print_initialization_list(ctx, ss, p, p_first, i + 1 == end);
            }
            else
            {
                codegen_print_zero_element(ss, &object->type, p_first);
            }
            if ((i + 1) % 25 == 0)
            {
                ss_fprintf(ss, "\n");
            }
        }
        if (*p_first)
        {
            ss_fprintf(ss, "0");
            *p_first = false;
        }

        if (braced)
        {
            ss_fprintf(ss, "}");
        }
        return;
    }

    if (object->members.head != NULL)
    {
        bool inner_first = true;
        bool* p_first = first;
        /* a struct or union inside an object gets its own braces, as an array does */
        const bool braced = object->parent != NULL;
        if (braced)
        {
            if (!(*first))
                ss_fprintf(ss, ",");
            *first = false;
            ss_fprintf(ss, "{");
            p_first = &inner_first;
        }

        if (type_is_union(&object->type))
        {
            /* in C89, only the first member can be initialized */
            //we could make the first member be array of unsigned int
            //then initialize it
            struct object* member = object->members.head;
            struct struct_or_union_specifier* p_owner = NULL;
            struct member_declarator* p_member = NULL;

            if (member && codegen_object_first_initializer(member) == NULL)
            {
                /*
                   static union { float f; int i; } u = { .i = 1 };
                   the generated initializer list cannot name a member
                */
                const struct object* p_other = member->next;
                while (p_other)
                {
                    const struct expression* p_initializer = codegen_object_first_initializer(p_other);
                    if (p_initializer != NULL)
                    {
                        codegen_error(ctx, p_initializer->first_token,
                                      "initializer for a member of a union that is not the first, in an object with static storage duration");
                        break;
                    }
                    p_other = p_other->next;
                }
            }

            if (member && codegen_object_is_lowered_bitfield(ctx, member, &p_owner, &p_member))
            {
                /* the first member of the lowered union is its first tile */
                codegen_print_bitfield_tile_initializers(ctx, ss, p_owner, member, 0, 1, true, p_first); //lint 35
            }
            else
            {
                object_print_initialization_list(ctx, ss, member, p_first, trim_tail);
            }
        }
        else
        {
            /* under -no-bitfields a run of bitfields is initialized as its tiles */
            /* with trim_tail, members after the last non-zero one are left to default initialization */
            struct object* p_last = NULL;
            if (trim_tail)
            {
                struct object* p = object->members.head;
                while (p)
                {
                    if (!is_all_zero(p))
                    {
                        p_last = p;
                    }
                    p = p->next;
                }
            }

            struct object* member = object->members.head;
            int index = 0;
            bool past_last = false;
            while (member && !past_last)
            {
                struct struct_or_union_specifier* p_owner = NULL;
                struct member_declarator* p_member = NULL;
                if (codegen_object_is_lowered_bitfield(ctx, member, &p_owner, &p_member))
                {
                    int count = 0;
                    struct object* p = member;
                    while (p && codegen_object_is_lowered_bitfield(ctx, p, &p_owner, &p_member))
                    {
                        count++;
                        p = p->next;
                    }
                    if (trim_tail)
                    {
                        if (p_last == NULL)
                        {
                            break;
                        }
                        for (struct object* q = member; q && q != p; q = q->next)
                        {
                            if (q == p_last)
                            {
                                past_last = true;
                            }
                        }
                    }
                    if (p_owner)
                        codegen_print_bitfield_tile_initializers(ctx, ss, p_owner, member, index, count, false, p_first);
                    member = p;
                    index += count;
                    continue;
                }
                if (trim_tail && p_last == NULL)
                {
                    break;
                }
                const bool is_last = trim_tail && member == p_last;
                object_print_initialization_list(ctx, ss, member, p_first, is_last);
                past_last = is_last;
                member = member->next;
                index++;
                if (index % 25 == 0)
                {
                    ss_fprintf(ss, "\n");
                }
            }

            if (trim_tail && *p_first)
            {
                /* every member is zero: {0} */
                ss_fprintf(ss, "0");
                *p_first = false;
            }
        }

        if (braced)
        {
            if (*p_first)
            {
                ss_fprintf(ss, "0");
                *p_first = false;
            }
            ss_fprintf(ss, "}");
        }
    }
    else
    {
        /* an unnamed bit-field takes no initializer */
        if (type_is_bitfield(&object->type) &&
            (object->member_designator == NULL || object->member_designator[0] == '\0'))
        {
            return;
        }

        if (!(*first))
            ss_fprintf(ss, ",");
        *first = false;

        if (object->p_init_expression)
        {
            if (object_has_constant_value(&object->p_init_expression->object))
            {
                if (type_is_bool(&object->type))
                {
                    /* bool is lowered to unsigned char, which would keep the low byte: "bool b = 256" is 1 */
                    ss_fprintf(ss, "%s", object_is_true(&object->p_init_expression->object) ? "1" : "0");
                }
                else if (codegen_bitint_conversion_needs_wrap(ctx, &object->type) &&
                         codegen_emit_bitint_wrap_constant(ctx, ss, &object->type, &object->p_init_expression->object))
                {
                    /* the value wrapped to the width of the _BitInt */
                }
                else
                {
                    /* folded int-to-pointer casts need the cast back */
                    if (type_is_pointer(&object->type) &&
                        !object_is_zero(&object->p_init_expression->object))
                    {
                        ss_fprintf(ss, "(void*)");
                    }
                    object_print_value(&ctx->options.platform, ss, &object->p_init_expression->object);
                }
            }
            else if (object->p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
            {
                //literals also can be used in c89 initializers
                il_print_string(object->p_init_expression->first_token, object->p_init_expression->last_token, ss);
            }
            else
            {
                /*
                  pointer to function, or pointer to file scope objects can be used
                */
                codegen_visit_expression(ctx, ss, object->p_init_expression);
            }
        }
        else
        {
            ss_fprintf(ss, "0");
        }
    }
}

static void assign_each_member_from_initialization(struct codegen_ctx* ctx,
                                                   struct osstream* ss,
                                                   struct object* object,
                                                   const char* declarator_name,
                                                   bool all,
                                                   bool initialize_objects_that_does_not_have_initializer)
{
    try
    {
        if (object_is_reference(object))
        {
            object = (struct object*)object_get_referenced(object);
        }

        if (object->members.head != NULL || type_is_array(&object->type))
        {
            if (type_is_union(&object->type) && object->members.head != NULL)
            {
                /* in C89, only the first member can be initialized */
                struct object* member = object->members.head;

                if (member->p_init_expression &&
                    object_has_constant_value(&member->p_init_expression->object) &&
                    !all)
                {
                    /* already initialized */
                }
                else if (object->p_init_expression)
                {
                    /*
                        The initializer targets the UNION AS A WHOLE via a plain
                        expression -- e.g. `.value = v.value`, copying another
                        union variable, as opposed to a per-member designator
                        like `.value = {.i = 5}`. In that case none of the
                        individual members (.u/.i/.p) carry a p_init_expression
                        of their own, so the loop below would find nothing and
                        (when `all` is set) zero every member, silently
                        discarding the real value. Emit a direct whole-union
                        assignment from the source expression instead.
                    */
                    print_identation_core(ss, ctx->indentation);
                    ss_fprintf(ss, "%s", declarator_name);
                    codegen_print_designator(ss, object, NULL);
                    ss_fprintf(ss, " = ");
                    struct osstream local = { 0 };
                    codegen_visit_expression(ctx, &local, object->p_init_expression);
                    ss_fprintf(ss, "%s", empty_if_null(local.c_str));
                    ss_fprintf(ss, ";\n");
                    ss_close(&local);
                }
                else
                {
                    /*
                       Only one member of a union is initialized: the one with
                       an initializer. A struct or array member has it in its
                       own members ("union { struct { char lo, hi; }; short w; }
                       u = { 1, 2 }").
                    */
                    struct object* p_initialized = NULL;
                    while (member)
                    {
                        if (codegen_object_first_initializer(member) != NULL)
                        {
                            p_initialized = member;
                            break;
                        }
                        member = member->next;
                    }

                    const bool zero_fill = all && initialize_objects_that_does_not_have_initializer;

                    size_t union_size = 0;
                    size_t member_size = 0;
                    const bool sizes_ok =
                        type_get_sizeof(&object->type, &union_size, &ctx->options.platform) == SIZEOF_RESULT_OK &&
                        (p_initialized == NULL ||
                         type_get_sizeof(&p_initialized->type, &member_size, &ctx->options.platform) == SIZEOF_RESULT_OK);

                    if (zero_fill && sizes_ok && (p_initialized == NULL || member_size < union_size))
                    {
                        /* no member initialized, or one that does not cover the union: the bytes are zero */
                        struct osstream union_name = { 0 };
                        ss_fprintf(&union_name, "%s", declarator_name);
                        codegen_print_designator(&union_name, object, NULL);
                        if (union_name.c_str != NULL)
                            emmit_clear_declarator(ctx, ss, union_name.c_str, &object->type);
                        ss_close(&union_name);
                    }

                    if (p_initialized != NULL)
                    {
                        assign_each_member_from_initialization(ctx, ss, p_initialized, declarator_name, all,
                                                               initialize_objects_that_does_not_have_initializer);
                    }
                }
            }
            else
            {
                if (object->p_init_expression &&
                    object->p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL &&
                    type_is_array(&object->type))
                {
                    //char b[] = "abc";
                    emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                    print_identation_core(ss, ctx->indentation);
                    ss_fprintf(ss, "%s(%s", ctx->memcpy_function_name, declarator_name);
                    codegen_print_designator(ss, object, NULL);
                    ss_fprintf(ss, ", ");
                    struct osstream local = { 0 };
                    codegen_visit_expression(ctx, &local, object->p_init_expression);
                    size_t string_size = object->p_init_expression->object.type.array_num_elements;
                    const size_t array_size = object->type.array_num_elements;
                    if (array_size > 0 && string_size > array_size)
                        string_size = array_size; /* char a[3] = "abc": no terminator */
                    const size_t element_size = codegen_array_element_size(ctx, &object->type);
                    ss_fprintf(ss, "%s, %zu", empty_if_null(local.c_str), string_size * element_size);

                    ss_fprintf(ss, ");\n");
                    ss_close(&local);
                    ctx->memcpy_used = true;

                    /* the rest of the array is zero (6.7.9) */
                    if (array_size > string_size)
                    {
                        emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                        print_identation_core(ss, ctx->indentation);
                        /* the array decays to a pointer to its element: + counts elements */
                        ss_fprintf(ss, "%s(%s", ctx->memset_function_name, declarator_name);
                        codegen_print_designator(ss, object, NULL);
                        ss_fprintf(ss, " + %zu, 0, %zu);\n", string_size, (array_size - string_size) * element_size);
                        ctx->memset_used = true;
                    }
                }
                else if (object->p_init_expression)
                {
                    /*
                       struct A { int x, y; };
                       struct B { struct A a; };

                       int main(void)
                       {
                         struct A ia = { 1, 2 };
                         struct B b = { .a = ia, .a.y = 42 };
                       }
                    */
                    /*
                       only a plain identifier: "s.member" also has the declarator
                       of s, and copying from it would copy the wrong object
                    */
                    if (object->p_init_expression->expression_type == EXPR_PRIMARY_DECLARATOR &&
                        object->p_init_expression->declarator)
                    {
                        {
                            size_t sz2 = 0;
                            enum sizeof_result r = type_get_sizeof(&object->p_init_expression->object.type, &sz2, &ctx->options.platform);
                            if (r != SIZEOF_RESULT_OK) r = SIZEOF_RESULT_OK; //throw;

                            if (object->p_init_expression->declarator->name_opt == NULL)
                            {
                                throw;
                            }

                            emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                            print_identation_core(ss, ctx->indentation);
                            ss_fprintf(ss, "%s(&%s", ctx->memcpy_function_name, declarator_name);
                            codegen_print_designator(ss, object, NULL);
                            ss_fprintf(ss, ", &%s, %zu);\n",
                                       object->p_init_expression->declarator->name_opt->lexeme,
                                       sz2);

                            ctx->memcpy_used = true;
                        }
                    }
                    else if (type_is_struct_or_union(&object->type))
                    {
                        /*
                           struct V arr[2] = { make(1), cond ? a : b };
                           the initializer is a value, not an object that has
                           an address: it is assigned
                        */
                        emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                        print_identation_core(ss, ctx->indentation);
                        ss_fprintf(ss, "%s", declarator_name);
                        codegen_print_designator(ss, object, NULL);
                        ss_fprintf(ss, " = ");
                        struct osstream local = { 0 };
                        codegen_visit_expression(ctx, &local, object->p_init_expression);
                        ss_fprintf(ss, "%s;\n", empty_if_null(local.c_str));
                        ss_close(&local);
                    }
                    else
                    {
                        emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                        print_identation_core(ss, ctx->indentation);
                        ss_fprintf(ss, "%s(&%s", ctx->memcpy_function_name, declarator_name);
                        codegen_print_designator(ss, object, NULL);
                        ss_fprintf(ss, ", ");
                        struct osstream local = { 0 };
                        codegen_visit_expression(ctx, &local, object->p_init_expression);
                        size_t sz = 0;
                        type_get_sizeof(&object->type, &sz, &ctx->options.platform);
                        ss_fprintf(ss, "&%s, %zu", empty_if_null(local.c_str), sz);

                        ss_fprintf(ss, ");\n");
                        ss_close(&local);
                        ctx->memcpy_used = true;
                    }
                    struct object* member = object->members.head;
                    while (member)
                    {
                        assign_each_member_from_initialization(ctx, ss, member, declarator_name, all, false);
                        member = member->next;
                    }
                }
                else
                {
                    if (all && initialize_objects_that_does_not_have_initializer &&
                        type_is_array(&object->type) &&
                        object->members.count < object->type.array_num_elements)
                    {
                        /* elements that were not set are not stored: clear the array, then set them */
                        struct osstream array_name = { 0 };
                        ss_fprintf(&array_name, "%s", declarator_name);
                        codegen_print_designator(&array_name, object, NULL);
                        if (array_name.c_str != NULL)
                            emmit_clear_declarator(ctx, ss, array_name.c_str, &object->type);
                        ss_close(&array_name);
                        initialize_objects_that_does_not_have_initializer = false;
                    }

                    struct object* member = object->members.head;
                    while (member)
                    {
                        assign_each_member_from_initialization(ctx, ss, member, declarator_name, all,
                                                               initialize_objects_that_does_not_have_initializer);
                        member = member->next;
                    }
                }
            }
        }
        else
        {
            /* an unnamed bit-field takes no initializer */
            if (type_is_bitfield(&object->type) &&
                (object->member_designator == NULL || object->member_designator[0] == '\0'))
            {
                return;
            }

            if (object->p_init_expression)
            {
                if (!all)
                {
                    if (object->p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
                    {
                        //skip
                    }
                    else if (!object_has_constant_value(&object->p_init_expression->object))
                    {
                        if (codegen_emit_bitfield_init_statement(ctx, ss, declarator_name, object, object->p_init_expression, false))
                            return;
                        emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                        print_identation_core(ss, ctx->indentation);
                        ss_fprintf(ss, "%s", declarator_name);
                        codegen_print_designator(ss, object, NULL);
                        ss_fprintf(ss, " = ");
                        struct osstream local = { 0 };
                        /* converted to the type of the member: a bool member gets 0 or 1 */
                        codegen_emit_converted_expression(ctx, &local, &object->type, object->p_init_expression);
                        ss_fprintf(ss, "%s", empty_if_null(local.c_str));
                        ss_fprintf(ss, ";\n");
                        ss_close(&local);
                    }
                }
                else
                {
                    if (codegen_emit_bitfield_init_statement(ctx, ss, declarator_name, object, object->p_init_expression,
                        initialize_objects_that_does_not_have_initializer))
                        return;
                    emit_line_directive(ctx, ss, object->p_init_expression->first_token);
                    print_identation_core(ss, ctx->indentation);
                    ss_fprintf(ss, "%s", declarator_name);
                    codegen_print_designator(ss, object, NULL);
                    ss_fprintf(ss, " = ");
                    struct osstream local = { 0 };
                    /* converted to the type of the member: a bool member gets 0 or 1 */
                    codegen_emit_converted_expression(ctx, &local, &object->type, object->p_init_expression);
                    ss_fprintf(ss, "%s", empty_if_null(local.c_str));
                    ss_fprintf(ss, ";\n");
                    ss_close(&local);
                }
            }
            else if (all)
            {
                if (initialize_objects_that_does_not_have_initializer &&
                    !codegen_emit_bitfield_init_statement(ctx, ss, declarator_name, object, NULL, true))
                {
                    emit_line_directive(ctx, ss, ctx->p_init_token);
                    print_identation_core(ss, ctx->indentation);
                    ss_fprintf(ss, "%s", declarator_name);
                    codegen_print_designator(ss, object, NULL);
                    ss_fprintf(ss, " = 0;\n");
                }
            }
        }
    }
    catch
    {
    }
}

static void print_initializer(struct codegen_ctx* ctx,
                              struct osstream* oss,
                              struct init_declarator* p_init_declarator,
                              bool bstatic)
{
    assert(p_init_declarator->initializer != NULL);

    /*
      NULL is emitted as the variable "static void* NULL = 0;": it is not a
      constant expression, so it cannot be in the initializer of a static object.
    */
    const bool saved_define_nullptr = ctx->define_nullptr;
    if (!ctx->is_local || bstatic)
        ctx->define_nullptr = false;

    const struct token* p_old_init_token = ctx->p_init_token;
    ctx->p_init_token = p_init_declarator->p_declarator->first_token_opt;

    try
    {
        if (p_init_declarator->p_declarator->name_opt == NULL) throw;

        const bool is_local = ctx->is_local;

        if (p_init_declarator->initializer->assignment_expression) //lint 33 33 33 33 33 33 assert line 7193
        {
            const char* source_name = "";
            if (p_init_declarator->initializer->assignment_expression->declarator &&
                p_init_declarator->initializer->assignment_expression->declarator->name_opt) //lint 33 assert line 7193
            {
                source_name = p_init_declarator->initializer->assignment_expression->declarator->name_opt->lexeme; //lint 33 assert line 7193
            }

            if (is_local && !bstatic)
            {
                if (p_init_declarator->initializer->assignment_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL &&
                    type_is_array(&p_init_declarator->p_declarator->object.type))
                {
                    /*
                      char s[] = "abc";
                    */
                    emit_line_directive(ctx, oss, p_init_declarator->initializer->assignment_expression->first_token); //lint 33 assert line 7193
                    print_identation_core(oss, ctx->indentation);
                    ss_fprintf(oss, "%s(%s, ", ctx->memcpy_function_name, p_init_declarator->p_declarator->name_opt->lexeme);
                    struct osstream local = { 0 };
                    codegen_visit_expression(ctx, &local, p_init_declarator->initializer->assignment_expression); //lint 33 assert line 7193
                    /*
                      char s[10] = "abc": the literal has 4 bytes. Only these are
                      copied (the literal is not read past its end) and the
                      rest of the array is zeroed.
                    */
                    const size_t array_size = p_init_declarator->p_declarator->object.type.array_num_elements;
                    size_t literal_size = p_init_declarator->initializer->assignment_expression->object.type.array_num_elements;
                    if (literal_size == 0 || literal_size > array_size)
                        literal_size = array_size;
                    const size_t element_size = codegen_array_element_size(ctx, &p_init_declarator->p_declarator->object.type);
                    ss_fprintf(oss, "%s, %zu", empty_if_null(local.c_str), literal_size * element_size);

                    ss_fprintf(oss, ");\n");
                    ss_close(&local);
                    ctx->memcpy_used = true;

                    if (array_size > literal_size)
                    {
                        emit_line_directive(ctx, oss, p_init_declarator->initializer->assignment_expression->first_token); //lint 33 assert line 7193
                        print_identation_core(oss, ctx->indentation);
                        ss_fprintf(oss, "%s(%s + %zu, 0, %zu);\n",
                                   ctx->memset_function_name,
                                   p_init_declarator->p_declarator->name_opt->lexeme,
                                   literal_size,
                                   (array_size - literal_size) * element_size);
                        ctx->memset_used = true;
                    }
                }
                else
                {
                    bool done = false;
                    if (type_is_array(&p_init_declarator->p_declarator->object.type) &&
                        p_init_declarator->initializer->assignment_expression->expression_type == EXPR_PRIMARY_DECLARATOR) //lint 33 assert line 7193
                    {
                        /*
                        //extension
                        int main()
                        {
                            int a[2] = {1, 2};
                            int b[2] = a;
                        }
                        */
                        size_t sz2 = 0;
                        enum sizeof_result r = type_get_sizeof(&p_init_declarator->p_declarator->object.type, &sz2, &ctx->options.platform);
                        if (r != SIZEOF_RESULT_OK) throw;

                        emit_line_directive(ctx, oss, p_init_declarator->initializer->assignment_expression->first_token); //lint 33 assert line 7193
                        print_identation_core(oss, ctx->indentation);
                        ss_fprintf(oss, "%s(%s, %s, %zu);\n",
                                   ctx->memcpy_function_name,
                                   p_init_declarator->p_declarator->name_opt->lexeme,
                                   source_name,
                                   sz2);

                        ctx->memcpy_used = true;
                        done = true;
                    }

                    if (!done)
                    {
                        emit_line_directive(ctx, oss, p_init_declarator->initializer->first_token); //lint 33 assert line 7193
                        print_identation_core(oss, ctx->indentation);
                        ss_fprintf(oss, "%s%s = ", p_init_declarator->p_declarator->name_opt->lexeme, "");

                        if (type_is_vm(&p_init_declarator->p_declarator->object.type) &&
                            !type_is_pointer(&p_init_declarator->initializer->assignment_expression->object.type) &&
                            !expression_is_null_pointer_constant(p_init_declarator->initializer->assignment_expression)) //lint 33 assert line 7193
                        {
                            print_cast_array_to_vm(ctx, oss, &p_init_declarator->p_declarator->object.type);
                        }

                        codegen_emit_converted_expression(ctx, oss, &p_init_declarator->p_declarator->object.type, p_init_declarator->initializer->assignment_expression); //lint 33 assert line 7193
                        ss_fprintf(oss, ";\n");
                    }
                }
            }
            else
            {
                if ((type_is_struct_or_union(&p_init_declarator->p_declarator->object.type) ||
                    type_is_array(&p_init_declarator->p_declarator->object.type)) &&
                    p_init_declarator->initializer->assignment_expression->expression_type == EXPR_PRIMARY_DECLARATOR) //lint 33 33 assert line 7193
                {
                    /*
                     int main() {
                      constexpr struct X {int i,j; } x = {1, 2};
                      struct X x2  = x;
                    }
                    */
                    ss_fprintf(oss, " = {");
                    bool first = true;
                    assign_each_member_from_constexpr(
                        ctx,
                        oss,
                        &p_init_declarator->p_declarator->object, /* destination - drives structure traversal */
                        &p_init_declarator->initializer->assignment_expression->object, /* source      - provides the values        */
                        &first,
                        true);
                    ss_fprintf(oss, "};\n");

                    //we can use memcopy
                }
                else
                {
                    ss_fprintf(oss, " = "); //, p_init_declarator->p_declarator->name_opt->lexeme, "");
                    /* converted to the type of the object: "static bool b = 256" is 1 */
                    codegen_emit_converted_expression(ctx, oss, &p_init_declarator->p_declarator->object.type, p_init_declarator->initializer->assignment_expression); //lint 33 assert line 7193
                    ss_fprintf(oss, ";\n");
                }
            }
        }
        else
        {
            if (p_init_declarator->initializer->braced_initializer) //lint 33 assert line 7193
            {
                if (p_init_declarator->initializer->braced_initializer->initializer_list &&
                    p_init_declarator->initializer->braced_initializer->initializer_list->head) //lint 33 assert line 7193
                {
                    if (is_all_zero(&p_init_declarator->p_declarator->object))
                    {
                        if (is_local && !bstatic)
                        {
                            const char* name = p_init_declarator->p_declarator->name_opt ?
                                p_init_declarator->p_declarator->name_opt->lexeme : "";

                            emmit_clear_declarator(ctx,
                                                   oss,
                                                   name,
                                                   &p_init_declarator->p_declarator->object.type
                            );

                            /*better for small objects?*/

                            //assign_each_member_to_zero(ctx,
                            //    oss,
                            //    &p_init_declarator->p_declarator->object,
                            //    p_init_declarator->p_declarator->name_opt->lexeme,
                            //    p_init_declarator->p_declarator->first_token_opt
                            //);
                        }
                        else
                        {
                            ss_fprintf(oss, " = ");
                            ss_fprintf(oss, "{0};\n");
                        }
                    }
                    else
                    {

                        bool first = true;
                        if (!is_local || bstatic)
                        {
                            ss_fprintf(oss, " = ");
                            ss_fprintf(oss, "{");
                            object_print_initialization_list(ctx, oss, &p_init_declarator->p_declarator->object, &first, true);
                            ss_fprintf(oss, "}");
                            ss_fprintf(oss, ";\n");
                        }
                        else
                        {
                            const char* name =
                                p_init_declarator->p_declarator->name_opt ?
                                p_init_declarator->p_declarator->name_opt->lexeme : "";

                            size_t total_leaves = 0;
                            const size_t zero_leaves = count_zero_fill_leaves(
                                &p_init_declarator->p_declarator->object, &total_leaves);

                            if (total_leaves >= 4 && zero_leaves * 2 > total_leaves)
                            {
                                emmit_clear_declarator(ctx,
                                                       oss,
                                                       name,
                                                       &p_init_declarator->p_declarator->object.type
                                );
                                assign_each_member_from_initialization(ctx, oss, &p_init_declarator->p_declarator->object, name, true, false);
                            }
                            else
                            {
                                assign_each_member_from_initialization(ctx, oss, &p_init_declarator->p_declarator->object, name, true, true);
                            }
                        }
                    }
                }
                else
                {
                    if (is_local && !bstatic)
                    {
                        //memset()
                        const char* name =
                            p_init_declarator->p_declarator->name_opt ?
                            p_init_declarator->p_declarator->name_opt->lexeme : "";

                        emmit_clear_declarator(ctx,
                                               oss,
                                               name,
                                               &p_init_declarator->p_declarator->object.type
                        );
                        //assign_each_member_to_zero(ctx,
                        //      oss,
                        //      &p_init_declarator->p_declarator->object,
                        //       p_init_declarator->p_declarator->name_opt->lexeme,
                        //     p_init_declarator->p_declarator->first_token_opt
                        // );
                    }
                    else
                    {
                        ss_fprintf(oss, " = ");
                        ss_fprintf(oss, "{0};\n");
                    }
                }
            }
        }
    }
    catch
    {
        ctx->error = true;
    }
    ctx->define_nullptr = saved_define_nullptr; //restore
    ctx->p_init_token = p_old_init_token;
}

static void vm_emit_snapshot_decls(struct codegen_ctx* ctx,
                                   struct osstream* oss_body,
                                   const struct type* p_type)
{
    try
    {
        const struct type* it = p_type;
        while (it)
        {
            if (type_array_size_is_runtime(it))
            {
                bool already_declared = false;
                for (int i = 0; i < ctx->vm_snapshot_count; i++)
                {
                    if (ctx->vm_snapshot_ids[i] == it->vm_dim_id) //lint 33
                    {
                        already_declared = true;
                        break;
                    }
                }

                if (!already_declared)
                {
                    if (ctx->vm_snapshot_count == ctx->vm_snapshot_capacity)
                    {
                        int new_capacity = grow_int(ctx->vm_snapshot_capacity, 16, sizeof(int));
                        int* _Owner new_ids = NULL;
                        if (new_capacity != ctx->vm_snapshot_capacity)
                            new_ids = realloc(ctx->vm_snapshot_ids, sizeof(int) * new_capacity);
                        if (new_ids == NULL)
                        {
                            throw;
                        }
                        ctx->vm_snapshot_ids = new_ids; //lint 26 (realloc)
                        ctx->vm_snapshot_capacity = new_capacity;
                    }
                    ctx->vm_snapshot_ids[ctx->vm_snapshot_count] = it->vm_dim_id; //lint 33
                    ctx->vm_snapshot_count++;

                    char name[100] = { 0 };
                    snprintf(name, sizeof name, CAKE_PREFIX_VM "%d", it->vm_dim_id);

                    /* declaration hoisted to block top */
                    print_identation(ctx, &ctx->block_scope_declarators);

                    ss_fprintf(&ctx->block_scope_declarators, "%s %s;\n", ctx->size_t_type_name, name);

                    const struct expression* p_dim = it->p_array_num_elements_expression;
                    if (p_dim == NULL)
                    {
                        throw;
                    }
                    emit_line_directive(ctx, oss_body, p_dim->first_token);
                    /* assignment emitted as a statement in the body */
                    print_identation(ctx, oss_body);
                    ss_fprintf(oss_body, "%s = ", name);
                    codegen_visit_expression(ctx, oss_body, (struct expression*)p_dim);
                    ss_fprintf(oss_body, ";\n");
                }
                else
                {
                    /*Already there, happens with vm typedef*/
                    /*
                    int main(){
                        int n = 1;
                        typedef int (*T)[n];
                        n = 2;
                        T b;
                        T c;
                    }
                    */
                }
            }
            it = it->next;
        }
    }
    catch
    {
        ctx->error = true;
    }
}

static void codegen_visit_init_declarator_core(struct codegen_ctx* ctx,
                                               struct osstream* oss0,
                                               struct init_declarator* p_init_declarator,
                                               enum function_specifier_flags function_specifier_flags,
                                               enum storage_class_specifier_flags storage_class_specifier_flags)
{

    const bool is_function = type_is_function(&p_init_declarator->p_declarator->object.type);
    const bool is_inline = (function_specifier_flags & FUNCTION_SPECIFIER_INLINE);

    const bool is_block_scope = (storage_class_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE);
    const bool is_typedef = (storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF);
    const bool is_extern = (storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN);

    const bool is_function_body = p_init_declarator->p_declarator->function_body != NULL;

    if (is_typedef)
    {
        if (!type_is_vm(&p_init_declarator->p_declarator->object.type))
            return;
    }
    const bool is_static = (storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC);
    const bool is_auto = (storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO);

    /*
     int i;               | !is_extern !is_block_scope !is_is_inline !is_static !is_function !is_function_body   |  action = ACTION_DECLARE;
     {int i;           }  | !is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_DECLARE;
     extern void f() {}   |  is_extern !is_block_scope !is_inline !is_static  is_function  is_function_body   |  action = ACTION_DECLARE;
     void f() {}          | !is_extern !is_block_scope !is_inline !is_static  is_function  is_function_body   |  action = ACTION_DECLARE;
     static int i;        | !is_extern !is_block_scope !is_inline  is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     extern int i;        |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     void f();            |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     extern void f();     |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     inline void f();     |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     static void f();     |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     inline void f() {}   |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     static void f() {}   |  is_extern !is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {extern int i;    }  |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {void f();        }  |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {extern void f(); }  |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {static int i;    }  |                                                                                   |  action = ACTION_ON_DEMAND_;/rename
     {inline void f() {}} |  |                                                                                |  action = ACTION_ON_DEMAND_;/rename
     {static void f() {}} |                                                                                   |  action = ACTION_ON_DEMAND_;/rename
     {inline void f();  } |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {static void f();  } |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;
     {void f() {}       } |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  action = ACTION_ON_DEMAND_;/rename
     {extern void f() {}} |  is_extern  is_block_scope !is_inline !is_static !is_function !is_function_body   |  error
    */

    const bool is_constexpr = type_is_constexpr(&p_init_declarator->p_declarator->object.type);

    /* extern with initializer is a definition: it is generated even when not used here */
    const bool is_declaration_only = is_extern && p_init_declarator->initializer == NULL;

    if (!is_declaration_only && !is_block_scope && !is_inline && !is_static && !is_constexpr && !is_function && !is_function_body)
    {
        const char* name = p_init_declarator->p_declarator->name_opt ?
            p_init_declarator->p_declarator->name_opt->lexeme : "";

        /* already defined, with its initializer, on demand by a function emitted before it */
        struct map_entry* p_generated = hashmap_find(&ctx->file_scope_declarator_map, name);
        if (p_generated != NULL && p_generated->type == TAG_TYPE_NUMBER && p_generated->data.number == DECLARATOR_INITIALIZED)
        {
            return;
        }

        struct hash_item_set i = { 0 };
        i.number = DECLARATOR_GENERATED;
        hashmap_set(&ctx->file_scope_declarator_map, name, &i);

        struct osstream ss = { 0 };
        d_print_type(ctx, &ss, &p_init_declarator->p_declarator->object.type, name, true, false);

        ss_fprintf(oss0, "%s", empty_if_null(ss.c_str));

        if (p_init_declarator->initializer)
        {
            print_initializer(ctx, oss0, p_init_declarator, true);
        }
        else
            ss_fprintf(oss0, ";\n");

        ss_close(&ss);
        hash_item_set_destroy(&i);

        return;
    }
    else if (!is_extern && is_block_scope && !is_inline && !is_static && !is_function && !is_function_body)
    {
        const char* var_name =
            p_init_declarator->p_declarator->name_opt ?
            p_init_declarator->p_declarator->name_opt->lexeme : "";

        struct type* decl_type = &p_init_declarator->p_declarator->object.type;

        if (!is_typedef && declarator_is_folded_away(p_init_declarator->p_declarator))
        {
            return;
        }

        if (type_is_vm(decl_type))
        {
            vm_emit_snapshot_decls(ctx, oss0, decl_type);

            if (!is_typedef)
            {
                struct osstream ss = { 0 };
                print_identation(ctx, &ss);

                if (type_is_vla(decl_type))
                {
                    struct type t1 = get_array_item_type(decl_type);

                    while (type_is_array(&t1))
                    {
                        struct type t0;
                        t0 = get_array_item_type(&t1);
                        type_swap(&t0, &t1);
                        type_destroy(&t0);
                    }

                    struct type t2 = type_add_pointer(&t1);
                    d_print_type(ctx, &ss, &t2, var_name, false, false);
                    type_destroy(&t1);
                    type_destroy(&t2);
                    struct osstream ssz = { 0 };
                    vm_emit_sizeof_expr(ctx, &ssz, decl_type);

                    emit_line_directive(ctx, oss0, p_init_declarator->p_declarator->first_token_opt);
                    print_identation(ctx, oss0);
                    /* tcc alloca is a libtcc1 function: without a prototype it would return int */
                    if (ctx->options.platform.code_tcc_like_alloca_declaration && !ctx->alloca_declared)
                    {
                        ctx->alloca_declared = true;
                        /* same size_t as tcc's own declaration: unsigned long long on windows, unsigned long otherwise */
                        const char* size_t_name = ctx->options.platform.size_t_type == TYPE_UNSIGNED_LONG_LONG ? "unsigned long long" : "unsigned long";
                        ss_fprintf(&ctx->atomic_helpers_declarations, "void * alloca(%s);\n", size_t_name);
                    }
                    ss_fprintf(oss0, "%s = %s%s;\n", var_name, ctx->options.platform.code_alloca_spelling, empty_if_null(ssz.c_str));

                    if (p_init_declarator->initializer &&
                        p_init_declarator->initializer->braced_initializer &&
                        braced_initializer_is_empty(p_init_declarator->initializer->braced_initializer))
                    {
                        struct osstream sizeof_expression = { 0 };
                        vm_emit_sizeof_expr(ctx,
                                            &sizeof_expression,
                                            &p_init_declarator->p_declarator->object.type);
                        print_identation_core(oss0, ctx->indentation);
                        ss_fprintf(oss0, "%s(%s, 0, %s);\n",
                                   ctx->memset_function_name,
                                   var_name,
                                   empty_if_null(sizeof_expression.c_str));
                        ctx->memset_used = true;
                        ss_close(&sizeof_expression);
                    }
                    ss_close(&ssz);
                }
                else
                {
                    d_print_type(ctx, &ss, decl_type, var_name, false, false);
                }

                ss_fprintf(&ss, ";\n");
                ss_fprintf(&ctx->block_scope_declarators, "%s", empty_if_null(ss.c_str));
                ss_close(&ss);
            }

            /*
                3. Initializer (e.g. = malloc(sizeof *p) — sizeof rewritten).
                A VLA's only legal braced initializer is the empty one, and
                the alloca path above already emitted its memset; running
                print_initializer on it would try a compile-time sizeof of
                the VLA and fail.
            */
            if (p_init_declarator->initializer &&
                !(type_is_vla(decl_type) && p_init_declarator->initializer->braced_initializer))
            {
                print_initializer(ctx, oss0, p_init_declarator, false);
            }
        }
        else
        {
            /* ordinary block-scope variable */
            struct osstream ss = { 0 };
            d_print_type(ctx, &ss, decl_type, var_name, false, false);
            print_identation(ctx, &ctx->block_scope_declarators);
            ss_fprintf(&ctx->block_scope_declarators, "%s;\n", empty_if_null(ss.c_str));
            ss_close(&ss);

            if (p_init_declarator->initializer)
            {
                print_initializer(ctx, oss0, p_init_declarator, false);
            }
        }

        return;
    }
    else if (!is_block_scope && !is_inline && !is_static && is_function && is_function_body)
    {
        // extern void f() {} 
        //        void f() {} 
        //action = ACTION_DECLARE;
        struct osstream ss = { 0 };

        ss_fprintf(&ss, "\n");

        if (p_init_declarator->p_declarator->first_token_opt)
            emit_line_directive(ctx, &ss, p_init_declarator->p_declarator->first_token_opt);

        const char* var_name =
            p_init_declarator->p_declarator->name_opt ?
            p_init_declarator->p_declarator->name_opt->lexeme : "";

        d_print_type(ctx, &ss, &p_init_declarator->p_declarator->object.type, var_name, true, true);

        struct hash_item_set i = { 0 };
        i.number = DECLARATOR_GENERATED;
        hashmap_set(&ctx->file_scope_declarator_map, var_name, &i);

        ss_fprintf(&ss, "\n");
        codegen_visit_function_body(ctx, &ss, p_init_declarator->p_declarator);

        ss_fprintf(oss0, "%s", empty_if_null(ss.c_str));
        ss_close(&ss);
        hash_item_set_destroy(&i);
        return;
    }
    else if (!is_block_scope && is_static && !is_function && p_init_declarator->initializer && p_init_declarator->p_declarator->name_opt)
    {
        /* static used before this definition: the on demand copy has no initializer */
        const char* name = p_init_declarator->p_declarator->name_opt->lexeme;
        struct map_entry* p_generated = hashmap_find(&ctx->file_scope_declarator_map, name);
        if (p_generated != NULL && p_generated->type == TAG_TYPE_NUMBER && p_generated->data.number == DECLARATOR_GENERATED)
        {
            p_generated->data.number = DECLARATOR_INITIALIZED;

            struct osstream ss = { 0 };
            d_print_type(ctx, &ss, &p_init_declarator->p_declarator->object.type, name, true, false);
            ss_fprintf(oss0, "%s", empty_if_null(ss.c_str));
            print_initializer(ctx, oss0, p_init_declarator, true);
            ss_close(&ss);
        }
    }
    else
    {
        bool rename_declarator = false;
        if (!is_extern && is_block_scope && !is_inline && is_static && !is_function)
        {
            /* { static int i; } */
            rename_declarator = true;
        }
        else if (!is_inline && !is_static && !is_auto && is_function && !is_function_body)
        {
            /* void f(); */
        }
        else if (!is_extern && is_block_scope && is_function)
        {
            //{ inline void f();  }
            //{ auto   void f();  }
            //{ static void f();  }
            //{ inline void f() {} }
            //{ auto   void f() {} }
            //{ static void f() {} }

            rename_declarator = true;
        }

        if (rename_declarator &&
            !p_init_declarator->p_declarator->declarator_renamed)
        {
            rename_file_scope_declarator_if_necessary(ctx, p_init_declarator);
        }
    }
}

/*
  What the initializer of a block-scope declarator hoists (the assignments of
  its compound literals) is emitted right before the code of that declarator:

    int a = 1, *p = (int[]){ a };          the literal reads a, after "a = 1"
    for (int k = f((int[]){ 1, 2 }); ...)  the literal belongs to the block of the for
    if (int k = f(&(struct X){ n }); k)    the same for the init and the condition
*/
static void codegen_visit_init_declarator(struct codegen_ctx* ctx,
                                          struct osstream* oss,
                                          struct init_declarator* p_init_declarator,
                                          enum function_specifier_flags function_specifier_flags,
                                          enum storage_class_specifier_flags storage_class_specifier_flags)
{
    if (!ctx->is_local)
    {
        codegen_visit_init_declarator_core(ctx, oss, p_init_declarator, function_specifier_flags, storage_class_specifier_flags);
        return;
    }

    /* what was hoisted before this declarator stays for the statement that has it */
    struct osstream pending_before = { 0 };
    ss_swap(&pending_before, &ctx->add_this_before);

    struct osstream text = { 0 };
    codegen_visit_init_declarator_core(ctx, &text, p_init_declarator, function_specifier_flags, storage_class_specifier_flags);

    if (ctx->add_this_before.c_str != NULL)
        ss_fprintf(oss, "%s", ctx->add_this_before.c_str);

    if (text.c_str != NULL)
        ss_fprintf(oss, "%s", text.c_str);

    ss_swap(&pending_before, &ctx->add_this_before);
    ss_close(&pending_before);
    ss_close(&text);
}

static void codegen_visit_init_declarator_list(struct codegen_ctx* ctx,
                                               struct osstream* oss,
                                               struct init_declarator_list* p_init_declarator_list,
                                               enum function_specifier_flags function_specifier_flags,
                                               enum storage_class_specifier_flags storage_class_specifier_flags)
{
    struct init_declarator* p_init_declarator = p_init_declarator_list->head;

    while (p_init_declarator)
    {
        codegen_visit_init_declarator(ctx, oss, p_init_declarator, function_specifier_flags, storage_class_specifier_flags);
        p_init_declarator = p_init_declarator->next;
    }
}

static void codegen_visit_declaration(struct codegen_ctx* ctx, struct osstream* oss, struct declaration* p_declaration)
{

    if (p_declaration->pragma_declaration)
    {
        //does this targets requires us to keep some pragma?
    }

    if (p_declaration->static_assertion &&
        p_declaration->static_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT)
    {
        /*
            assert(cond [, "text"]) is not a function call: when the
            condition is false it calls the emitted handler with the file name,
            line number and message text. Whether any runtime code is generated
            at all is controlled by the -runtime-asserts flag; otherwise only
            the compile-time flow3 narrowing applies and nothing is emitted.
        */
        if (ctx->options.runtime_asserts)
        {
            struct osstream local = { 0 };
            print_identation(ctx, &local);
            codegen_emit_runtime_assert_expr(ctx, &local, p_declaration->static_assertion);
            ss_fprintf(oss, "%s;\n", empty_if_null(local.c_str));
            ss_close(&local);
        }
        return;
    }

    if (p_declaration->init_declarator_list.head)
    {
        assert(p_declaration->declaration_specifiers != NULL);

        enum storage_class_specifier_flags storage_class_specifier_flags =
            p_declaration->declaration_specifiers->storage_class_specifier_flags; //lint 33 assert line 7794

        enum function_specifier_flags function_specifier_flags =
            p_declaration->declaration_specifiers->function_specifier_flags; //lint 33 assert line 7794

        codegen_visit_init_declarator_list(ctx, oss, &p_declaration->init_declarator_list, function_specifier_flags, storage_class_specifier_flags);
    }
}

static void d_print_struct(struct codegen_ctx* ctx, struct osstream* ss, struct struct_or_union_specifier* p_struct_or_union_specifier)
{

    struct struct_or_union_specifier* p_complete =
        get_complete_struct_or_union_specifier2(p_struct_or_union_specifier);

    if (p_complete == NULL)
    {
        if (struct_or_union_specifier_is_union(p_struct_or_union_specifier))
        {
            ss_fprintf(ss, "\n");
            ss_fprintf(ss, "union %s;\n\n", p_struct_or_union_specifier->tag_name);
        }
        else
        {
            ss_fprintf(ss, "\n");
            ss_fprintf(ss, "struct %s;\n", p_struct_or_union_specifier->tag_name);
        }
        return;
    }

    if (p_complete && struct_or_union_specifier_is_short(p_complete))
    {
        /* abstract struct: only the members common to all listed structs */
        const int common_count = short_struct_common_member_count(p_complete, &ctx->options.platform);
        struct struct_or_union_specifier* p_first_struct = get_short_struct_first_struct(p_complete);

        ss_fprintf(ss, "\n");
        if (common_count > 0 && p_first_struct)
        {
            ss_fprintf(ss, "struct %s {\n", p_complete->tag_name);
            for (int i = 0; i < common_count; i++)
            {
                struct member_declarator* p_common = find_member_declarator_by_index(&p_first_struct->member_declaration_list, i);
                if (p_common && p_common->declarator)
                {
                    ss_fprintf(ss, IDENTATION_STR);
                    d_print_type(ctx, ss, &p_common->declarator->object.type,
                                 p_common->declarator->name_opt ? p_common->declarator->name_opt->lexeme : "", false, false);
                    ss_fprintf(ss, ";\n");
                }
            }
            ss_fprintf(ss, "};\n");
        }
        else
        {
            ss_fprintf(ss, "struct %s;\n", p_complete->tag_name);
        }
        return;
    }

    struct member_declaration* member_declaration =
        p_complete->member_declaration_list.head;

    ss_fprintf(ss, "\n");

    /*
        The layout cake computed assumed this pack value (see get_sizeof_struct);
        the host compiler must see the same one.
    */
    if (p_complete->pack_alignment > 0)
    {
        ss_fprintf(ss, "#pragma pack(push, %d)\n", p_complete->pack_alignment);
    }

    const bool msvc_target =
        ctx->options.platform.code_msvc_like_no_member_packed;

    /*
      The members are printed first: under -no-bitfields the tiles can be less
      aligned than the bitfields they replace (see codegen_bitfield_run), then
      the struct gets the alignment it had as an aligned attribute.
    */
    struct osstream body = { 0 };
    size_t host_align = 1;
    bool has_lowered_bitfield = false;
    bool tiles_printed = false;
    const bool is_union = struct_or_union_specifier_is_union(p_complete);

    int no_name_index = 0;

    while (member_declaration)
    {
        struct member_declarator* member_declarator = NULL;

        if (member_declaration->member_declarator_list_opt)
        {
            member_declarator = member_declaration->member_declarator_list_opt->head;

            while (member_declarator)
            {
                size_t run_start = 0, run_end = 0, run_cap = 0;
                if (ctx->options.no_bitfields &&
                    member_declarator->constant_expression &&
                    codegen_bitfield_run(ctx, p_complete, member_declarator, &run_start, &run_end, &run_cap))
                {
                    has_lowered_bitfield = true;
                    if (!tiles_printed)
                    {
                        const size_t largest = codegen_print_bitfield_tiles(ctx, &body, run_start, run_end, run_cap);
                        if (largest > host_align)
                            host_align = largest;
                        tiles_printed = true;
                    }
                }
                else if (member_declarator->declarator)
                {
                    if (!is_union)
                        tiles_printed = false;

                    if (ctx->options.no_bitfields)
                    {
                        size_t align = member_declarator->declarator->gcc_packed ? 1 :
                            type_get_alignof(&member_declarator->declarator->object.type, &ctx->options.platform);
                        if (p_complete->pack_alignment > 0 && align > p_complete->pack_alignment)
                            align = p_complete->pack_alignment;
                        if (align > host_align)
                            host_align = align;
                    }

                    ss_fprintf(&body, IDENTATION_STR);

                    if (!ctx->options.platform.code_flexible_array_member &&
                        type_is_array(&member_declarator->declarator->object.type) &&
                        member_declarator->declarator->object.type.array_num_elements == 0)
                    {
                        //Flexible array members - we print as [1] instead
                        // of [0] or []
                        //sizeof is not used in generated code, so this will not cause
                        //problems
                        member_declarator->declarator->object.type.array_num_elements = 1;
                        const char* name =
                            member_declarator->declarator->name_opt ?
                            member_declarator->declarator->name_opt->lexeme : "";

                        d_print_type(ctx, &body, &member_declarator->declarator->object.type, name, false, false);

                        member_declarator->declarator->object.type.array_num_elements = 0; //restore
                    }
                    else
                    {
                        /* unnamed bitfields are allowed */
                        const char* name =
                            member_declarator->declarator->name_opt ?
                            member_declarator->declarator->name_opt->lexeme : "";

                        d_print_type(ctx,
                                     &body,
                                     &member_declarator->declarator->object.type,
                                     name,
                                     false, false);

                        /*
                            __attribute__((packed)) on one member: alignment 1 for
                            it alone. MSVC has no per-member spelling; there the
                            whole struct would need #pragma pack.
                        */
                        if (member_declarator->declarator->gcc_packed && !msvc_target)
                        {
                            ss_fprintf(&body, " __attribute__((packed))");
                        }
                    }

                    if (member_declarator->constant_expression)
                    {
                        ss_fprintf(&body, " : ");
                        object_print_value(&ctx->options.platform, &body, &member_declarator->constant_expression->object);
                    }

                    ss_fprintf(&body, ";\n");
                }
                member_declarator = member_declarator->next;
            }
        }
        else if (member_declaration->specifier_qualifier_list != NULL)
        {
            if (member_declaration->specifier_qualifier_list->struct_or_union_specifier)
            {
                if (!is_union)
                    tiles_printed = false;

                struct type t = { 0 };
                t.category = TYPE_CATEGORY_ITSELF;
                t.struct_or_union_specifier = member_declaration->specifier_qualifier_list->struct_or_union_specifier;
                t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;

                if (ctx->options.no_bitfields)
                {
                    size_t align = type_get_alignof(&t, &ctx->options.platform);
                    if (p_complete->pack_alignment > 0 && align > p_complete->pack_alignment)
                        align = p_complete->pack_alignment;
                    if (align > host_align)
                        host_align = align;
                }

                char name[100] = { 0 };
                snprintf(name, sizeof name, CAKE_PREFIX_MEMBER "%d", no_name_index++);
                ss_fprintf(&body, IDENTATION_STR);
                d_print_type(ctx, &body, &t, name, false, false);
                ss_fprintf(&body, ";\n");
                type_destroy(&t);
            }
        }

        member_declaration = member_declaration->next;
    }

    int aligned = p_complete->aligned_attribute;
    if (has_lowered_bitfield)
    {
        struct type struct_type = codegen_make_struct_type(p_complete);
        const size_t struct_align = type_get_alignof(&struct_type, &ctx->options.platform);
        type_destroy(&struct_type);
        if (struct_align > host_align && (int)struct_align > aligned)
            aligned = (int)struct_align;
    }

    /*
        __attribute__((aligned(n))) on the struct: MSVC spells it
        __declspec(align(n)) and wants it before the keyword.
    */
    if (aligned > 0 && msvc_target)
    {
        ss_fprintf(ss, "__declspec(align(%d)) ", aligned);
    }

    ss_fprintf(ss, is_union ? "union " : "struct ");

    if (aligned > 0 && !msvc_target)
    {
        ss_fprintf(ss, "__attribute__((aligned(%d))) ", aligned);
    }

    ss_fprintf(ss, "%s", p_complete->tag_name);

    if (p_complete->member_declaration_list.head)
    {
        ss_fprintf(ss, " {\n");
        if (body.c_str)
            ss_fprintf(ss, "%s", body.c_str);
        ss_fprintf(ss, "};\n");
    }
    else
        ss_fprintf(ss, ";\n");

    ss_close(&body);

    if (p_complete->pack_alignment > 0)
    {
        ss_fprintf(ss, "#pragma pack(pop)\n");
    }
}

void d_print_structs(struct codegen_ctx* ctx, struct osstream* ss, struct struct_entry* p_struct_entry)
{
    if (p_struct_entry->definition_was_printed)
        return;
    /*
       We print the structs we depend on before
    */
    for (int i = 0; i < p_struct_entry->hard_dependencies.size; i++)
    {
        struct struct_entry* p_struct_entry_item = p_struct_entry->hard_dependencies.data[i]; //lint 33
        d_print_structs(ctx, ss, p_struct_entry_item);
    }

    /*
       Then we print the struct we need only declaration in case the definition is not printed yet.
    */
    for (int i = 0; i < p_struct_entry->soft_dependencies.size; i++)
    {
        struct struct_entry* p_struct_entry_item = p_struct_entry->soft_dependencies.data[i]; //lint 33
        if (!p_struct_entry_item->definition_was_printed &&
            !p_struct_entry_item->declaration_was_printed)
        {
            ss_fprintf(ss, "\n");
            p_struct_entry_item->declaration_was_printed = true;
            if (struct_or_union_specifier_is_union(p_struct_entry_item->p_struct_or_union_specifier))
            {
                ss_fprintf(ss, "union %s;\n", p_struct_entry_item->p_struct_or_union_specifier->tag_name);
            }
            else
            {
                ss_fprintf(ss, "struct %s;\n", p_struct_entry_item->p_struct_or_union_specifier->tag_name);
            }
        }
    }

    if (!p_struct_entry->definition_was_printed)
    {
        p_struct_entry->definition_was_printed = true;
        struct osstream local = { 0 };
        d_print_struct(ctx, &local, p_struct_entry->p_struct_or_union_specifier);
        if (local.c_str)
            ss_fprintf(ss, "%s", local.c_str);
        ss_close(&local);
    }
}

//////////

static int parse_line_directive(const char* src,
                                int* line_num,
                                const char** filename,
                                size_t* fname_len)
{
    const char* p = src;

    while (*p == ' ' || *p == '\t') p++;
    if (*p != '#') return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "line", 4) != 0) return 0;
    p += 4;
    if (!isspace((unsigned char)*p)) return 0;
    while (*p == ' ' || *p == '\t') p++;
    if (!isdigit((unsigned char)*p)) return 0;

    *line_num = 0;
    while (isdigit((unsigned char)*p))
    {
        *line_num = *line_num * 10 + (*p++ - '0');
    }

    while (*p == ' ' || *p == '\t') p++;

    if (*p == '"')
    {
        *filename = p;
        p++;
        while (*p && *p != '"' && *p != '\n') p++;
        if (*p == '"') p++;
        *fname_len = (size_t)(p - *filename);
    }
    else
    {
        *filename = NULL;
        *fname_len = 0;
    }

    return 1;
}

/* Cleans #line directives in-place. Returns the new length. */
size_t clean_line_directives(char* buf)
{
    char* r = buf;
    char* w = buf;

    char current_file[512] = "";
    int expected_line = 1;
#if defined(__CATALINA__)
    int first_line = 1; /* per call: each output buffer starts fresh */
#endif

    while (*r)
    {
        char* line_start = r;
        while (*r && *r != '\n') r++;
        size_t line_len = (size_t)(r - line_start);
        if (*r == '\n') r++;

        int dir_line_num = 0;
        const char* dir_fname = NULL;
        size_t dir_fname_len = 0;

        char saved = line_start[line_len];
        line_start[line_len] = '\0';

        if (parse_line_directive(line_start, &dir_line_num, &dir_fname, &dir_fname_len))
        {
            line_start[line_len] = saved;

            char new_file[512] = "";
            if (dir_fname && dir_fname_len >= 2)
            {
                size_t nlen = dir_fname_len - 2;
                if (nlen >= sizeof(new_file)) nlen = sizeof(new_file) - 1;
                memcpy(new_file, &dir_fname[1], nlen);
                new_file[nlen] = '\0';
#if defined(__CATALINA__) && (defined(_WIN32) || defined(_WIN64))
                // Catalina doesn't understand normalized paths on Windows
                // so denormalize it
                for (size_t i = 0; i < nlen; i++)
                {
                    if (new_file[i] == '/')
                    {
                        new_file[i] = '\\';
                    }
                }
#endif
            }

            int line_needed = (dir_line_num != expected_line);
            int file_needed = (dir_fname != NULL && strcmp(new_file, current_file) != 0);

#if defined(__CATALINA__)
            // Catalina automatically includes a #line with the file name
            // as the first line (in order to make builtins like alloca()
            // work correctly - see compile.h) so don't add the file name
            // in the first #line (but remember the file name!)
            if (first_line)
            {
                if (file_needed)
                {
                    strncpy(current_file, new_file, sizeof(current_file) - 1);
                }
                file_needed = 0;
                first_line = 0;
            }
#endif

            if (line_needed || file_needed)
            {
                char directive[600] = { 0 };
                size_t dlen;
                if (file_needed)
                {
                    dlen = snprintf(directive, sizeof(directive),
                                    "#line %d \"%s\"\n", dir_line_num, new_file);
                    strcpy(current_file, new_file); /* same size, new_file is always ended */
                }
                else
                {
                    dlen = snprintf(directive, sizeof(directive),
                                    "#line %d\n", dir_line_num);
                }
                memmove(w, directive, dlen);
                w += dlen;
            }

            expected_line = dir_line_num;
        }
        else
        {
            line_start[line_len] = saved;
            if (w != line_start)
                memmove(w, line_start, line_len);
            w += line_len;
            *w++ = '\n';
            expected_line++;
        }
    }

    *w = '\0';
    return (size_t)(w - buf);
}

int codegen_visit(struct codegen_ctx* ctx, struct osstream* oss)
{
    struct osstream declarations = { 0 };
    try
    {
        ctx->print_qualifiers = false; //TODO not ready yet..

        if (ctx->options.dont_generate_time_stamp)
        {
            ss_fprintf(oss, "/* Cake " CAKE_VERSION " %s */\n",
                       ctx->options.platform.name);
        }
        else
        {
            char timestamp[64] = "unknown";
            time_t now = time(NULL);
            struct tm* tm_info = localtime(&now);
            if (tm_info != NULL)
            {
                strftime(timestamp, sizeof timestamp, "%Y-%m-%d %H:%M:%S", tm_info);
            }

            ss_fprintf(oss, "/* Cake " CAKE_VERSION " %s %s */\n",
                       ctx->options.platform.name,
                       timestamp);
        }

#if defined(__CATALINA__)
        if (ctx->options.line_directives)
        {
            const struct token* tail = ctx->p_ast->token_list.tail;
            if (tail && tail->token_origin)
                ss_fprintf(oss, "#line 1 \"%s\"\n", tail->token_origin->lexeme);
        }
#endif

        ctx->indentation = 0;

        generate_file_scope_new_name(ctx, CAKE_PREFIX "memcpy", sizeof ctx->memcpy_function_name, ctx->memcpy_function_name);
        generate_file_scope_new_name(ctx, CAKE_PREFIX "memset", sizeof ctx->memset_function_name, ctx->memset_function_name);
        generate_file_scope_new_name(ctx, CAKE_PREFIX "assert_failed", sizeof ctx->runtime_assert_function_name, ctx->runtime_assert_function_name);
        generate_file_scope_new_name(ctx, CAKE_PREFIX "atomic_lock", sizeof ctx->atomic_lock_name, ctx->atomic_lock_name);

        {
            struct osstream local = { 0 };
            bool first = true;
            print_type_specifier_flags(&local,
                                       &first,
                                       object_type_to_type_specifier(ctx->options.platform.size_t_type),
                                       0);
            snprintf(ctx->size_t_type_name, sizeof ctx->size_t_type_name, "%s", empty_if_null(local.c_str));

            ss_close(&local);
        }

        struct declaration* p_declaration = ctx->p_ast->declaration_list.head;
        while (p_declaration)
        {
            ss_clear(&ctx->add_this_after_external_decl);
            ss_clear(&ctx->add_this_before_external_decl);

            struct osstream declaration = { 0 };
            codegen_visit_declaration(ctx, &declaration, p_declaration);

            if (ctx->add_this_before.size > 0)
            {
                ss_fprintf(oss, "%s", ctx->add_this_before.c_str);
                ss_clear(&ctx->add_this_before);

            }

            if (ctx->add_this_before_external_decl.size > 0)
            {
                ss_fprintf(&declarations, "\n%s", ctx->add_this_before_external_decl.c_str);
                ss_clear(&ctx->add_this_before_external_decl);
            }

            if (declaration.size > 0)
                ss_fprintf(&declarations, "%s", declaration.c_str);

            if (ctx->add_this_after_external_decl.c_str)
                ss_fprintf(&declarations, "%s", ctx->add_this_after_external_decl.c_str);

            ss_close(&declaration);

            /*
                A nested codegen function flagged an unrecoverable error: stop
                generating and unwind to codegen_visit's catch.
            */
            if (ctx->error)
                throw;

            p_declaration = p_declaration->next;
        }

        for (int i = 0; i < ctx->structs_map.capacity; i++)
        {
            struct map_entry* entry = ctx->structs_map.table[i]; //lint 33
            while (entry)
            {
                assert(entry->data.p_struct_entry != NULL);
                d_print_structs(ctx, oss, entry->data.p_struct_entry); //lint 35
                if (ctx->error)
                    throw;
                entry = entry->next;
            }
        }
        //ss_fprintf(oss, "\n");

        if (ctx->atomic_helpers_declarations.c_str)
        {
            ss_fprintf(oss, "\n%s", ctx->atomic_helpers_declarations.c_str);
        }

        if (ctx->define_nullptr && ctx->null_pointer_constant_used)
        {
            ss_fprintf(oss, "\n");
            ss_fprintf(oss, "static void* NULL = 0;\n");
        }

        if (ctx->memcpy_used || ctx->memset_used)
        {
            ss_fprintf(oss, "\n");
        }

        if (ctx->memcpy_used)
        {
            ss_fprintf(oss,
                       "static void* %s(void * dest, const void * src, %s n);\n", ctx->memcpy_function_name, ctx->size_t_type_name);
        }

        if (ctx->memset_used)
        {
            ss_fprintf(oss,
                       "static void * %s(void *dest, int ch, %s count);\n", ctx->memset_function_name, ctx->size_t_type_name);
        }

        if (ctx->runtime_assert_used)
        {
            ss_fprintf(oss,
                       "static void %s(char * file, int line, char * text);\n",
                       ctx->runtime_assert_function_name);
        }

        if (ctx->assert_fail_used)
        {
            ss_fprintf(oss,
                       "static void __assert_fail(char * assertion, char * file, unsigned int line, char * function);\n");
        }

        if (ctx->assert_rtn_used)
        {
            ss_fprintf(oss,
                       "static void __assert_rtn(char * function, char * file, int line, char * message);\n");
        }

        if (declarations.c_str)
        {
            ss_fprintf(oss, "%s", declarations.c_str);
        }

        if (ctx->memset_used)
        {
            ss_fprintf(oss, "\n");
            ss_fprintf(oss,
                       "static void * %s(void *ptr, int value, %s count)\n"
                "{\n"
                "    unsigned char *p;\n"
                "    unsigned char v;\n"
                "\n"
                "    p = (unsigned char *) ptr;\n"
                "    v = (unsigned char) value;\n"
                "    while (count--)\n"
                "    {\n"
                "        *p++ = v;\n"
                "    }\n"
                "\n"
                "    return ptr;\n"
                "}\n",
                       ctx->memset_function_name,
                       ctx->size_t_type_name);
        }

        if (ctx->memcpy_used)
        {
            ss_fprintf(oss, "\n");
            ss_fprintf(oss,
                       "static void* %s(void * dest, const void * src, %s n)\n"
                "{\n"
                "    char *csrc;\n"
                "    char *cdest;\n"
                "    %s i; \n"
                "\n"
                "    csrc = (char *)src;\n"
                "    cdest = (char *)dest;\n"
                "    for (i = 0; i < n; i++)\n"
                "    {\n"
                "       cdest[i] = csrc[i]; \n"
                "    }\n"
                "    return dest;\n"
                "}\n\n",
                       ctx->memcpy_function_name,
                       ctx->size_t_type_name,
                       ctx->size_t_type_name);
        }

        if (ctx->atomic_helpers_text.c_str)
        {
            ss_fprintf(oss, "\n%s", ctx->atomic_helpers_text.c_str);
        }

        if (ctx->runtime_assert_used)
        {
            /*
                Handler emitted for _Assert (like the memcpy helper): the real
                function invoked on failure, receiving the file name, line number and
                message text. Left empty for now -- the actual behaviour (report /
                abort / trap) is compiler/platform specific and filled in later.
            */
            ss_fprintf(oss, "\n");
            ss_fprintf(oss,
                       "static void %s(char * file, int line, char * text)\n"
                "{\n"
                "}\n\n",
                       ctx->runtime_assert_function_name);
        }

        if (ctx->assert_fail_used)
        {
            /*
                Stub for __assert_fail (glibc's assert() failure handler), same
                idea as the runtime_assert_failed handler above: left empty for
                now, filled in later with the real report/abort behaviour.
            */
            ss_fprintf(oss, "\n");
            ss_fprintf(oss,
                       "static void __assert_fail(char * assertion, char * file, unsigned int line, char * function)\n"
                "{\n"
                "}\n\n");
        }

        if (ctx->assert_rtn_used)
        {
            /*
                Stub for __assert_rtn (macOS/Apple's assert() failure handler).
                Same idea as __assert_fail above.
            */
            ss_fprintf(oss, "\n");
            ss_fprintf(oss,
                       "static void __assert_rtn(char * function, char * file, int line, char * message)\n"
                "{\n"
                "}\n\n");
        }

        if (ctx->options.line_directives)
        {
            /*
                Because Cake inserts text out of order recursively, it is hard
                to produce minimal #line directives, so we perform an extra step
                to remove unnecessary ones.
            */
            if (oss->c_str)
                oss->size = (int)clean_line_directives(oss->c_str);
        }
    }
    catch
    {
        ctx->error = true;
    }

    ss_close(&declarations);
    return ctx->error ? 1 : 0;
}
