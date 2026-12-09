/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
 *  This visit generates a new and preprocessed C89 code from the AST
 */

#pragma once
#include "parser.h"
#include "cake_compat.h"
#include "osstream.h"
#include "hashmap.h"

struct codegen_ctx
{
    struct options options;
    int indentation;
    bool print_qualifiers;

    /*
       This counter is reset in each function
    */
    unsigned int cake_local_declarator_number;


    struct hash_map tag_names;
    struct hash_map structs_map;

    /*
    * Keeps track of the instantiated file scope declarators.
    * For instance, an static function that is used.
    */
    struct hash_map file_scope_declarator_map;

    /*
       Maps current instantiations.
       The key is the instantiation without the name.
       The value is the name of the instantiated function (that can be reused)
    */
    struct hash_map instantiated_function_literals;


    struct osstream block_scope_declarators;

    /*
       vm_dim_id of every `__cake_vmN` dimension snapshot declared in the C blocks
       currently open (innermost last). Block-opening code saves
       vm_snapshot_count and restores it when the block closes, so snapshots
       of enclosing blocks stay visible (a VM typedef used in a nested block
       must reuse the typedef's snapshot, not re-evaluate the dimension)
       while those of already-closed sibling blocks drop out.
    */
    int* _Owner vm_snapshot_ids;
    int vm_snapshot_count;
    int vm_snapshot_capacity;

    /* declaration or compound literal being initialized, for #line */
    const struct token* p_init_token;

    struct osstream add_this_before;
    struct osstream add_this_before_external_decl;
    struct osstream add_this_after_external_decl;
    bool is_local;

    bool memset_used;
    char memset_function_name[50];

    char size_t_type_name[50];

    bool memcpy_used;
    char memcpy_function_name[50];

    bool runtime_assert_used;
    char runtime_assert_function_name[50];

    char atomic_lock_name[50]; /* spin lock of the _Atomic helpers with no lock-free primitive */

    /*
        set when the user's code calls __assert_fail (e.g. via the glibc
        assert() macro) without providing its own definition, so codegen
        emits a stub -- same idea as the runtime_assert_failed handler above.
    */
    bool assert_fail_used;

    /*
        same as assert_fail_used, but for __assert_rtn (macOS/Apple's
        assert() failure function).
    */
    bool assert_rtn_used;


    bool define_nullptr;
    bool null_pointer_constant_used;

    bool address_of_argument;

    /* set by a parent that needs an _Atomic operand as an lvalue (&, =, op=, ++, --) instead of loading it */
    bool atomic_lvalue;

    /* set by a parent that already prints ( ) around the expression, as in if (...) */
    bool parenthesis_not_needed;

    /* static helpers for _Atomic operations; the key is operation and types, the value is the helper name */
    struct hash_map atomic_helpers;
    struct osstream atomic_helpers_text;
    struct osstream atomic_helpers_declarations;
    bool atomic_helpers_msvc_declared;
    bool alloca_declared;

    /*
    * Points to the function we're in. Or null in file scope.
    */
    const struct declarator* p_current_function_opt;

    struct break_reference
    {
        struct selection_statement* p_selection_statement;
        struct iteration_statement* p_iteration_statement;
        bool end_label_used;
    } break_reference;

    char func_variable_name[220]; /* __func__ variable of the current function, empty until its first use */
    struct try_statement* p_current_try_statement;

    struct ast* _Notnull p_ast;
    
    bool error;

    /* where codegen_error reports; NULL keeps only the ctx->error flag */
    struct report* p_report;
};

/* Reports a construct the target cannot express and sets ctx->error. */
void codegen_error(struct codegen_ctx* ctx, const struct token* _Opt p_token, const char* fmt, ...);

/* Returns 0 on success, non-zero if code generation failed (ctx->error). */
int codegen_visit(struct codegen_ctx* ctx, struct osstream* oss);
void codegen_visit_ctx_destroy(_Dtor struct codegen_ctx* ctx);


