
#pragma safety enable


#include "cake_compat.h"
#include <stdlib.h>
#include <assert.h>
#include <string.h>
#include "flow.h"
#include "error.h"
#include "expressions.h"
#include <ctype.h>
#include <stdlib.h>
#include <stdint.h>
#include <limits.h>
#include <errno.h>
#include "console.h"
#include <stdio.h>
#include "osstream.h"

/*
    flow reaches the object an expression stands for through its REF alternatives
    (flow_branch_search_up); p_ref is a parse-time link that is NULL or a
    placeholder for *p, p->x and p[i]. Using it in this file is a build error.
*/
#define object_get_referenced(p_object) object_get_referenced_is_not_used_in_flow_c(p_object)

#define FLOW_PARAMETER_OBJECT_INIT_MAX_DEPTH 6

struct flow_true_false_branches
{
    struct flow_branch* p_true;
    struct flow_branch* p_false;
};
 
static void flow_check_dianostic_suppression(struct flow_ctx* ctx, const struct token* p_token);
static void flow_stop_out_of_memory(struct flow_ctx* ctx);
static struct flow_key_alternatives* flow_ctx_find_add(struct flow_ctx* ctx, struct flow_branch* _Opt m, const struct object* obj);


static struct flow_true_false_branches flow_visit_expression(struct flow_ctx* ctx, struct expression* _Opt p_expression);
static void object_static_debug_collect(struct flow_ctx* ctx, const struct object* p_object, struct flow_debug_filter* p_filter, int depth);

static void flow_check_object_at_exit(struct flow_ctx* ctx, const struct type* p_type, const struct object* p_obj, const struct marker* marker, const struct token* p_exit_token, bool in_view, const char* _Opt p_root_name_opt, bool root_is_pointer);
static void flow_check_write_qualified_params_at_exit(struct flow_ctx* ctx, const struct marker* marker, const struct token* p_exit_token);
static void flow_check_exiting_objects(struct flow_ctx* ctx, const struct expression* _Opt p_return_expression, const struct marker* marker);
static void flow_check_discarding_owner_before_overwrite(struct flow_ctx* ctx, const struct expression* p_expression_dest, const struct object* _Opt p_object_dest, const struct marker* marker);
static void flow_seed_member_default(struct flow_ctx* ctx, const struct object* _Opt member_obj, const struct expression* _Opt p_member_expression, const struct token* _Opt p_token);

/* p_object now holds exactly one SIGNED value, set here. False when out of memory. */
static bool flow_set_object_signed(struct flow_ctx* ctx,
                                   const struct object* p_object,
                                   long long value,
                                   enum flow_relation relation,
                                   const struct token* _Opt p_token)
{
    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
    if (e == NULL)
        return false;
    flow_alternatives_clear(&e->alternatives);
    struct flow_alternative a =
    {
        .value_kind = FLOW_VALUE_KIND_SIGNED,
        .value = {.i = value},
        .value_relation = relation,
        .imaginary = FLOW_IMAGINARY_NONE,
        .p_origin_map = ctx->p_current_flow_branch,
        .p_origin_token = p_token
    };
    if (flow_alternatives_add(&e->alternatives, &a) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }
    return true;
}

enum init_type
{
    INIT_PARAMETER,
    INIT_RETURN,
    INIT_OBJ
};

static void flow_check_object_init_assigment(struct flow_ctx* ctx,
                                             const struct expression* p_expression,
                                             const struct object* _Opt p_object_dest, /* uninitialized alawys */
                                             const struct object* _Opt p_object_src,
                                             enum init_type init_type,
                                             bool dest_is_dtor,
                                             bool dest_is_view);

static void flow_branch_derive_implied_facts(struct flow_branch* p_arm, struct flow_branch* p_before);
static bool flow_origins_compatible(const struct flow_branch* _Opt o1, const struct flow_branch* _Opt o2);
static enum flow_branch_kind flow_chain_side_of(const struct flow_branch* _Opt chain, int branch_id);
static bool flow_ref_sees_value(const struct flow_alternative* p_ref, const struct flow_alternative* p_value);
static bool flow_value_on_path(const struct flow_alternative* p_value, const struct flow_branch* _Opt p_path);
static bool flow_seed_unary_value(struct flow_ctx* ctx, const struct expression* p_expression);
static int flow_alternative_truth(struct flow_branch* _Opt map, const struct flow_alternative* alt, int depth);
static int flow_object_truth(struct flow_branch* _Opt map, const struct object* p_object, const struct flow_alternative* _Opt p_ref, int depth);
static bool flow_map_has_same_object_fact(const struct flow_branch* _Opt p_map);
static const struct expression* flow_owner_sink_of(const struct type* p_dest_type, const struct expression* p_src);
static struct flow_branch* flow_branch_new_pointer_target_arm(struct flow_ctx* ctx, struct flow_branch* p_before, const struct flow_branch* _Opt p_target_origin, const struct flow_branch* _Opt p_target_narrowed_from);
/*
    After the write in a target arm, tag the written value with the arm
    (as origin, or as narrowed-from map).
*/
static void flow_branch_tag_pointer_target_arm(const struct flow_branch* p_arm);
static bool flow_target_origins_exclusive(const struct flow_branch* const target_origins[], const struct flow_branch* const* _Opt target_narrowed_from, const struct object* const* _Opt target_objects, int target_count);
static void flow_tag_exclusive_sides(struct flow_ctx* ctx, struct flow_branch* _Opt p_true, struct flow_branch* _Opt p_false);

static int flow_widen_loop_variant_objects(struct flow_branch* _Opt p_pass1_exit,
                                            struct flow_branch* _Opt p_pass2_exit,
                                            struct flow_branch** arms,
                                            int num_arms,
                                            const struct token* _Opt p_token,
                                            bool allow_repeated_value);

static void flow_apply_alloc_contract_to_dest(struct flow_ctx* ctx,
                                              const struct type* _Opt p_dest_type,
                                              const struct object* _Opt p_object_dest,
                                              const struct expression* _Opt p_src_expression);

static long long flow_cast_integer_value(const struct flow_ctx* ctx, long long value, const struct type* target_type)
{
    try
    {        
        if (!type_is_integer(target_type)) return value;

        size_t width = 1;
        enum sizeof_result r = type_get_sizeof(target_type, &width, &ctx->ctx->options.platform);
        if (r != SIZEOF_RESULT_OK)
            throw;

        width *= 8; /* type_get_sizeof returns bytes; we need bits */

        if (width >= (int)(sizeof(long long) * 8))
        {
            /* Target can represent the full range of long long, no change. */
            return value;
        }

        unsigned long long mask = (width == 64) ? ~0ULL : ((1ULL << width) - 1);
        unsigned long long uval = (unsigned long long)value & mask;

        if (type_is_unsigned_integer(target_type))
        {
            return (long long)uval;
        }
        else
        {
            /* Signed: interpret as width-bit two's complement. */
            long long sign_bit = 1LL << (width - 1);
            if (uval & sign_bit)
            {
                return (long long)(uval - (1ULL << width));
            }
            else
            {
                return (long long)uval;
            }
        }
    }
    catch
    {
    }
    return value;
}


/*
    A known integer value as a local object of the type of p_typed (the object
    of the declarator or of the expression, which already has its type), so the
    operations of object.c (arithmetic, cast, comparison) give the value the
    language gives. The bits of the alternative are a long long, signed or
    unsigned, converted to the type as the language converts. The object has no
    value (state not constant) when the alternative is not one known integer of
    an integer type.
*/
static struct object flow_integer_alternative_to_object(const struct platform* target,
                                                        const struct flow_alternative* alt,
                                                        const struct object* p_typed)
{
    struct object wide = { 0 };
    if ((alt->value_kind != FLOW_VALUE_KIND_SIGNED && alt->value_kind != FLOW_VALUE_KIND_UNSIGNED) ||
        alt->value_relation != FLOW_RELATION_EQUAL ||
        (!type_is_integer(&p_typed->type) && !type_is_bool(&p_typed->type)))
    {
        return wide;
    }

    wide.value_type = alt->value_kind == FLOW_VALUE_KIND_SIGNED ? TYPE_SIGNED_LONG_LONG : TYPE_UNSIGNED_LONG_LONG;
    wide.state = CONSTANT_VALUE_STATE_CONSTANT;
    wide.value.host_integer128 = alt->value_kind == FLOW_VALUE_KIND_SIGNED ?
        integer128_from_signed(alt->value.i) : integer128_from_unsigned(alt->value.u);

    struct object converted = object_cast(target, type_to_object_type(&p_typed->type, target), &wide);
    object_destroy(&wide);
    return converted;
}

/*
    The value of obj as the value of an alternative of the type of p_typed. A
    value that does not fit in 64 bits is not tracked: warning 104, and false.
*/
static bool flow_object_to_alternative_value(const struct flow_ctx* ctx,
                                             const struct object* obj,
                                             const struct object* p_typed,
                                             const struct token* _Opt p_token,
                                             struct flow_alternative* alt)
{
    const bool is_unsigned = type_is_unsigned_integer(&p_typed->type);
    if (is_unsigned ? !integer128_fits_ull(obj->value.host_integer128) : !integer128_fits_ll(obj->value.host_integer128))
    {
        if (!ctx->expression_is_not_evaluated && p_token != NULL)
        {
            diagnostic(W_FLOW_VALUE_NOT_TRACKED, ctx->ctx, p_token, NULL,
                       "the value does not fit in 64 bits: it is treated as unknown");
        }
        return false;
    }

    if (is_unsigned)
    {
        alt->value_kind = FLOW_VALUE_KIND_UNSIGNED;
        alt->value.u = integer128_to_ull(obj->value.host_integer128);
    }
    else
    {
        alt->value_kind = FLOW_VALUE_KIND_SIGNED;
        alt->value.i = integer128_to_ll(obj->value.host_integer128);
    }
    return true;
}

/* the value of alt, of the type of p_from, converted to the type of p_to as an assignment does: `unsigned char d = 255 + 1;` is 0 */
static void flow_convert_alternative_to_type(const struct flow_ctx* ctx,
                                             struct flow_alternative* alt,
                                             const struct object* p_from,
                                             const struct object* p_to,
                                             const struct token* _Opt p_token)
{
    const struct platform* const target = &ctx->ctx->options.platform;
    struct object source = flow_integer_alternative_to_object(target, alt, p_from);
    if (source.state != CONSTANT_VALUE_STATE_CONSTANT)
    {
        object_destroy(&source);
        return;
    }

    if (type_is_integer(&p_to->type) || type_is_bool(&p_to->type))
    {
        struct object converted = type_is_bool(&p_to->type) ?
            object_make_bool(target, !object_is_zero(&source)) : /* 6.3.1.2, as the parser folds the cast */
            object_cast(target, type_to_object_type(&p_to->type, target), &source);
        if (!flow_object_to_alternative_value(ctx, &converted, p_to, p_token, alt))
        {
            alt->value_relation = FLOW_RELATION_ANY;
        }
        object_destroy(&converted);
    }
    object_destroy(&source);
}


/* Is x OP rhs true for a single scalar x? */
static bool flow_scalar_relation_holds(long long x, enum expression_type op, long long rhs)
{
    switch (op)
    {
        case EXPR_RELATIONAL_BIGGER_THAN:
            return x > rhs;
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            return x >= rhs;
        case EXPR_RELATIONAL_LESS_THAN:
            return x < rhs;
        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            return x <= rhs;
        default:
            break;
    }
    return false;
}


/* the deepest branch that encloses both a and b */
static const struct flow_branch* flow_shared_ancestor(const struct flow_branch* _Opt a, const struct flow_branch* _Opt b)
{
    for (const struct flow_branch* x = a; x; x = x->p_parent_map)
    {
        for (const struct flow_branch* y = b; y; y = y->p_parent_map)
        {
            if (x == y)
                return x;
        }
    }
    return NULL;
}

static void flow_diagnose_map_path(const struct flow_ctx* ctx,
                                   const struct flow_branch* _Opt map,
                                   const struct flow_branch* _Opt p_use_map)
{
    if (map == NULL)
        return;

    /* a decision enclosing the use is evident from the code: inside the if, its condition held */
    const struct flow_branch* p_shared = p_use_map ? flow_shared_ancestor(map, p_use_map) : NULL;

    /* only the nearest decision already closed before the use is reported */
    for (const struct flow_branch* m = map; m && m != p_shared; m = m->p_parent_map)
    {
        if (m->p_branch_expr == NULL)
            continue;

        /* Underline the whole condition, not just its first token. */
        const struct marker branch_marker =
        {
            .p_token_begin = m->p_branch_expr->first_token,
            .p_token_end = m->p_branch_expr->last_token,
        };

        const bool is_true_branch = (m->kind == FLOW_BRANCH_TRUE_BRANCH);

        /* One note per decision: the assumption. The branch taken follows from it. */
        struct osstream cond_ss = { 0 };
        flow_expression_to_string(m->p_branch_expr, &cond_ss);
        const char* cond = cond_ss.c_str ? cond_ss.c_str : "";

        /*
            Phrase the assumption in terms of the condition's own type. For a
            pointer, "is null"/"is non-null" is what the reader cares about
            and what the resulting warning will talk about; for anything else
            claiming nullness would be wrong, so fall back to true/false.
        */
        const char* assumption;
        if (type_is_pointer(&m->p_branch_expr->object.type))
            assumption = is_true_branch ? "is non-null" : "is null";
        else
            assumption = is_true_branch ? "is true" : "is false";

        diagnostic(W_LOCATION, ctx->ctx, NULL, &branch_marker,
                   "Assuming '%s' %s%s", cond, assumption,
                   m->is_unreachable ? " (this path is unreachable)" : "");

        ss_close(&cond_ss);
        break;
    }
}

/*
    Starts the analysis of a function in this context: what belongs to one function (jumps,
    labels, switch, loop pass, call effects...) is cleared. A function nested in another
    (literal, local function) is analyzed in its own copy of the flow_ctx, see
    flow_visit_function_body.
*/
static void flow_ctx_start_function(struct flow_ctx* ctx)
{
    ctx->p_current_function_declarator = NULL;
    ctx->p_throw_join_map = NULL;
    ctx->p_break_join_map = NULL;
    ctx->p_continue_join_map = NULL;
    ctx->throw_join_reached = false;
    ctx->break_join_reached = false;
    ctx->continue_join_reached = false;
    ctx->switch_case_dead = false;
    ctx->labels_size = 0;
    ctx->p_switch_condition = NULL;
    ctx->switch_is_constant = false;
    ctx->p_switch_live_label = NULL;
    ctx->p_initial_map = NULL;
    ctx->p_condition = NULL;
    ctx->p_owner_sink = NULL;
    ctx->iteration_pass = 0;
    ctx->call_effect_arguments_count = 0;
    ctx->deferred_effects_count = 0;
    ctx->collect_deferred_effects = false;
    ctx->call_has_restrict = false;
    ctx->restrict_arguments_count = 0;
    ctx->expression_is_not_evaluated = false;
    ctx->parameter_list = 0;
    ctx->p_parameter_being_initialized = NULL;

    /* the limits (see flow_check_limits) are per function */
    ctx->stopped = false;
    ctx->function_start_time = clock();
}

/*
    Out of memory in the flow data: the values are incomplete, so the analysis
    of this function stops, reported once (like flow_check_limits).
*/
static void flow_stop_out_of_memory(struct flow_ctx* ctx)
{
    if (!ctx->stopped)
    {
        ctx->stopped = true;
        const struct token* p_token = NULL;
        if (ctx->p_current_function_declarator != NULL &&
            ctx->p_current_function_declarator->direct_declarator != NULL)
        {
            p_token = ctx->p_current_function_declarator->direct_declarator->name_opt;
        }
        if (p_token != NULL)
        {
            const struct marker m = { .p_token_begin = p_token, .p_token_end = p_token };
            diagnostic(W_FLOW_NOT_DONE, ctx->ctx, NULL, &m, "flow analysis of this function was not done: out of memory");
        }
    }
}

/* the flow_branch functions that return NULL on out of memory, stopping the analysis then */
static struct flow_key_alternatives* flow_ctx_find_add(struct flow_ctx* ctx, struct flow_branch* _Opt m, const struct object* obj)
{
    struct flow_key_alternatives* p_entry = flow_branch_find_add(m, obj);
    if (p_entry == NULL && m != NULL)
    {
        flow_stop_out_of_memory(ctx);
    }
    return p_entry;
}

static struct flow_branch* flow_ctx_arena_new(struct flow_ctx* ctx, struct flow_branch* _Opt parent, enum flow_branch_kind kind)
{
    struct flow_branch* p_branch = flow_branch_arena_new(&ctx->flow_branch_arena, parent, kind);
    if (p_branch == NULL)
    {
        flow_stop_out_of_memory(ctx);
    }
    return p_branch;
}

static struct flow_branch* flow_ctx_arena_new_dead(struct flow_ctx* ctx, struct flow_branch* parent, enum flow_branch_kind kind)
{
    struct flow_branch* p_branch = flow_branch_arena_new_dead(&ctx->flow_branch_arena, parent, kind);
    if (p_branch == NULL)
    {
        flow_stop_out_of_memory(ctx);
    }
    return p_branch;
}

static struct flow_branch* flow_ctx_arena_new_branch(struct flow_ctx* ctx, struct flow_branch* _Opt parent, bool is_true, const struct expression* _Opt p_expr)
{
    struct flow_branch* p_branch = flow_branch_arena_new_branch(&ctx->flow_branch_arena, parent, is_true, p_expr);
    if (p_branch == NULL)
    {
        flow_stop_out_of_memory(ctx);
    }
    return p_branch;
}

static struct object* flow_ctx_object_new(struct flow_ctx* ctx)
{
    struct object* p_object = flow_allocated_object_arena_new(&ctx->allocated_object_arena);
    if (p_object == NULL && ctx->allocated_object_arena.size < FLOW_ALLOCATED_OBJECT_ARENA_MAX_SIZE)
    {
        flow_stop_out_of_memory(ctx);
    }
    return p_object;
}

/* the parameter of the current function whose state was seeded at p_token (parameters are seeded at the first token of their declaration specifiers) */
static const struct parameter_declaration* flow_find_parameter_seeded_at(const struct flow_ctx* ctx, const struct token* p_token)
{
    const struct function_declarator* p_fd = ctx->p_current_function_declarator;
    if (p_fd == NULL ||
        p_fd->parameter_type_list_opt == NULL ||
        p_fd->parameter_type_list_opt->parameter_list == NULL)
    {
        return NULL;
    }

    for (const struct parameter_declaration* p_param = p_fd->parameter_type_list_opt->parameter_list->head;
         p_param;
         p_param = p_param->next)
    {
        if (p_param->declaration_specifiers->first_token == p_token)
            return p_param;
    }
    return NULL;
}

static void flow_record_call_effect_argument(struct flow_ctx* ctx, const struct expression* p_argument)
{
    for (int i = 0; i < ctx->call_effect_arguments_count; i++)
    {
        if (ctx->call_effect_arguments[i] == p_argument)
            return;
    }
    if (ctx->call_effect_arguments_count < (int)(sizeof ctx->call_effect_arguments / sizeof ctx->call_effect_arguments[0]))
        ctx->call_effect_arguments[ctx->call_effect_arguments_count++] = p_argument;
}

/* the argument of a call whose effect set a state at p_token, if any */
static const struct expression* flow_call_effect_argument(const struct flow_ctx* ctx, const struct token* p_token)
{
    for (int i = 0; i < ctx->call_effect_arguments_count; i++)
    {
        if (ctx->call_effect_arguments[i]->last_token == p_token)
            return ctx->call_effect_arguments[i];
    }
    return NULL;
}

static void flow_diagnose_state_origin(const struct flow_ctx* ctx,
                                       const struct flow_alternative* p_alternative,
                                       const struct marker* p_fallback_marker,
                                       enum diagnostic_id id,
                                       int path_number)
{
    if (p_alternative->p_origin_token == NULL)
    {
        return; /* state seeded with nothing to blame */
    }

    const struct token* p_at = p_fallback_marker->p_token_caret ?
        p_fallback_marker->p_token_caret : p_fallback_marker->p_token_begin;

    if (path_number == 0 && p_at != NULL && p_at->line == p_alternative->p_origin_token->line)
    {
        return; /* same line as the warning -- says it twice; a numbered path still needs its label */
    }

    /*
        Underline the condition and put the caret on the token, only when both
        are on one line (the printed source line comes from the tokens).
    */
    const struct expression* p_state_expr =
        p_alternative->p_origin_map ? p_alternative->p_origin_map->p_branch_expr : NULL;

    const bool span_condition =
        p_state_expr != NULL &&
        p_state_expr->first_token->line == p_alternative->p_origin_token->line &&
        p_state_expr->last_token->line == p_alternative->p_origin_token->line;

    struct marker state_marker =
    {
        .p_token_caret = p_alternative->p_origin_token,
        .p_token_begin = span_condition && p_state_expr ? p_state_expr->first_token : p_alternative->p_origin_token,
        .p_token_end = span_condition && p_state_expr ? p_state_expr->last_token : p_alternative->p_origin_token,
    };

    /* a parameter is seeded at its declaration: nothing happened there, the value came with the call */
    const struct parameter_declaration* p_param = flow_find_parameter_seeded_at(ctx, p_alternative->p_origin_token);
    const bool is_parameter = p_param != NULL;
    if (p_param && p_param->declarator && p_param->declarator->name_opt)
    {
        /* point at the parameter's name, not at the start of its type */
        state_marker.p_token_caret = p_param->declarator->name_opt;
        state_marker.p_token_begin = p_param->declarator->name_opt;
        state_marker.p_token_end = p_param->declarator->name_opt;
    }

    /* what happened at the origin depends on what the warning is about */
    const char* what =
        is_parameter ? "value received from the caller" :
        id == W_FLOW_MISSING_DTOR || id == W_FLOW_DISCARDING_OWNER ? "resource acquired here" :
        id == W_FLOW_UNINITIALIZED ? "uninitialized from here" :
        id == W_FLOW_LIFETIME_ENDED ? "lifetime ended here" :
        id == W_FLOW_MOVED || id == W_FLOW_PARAM_OWNER_CONSUMED_AT_EXIT ? "moved here" :
        "value set here";

    /* the state came from what a call may do to what is reachable from an argument */
    const struct expression* p_call_argument =
        is_parameter ? NULL : flow_call_effect_argument(ctx, p_alternative->p_origin_token);
    struct osstream call_ss = { 0 };
    if (p_call_argument != NULL && id != W_FLOW_MISSING_DTOR && id != W_FLOW_DISCARDING_OWNER)
    {
        struct osstream name_ss = { 0 };
        flow_expression_to_string(p_call_argument, &name_ss);
        ss_fprintf(&call_ss, "this call may have changed it: it is reachable from argument '%s'",
                   name_ss.c_str ? name_ss.c_str : "");
        ss_close(&name_ss);
        if (call_ss.c_str)
            what = call_ss.c_str;
    }

    /* path_number > 0 numbers the paths when one finding reports several */
    if (path_number > 0)
        diagnostic(W_LOCATION, ctx->ctx, NULL, &state_marker, "%s (path %d)", what, path_number);
    else
        diagnostic(W_LOCATION, ctx->ctx, NULL, &state_marker, "%s", what);
    ss_close(&call_ss);
}

static void flow_explain_alternative(const struct flow_ctx* ctx,
                                     const struct flow_alternative* p_alternative,
                                     const struct flow_branch* _Opt p_alternative_map,
                                     const struct marker* p_marker)
{
    flow_diagnose_state_origin(ctx, p_alternative, p_marker, W_LOCATION, 0);
    flow_diagnose_map_path(ctx, p_alternative_map, ctx->p_current_flow_branch);
}

static void flow_tag_branch_pair(struct flow_ctx* ctx, struct flow_branch* _Opt p_true, struct flow_branch* _Opt p_false)
{
    if (p_true == NULL || p_false == NULL || p_true == p_false)
        return; /* folded/degenerate pair -- no real branch */
    int id = ++ctx->next_branch_id;
    p_true->branch_id = id;
    p_false->branch_id = id;
}

static struct flow_true_false_branches flow_ensure_branch_pair(struct flow_ctx* ctx,
                                                       struct flow_branch* _Opt p_fallback,
                                                       struct flow_true_false_branches pair,
                                                       const struct expression* _Opt p_expr)
{
    if (pair.p_true == pair.p_false)
    {
        struct flow_branch* base = pair.p_true ? pair.p_true : p_fallback;

        pair.p_true = flow_ctx_arena_new_branch(ctx, base, true, p_expr);
        pair.p_false = flow_ctx_arena_new_branch(ctx, base, false, p_expr);
        if (pair.p_true == NULL || pair.p_false == NULL)
        {
            /* allocation failure: degrade to the old identity behaviour */
            pair.p_true = base;
            pair.p_false = base;
        }
        flow_tag_branch_pair(ctx, pair.p_true, pair.p_false);

        /* a constant condition has one arm no path takes */
        if (pair.p_true != NULL && pair.p_false != NULL && pair.p_true != pair.p_false &&
            p_expr != NULL && object_has_constant_value(&p_expr->object))
        {
            if (object_is_true(&p_expr->object))
                pair.p_false->is_unreachable = true;
            else
                pair.p_true->is_unreachable = true;
        }
        return pair;
    }

    /* When one arm of an already-distinct branch pair still literally IS p_fallback, wrap it in its own fresh child map -- otherwise the branch body mutating it in place (e.g. marking it unreachable) corrupts the shared ancestor p_fallback and misreports unrelated code as unreachable. */
    if (pair.p_true == p_fallback)
    {
        struct flow_branch* fresh = flow_ctx_arena_new_branch(ctx, pair.p_true, true, p_expr);
        if (fresh != NULL)
        {
            pair.p_true = fresh;
        }
    }
    if (pair.p_false == p_fallback)
    {
        struct flow_branch* fresh = flow_ctx_arena_new_branch(ctx, pair.p_false, false, p_expr);
        if (fresh != NULL)
        {
            pair.p_false = fresh;
        }
    }
    return pair;
}


static void flow_visit_unlabeled_statement(struct flow_ctx* ctx, struct unlabeled_statement* p_unlabeled_statement);
static void flow_visit_static_assertion(struct flow_ctx* ctx, struct static_assertion* p_static_assertion);
static void flow_visit_declaration(struct flow_ctx* ctx, struct declaration* p_declaration);
static void flow_visit_function_body(struct flow_ctx* ctx,
                                     struct function_declarator* _Opt p_function_declarator,
                                     struct compound_statement* p_body,
                                     const struct type* p_function_type,
                                     const struct declarator* p_function,
                                     const struct declaration* p_declaration_opt);
static void flow_visit_secondary_block(struct flow_ctx* ctx, struct secondary_block* _Opt p_secondary_block);
static void flow_visit_struct_or_union_specifier(struct flow_ctx* ctx, struct struct_or_union_specifier* p_struct_or_union_specifier);
static void flow_visit_statement(struct flow_ctx* ctx, struct statement* p_statement);
static void flow_visit_enum_specifier(struct flow_ctx* ctx, struct enum_specifier* p_enum_specifier);
static void flow_visit_type_specifier(struct flow_ctx* ctx, struct type_specifier* p_type_specifier);
static void flow_visit_bracket_initializer_list(struct flow_ctx* ctx, struct braced_initializer* p_bracket_initializer_list);
static void flow_visit_expression_statement(struct flow_ctx* ctx, struct expression_statement* p_expression_statement);
static void flow_visit_block_item(struct flow_ctx* ctx, struct block_item* p_block_item);
static void flow_visit_initializer(struct flow_ctx* ctx, struct initializer* p_initializer);
static void flow_visit_declarator(struct flow_ctx* ctx, struct declarator* p_declarator);
static void flow_visit_label(struct flow_ctx* ctx, const struct label* p_label);

static struct flow_true_false_branches flow_visit_condition(struct flow_ctx* ctx, struct expression* p_expression);


static void flow_exit_block_visit_defer_item(struct flow_ctx* ctx, struct defer_list_item* p_item, const struct token* position_token)
{
    if (p_item->defer_statement)
    {
        /*
          Diagnostics are queued, not printed, while flow runs. Each one reported
          inside the defer body gets a note pointing where the defer runs
          (the return, break, goto or end of block), because the same body runs
          at every exit and the problem may exist only at one of them.
        */
        struct diagnostic_queue* q = &ctx->ctx->diagnostic_queue;
        struct diagnostic_item* p_last_before = q->tail;
        const int count_before = q->count;

        if (p_item->defer_statement->unlabeled_statement)
            flow_visit_unlabeled_statement(ctx, p_item->defer_statement->unlabeled_statement);

        if (q->count > count_before)
        {
            struct diagnostic_item* p_real_tail = q->tail;
            struct diagnostic_item* it = p_last_before ? p_last_before->next : q->head;
            while (it)
            {
                /* W_LOCATION attaches to the queue tail */
                q->tail = it;
                diagnostic(W_LOCATION, ctx->ctx, position_token, NULL, "defer executed here");
                it = it->next;
            }
            q->tail = p_real_tail;
        }
    }
    else if (p_item->declarator)
    {
        const struct declarator* p_declarator = p_item->declarator;
        const struct token* p_token = NULL;
        if (p_declarator->name_opt)
            p_token = p_declarator->name_opt;
        else if (p_declarator->specifier_qualifier_list)
            p_token = p_declarator->specifier_qualifier_list->first_token;
        else if (p_declarator->declaration_specifiers)
            p_token = p_declarator->declaration_specifiers->first_token;
        else
            assert(false);

        const struct marker marker = { .p_token_begin = p_token, .p_token_end = p_token };
        flow_check_object_at_exit(ctx,
                                  &p_declarator->object.type,
                                  &p_declarator->object,
                                  &marker,
                                  position_token,
                                  false,
                                  p_declarator->name_opt ? p_declarator->name_opt->lexeme : NULL,
                                  false);
    }
    else if (p_item->compound_literal)
    {
        const struct expression* p_literal = p_item->compound_literal;
        const struct marker marker = { .p_token_begin = p_literal->first_token, .p_token_end = p_literal->last_token };
        flow_check_object_at_exit(ctx,
                                  &p_literal->object.type,
                                  &p_literal->object,
                                  &marker,
                                  position_token,
                                  false,
                                  NULL,
                                  false);
    }
}

static void flow_exit_block_visit_defer_list(struct flow_ctx* ctx,
                                             struct defer_list* p_defer_list,
                                             const struct token* position_token)
{
    if (ctx->stopped)
        return;

    /*
      { defer free(p); return 0; }
      the end of the block is never reached: the defers already ran at the return
    */
    if (ctx->p_current_flow_branch != NULL && ctx->p_current_flow_branch->is_unreachable)
        return;

    struct defer_list_item* p_item = p_defer_list->head;
    while (p_item)
    {
        flow_exit_block_visit_defer_item(ctx, p_item, position_token);
        p_item = p_item->next;
    }
}

static void flow_defer_item_set_end_of_lifetime(struct flow_ctx* ctx, const struct defer_list_item* p_item, const struct token* position_token)
{
    try
    {
        if (ctx->p_current_flow_branch == NULL)
        {
            throw;
        }

        if (p_item->defer_statement)
        {
            /* nothing */
        }
        else if (p_item->declarator)
        {
            const struct declarator* p_declarator = p_item->declarator;

            if (!is_automatic_variable(p_declarator->object.type.storage_class_specifier_flags))
            {
                /* not local */
                return;
            }

            const struct token* p_token = position_token;
            if (flow_branch_set_object_lifetime_ended(ctx->p_current_flow_branch,
                                                      &p_declarator->object,
                                                      p_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else if (p_item->compound_literal)
        {
            if (flow_branch_set_object_lifetime_ended(ctx->p_current_flow_branch,
                                                      &p_item->compound_literal->object,
                                                      position_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }
    catch
    {
    }
}

static void flow_defer_list_set_end_of_lifetime(struct flow_ctx* ctx,
                                                const struct defer_list* p_defer_list,
                                                const struct token* position_token)
{
    if (ctx->stopped)
        return;

    const struct defer_list_item* p_item = p_defer_list->head;
    while (p_item)
    {
        flow_defer_item_set_end_of_lifetime(ctx, p_item, position_token);
        p_item = p_item->next;
    }
}

static void flow_visit_secondary_block(struct flow_ctx* ctx, struct secondary_block* _Opt p_secondary_block)
{
    /*
        _Owner _Opt in the AST: an absent secondary block is an empty body,
        so there is simply nothing to visit. Guarded here rather than at each
        of the fourteen call sites.
    */
    if (p_secondary_block == NULL)
        return;

    flow_visit_statement(ctx, p_secondary_block->statement);
}

static void flow_object_init_r(struct flow_ctx* ctx, struct object* p_object, const struct token* _Opt p_token);

/* while a declaration is analysed, an array flow tracks ends with its rest (OBJECT_ARRAY_REST_INDEX), the elements not made yet; flow_array_element makes one from it */

/* the rest of the array, NULL when it has none */
static struct object* flow_array_rest_of(struct object* p_array)
{
    struct object* p_tail = p_array->members.tail;
    if (p_tail != NULL && p_tail->my_index_on_array == OBJECT_ARRAY_REST_INDEX)
    {
        return p_tail;
    }
    return NULL;
}

/* the rest of the array, made when missing; NULL when every element is set or the array is not one flow tracks */
static struct object* flow_array_rest(struct flow_ctx* ctx, struct object* p_array)
{
    struct object* p_rest = flow_array_rest_of(p_array);
    if (p_rest != NULL ||
        ctx->stopped ||
        !type_is_array(&p_array->type) ||
        p_array->type.array_num_elements == 0 ||
        p_array->members.count >= p_array->type.array_num_elements)
    {
        return p_rest;
    }

    if (ctx->arrays_with_rest_size == ctx->arrays_with_rest_capacity)
    {
        const int new_capacity = grow_int(ctx->arrays_with_rest_capacity, 16, sizeof(struct object*));
        struct object** _Owner p_new = NULL;
        if (new_capacity != ctx->arrays_with_rest_capacity)
        {
            p_new = realloc(ctx->p_arrays_with_rest, new_capacity * sizeof(struct object*));
        }
        if (p_new == NULL)
        {
            flow_stop_out_of_memory(ctx);
            return NULL;
        }
        ctx->p_arrays_with_rest = p_new; //lint 26 (realloc semantics)
        ctx->arrays_with_rest_capacity = new_capacity;
    }

    int errnoarg = 0;
    p_rest = object_array_get_or_add(p_array, OBJECT_ARRAY_REST_INDEX, &errnoarg, &ctx->ctx->options.platform);
    if (p_rest == NULL)
    {
        flow_stop_out_of_memory(ctx);
        return NULL;
    }
    ctx->p_arrays_with_rest[ctx->arrays_with_rest_size] = p_array; //lint 33
    ctx->arrays_with_rest_size++;
    return p_rest;
}

/* the rests of p_object and of every array in it */
static void flow_make_array_rests(struct flow_ctx* ctx, struct object* p_object)
{
    flow_array_rest(ctx, p_object);
    for (struct object* p_member = p_object->members.head; p_member != NULL; p_member = p_member->next)
    {
        flow_make_array_rests(ctx, p_member);
    }
}

/* removes every rest (see flow_array_rest), inner arrays first */
static void flow_remove_array_rests(struct flow_ctx* ctx)
{
    for (int i = ctx->arrays_with_rest_size - 1; i >= 0; i--)
    {
        object_array_delete_element(ctx->p_arrays_with_rest[i], OBJECT_ARRAY_REST_INDEX); //lint 33
    }
    ctx->arrays_with_rest_size = 0;
}

/* p_object is about to be destroyed: forgets the arrays in it that have a rest */
static void flow_forget_array_rests_in(struct flow_ctx* ctx, const struct object* p_object)
{
    int size = 0;
    for (int i = 0; i < ctx->arrays_with_rest_size; i++)
    {
        struct object* p_array = ctx->p_arrays_with_rest[i]; //lint 33
        const struct object* p_it = p_array;
        while (p_it != NULL && p_it != p_object)
        {
            p_it = p_it->parent;
        }
        if (p_it == NULL)
        {
            ctx->p_arrays_with_rest[size] = p_array; //lint 33
            size++;
        }
    }
    ctx->arrays_with_rest_size = size;
}

/* gives p_to the shape of p_from (the same elements and rests in its arrays) */
static void flow_array_mirror(struct flow_ctx* ctx, struct object* p_to, struct object* p_from)
{
    if (type_is_array(&p_from->type))
    {
        for (struct object* p_from_member = p_from->members.head; p_from_member != NULL; p_from_member = p_from_member->next)
        {
            struct object* p_to_member = NULL;
            if (p_from_member->my_index_on_array == OBJECT_ARRAY_REST_INDEX)
            {
                p_to_member = flow_array_rest(ctx, p_to);
            }
            else
            {
                int errnoarg = 0;
                p_to_member = object_array_get_or_add(p_to, p_from_member->my_index_on_array, &errnoarg, &ctx->ctx->options.platform);
            }
            if (p_to_member != NULL)
            {
                flow_array_mirror(ctx, p_to_member, p_from_member);
            }
        }
        return;
    }

    struct object* p_to_member = p_to->members.head;
    for (struct object* p_from_member = p_from->members.head;
         p_from_member != NULL && p_to_member != NULL;
         p_from_member = p_from_member->next, p_to_member = p_to_member->next)
    {
        flow_array_mirror(ctx, p_to_member, p_from_member);
    }
}

/* in map m, p_to (same shape as p_from) gets a copy of each entry p_from has in m itself */
static void flow_copy_own_entries(struct flow_ctx* ctx, struct flow_branch* m, const struct object* p_to, const struct object* p_from)
{
    if (flow_branch_copy_own_entry(m, p_to, p_from) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }

    const struct object* p_to_member = p_to->members.head;
    for (const struct object* p_from_member = p_from->members.head;
         p_from_member != NULL && p_to_member != NULL;
         p_from_member = p_from_member->next)
    {
        if (type_is_array(&p_from->type))
        {
            /* the arrays have the same indexes (flow_array_mirror), p_to's may have more */
            while (p_to_member != NULL && p_to_member->my_index_on_array < p_from_member->my_index_on_array)
            {
                p_to_member = p_to_member->next;
            }
            if (p_to_member == NULL || p_to_member->my_index_on_array != p_from_member->my_index_on_array)
            {
                continue;
            }
        }
        flow_copy_own_entries(ctx, m, p_to_member, p_from_member);
        p_to_member = p_to_member->next;
    }
}

/* the element `index` of the array, made from its rest when missing; NULL past the end */
static struct object* flow_array_element(struct flow_ctx* ctx, struct object* _Opt p_array, size_t index)
{
    if (p_array == NULL)
    {
        return NULL;
    }

    struct object* p_element = object_array_get(p_array, index);
    if (p_element != NULL || !type_is_array(&p_array->type) || p_array->type.array_num_elements == 0)
    {
        return p_element; /* an array of unknown size has only the elements that were set */
    }

    struct object* p_rest = flow_array_rest_of(p_array);
    if (p_rest != NULL &&
        index < p_array->type.array_num_elements &&
        p_array->members.count == p_array->type.array_num_elements)
    {
        /* the rest stands only for this element: it becomes it, with its entries in every map */
        return object_array_rest_to_element(p_array, index);
    }

    int errnoarg = 0;
    p_element = object_array_get_or_add(p_array, index, &errnoarg, &ctx->ctx->options.platform);
    if (p_element == NULL)
    {
        if (errnoarg != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
        return NULL;
    }

    if (p_rest != NULL)
    {
        /* the element was the rest until now, in every map */
        flow_array_mirror(ctx, p_element, p_rest);
        for (int i = 0; i < ctx->flow_branch_arena.size; i++)
        {
            flow_copy_own_entries(ctx, ctx->flow_branch_arena.data[i], p_element, p_rest); //lint 33
        }
    }
    return p_element;
}

/* make_object, with the rests of its arrays (none for MAKE_STATE_ANY_LAZY_ARRAYS) */
static void flow_make_object(struct flow_ctx* ctx, const struct type* p_type, struct object* p_object, enum make_state make_state)
{
    make_object(p_type, p_object, make_state, &ctx->ctx->options.platform);
    if (make_state != MAKE_STATE_ANY_LAZY_ARRAYS)
    {
        flow_make_array_rests(ctx, p_object);
    }
}

static void flow_object_init(struct flow_ctx* ctx, struct object* p_object, const struct token* _Opt p_token)
{
    flow_make_array_rests(ctx, p_object);
    flow_object_init_r(ctx, p_object, p_token);
}

static void flow_object_init_r(struct flow_ctx* ctx, struct object* p_object, const struct token* _Opt p_token)
{
    if (ctx->p_current_flow_branch == NULL)
    {
        return;
    }

    /* an array with no known size (VLA, [0], []) has no members and is still not a scalar */
    if (p_object->members.head || type_is_array(&p_object->type))
    {
        struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
        if (e == NULL) return;

        flow_alternatives_clear(&e->alternatives);
        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_REF,
            .value = {.p = p_object},
            .value_relation = FLOW_RELATION_EQUAL,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = ctx->p_current_flow_branch,
            .p_origin_token = p_token
        };
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }

        struct object*  p_object_it = p_object->members.head;
        for (; p_object_it; p_object_it = p_object_it->next)
        {
            flow_object_init_r(ctx, p_object_it, p_token);
        }

        return;
    }

    enum flow_relation relation = FLOW_RELATION_UNINITIALIZED;
    bool value_not_tracked = false;
    bool pointer_nonzero_constant = false;

    struct flow_alternative value = { 0 };
    if (type_is_pointer(&p_object->type))
    {
        /* .p is NULL or a real object: a nonzero constant (T*)10 is non-null with unknown target */
        value.value_kind = FLOW_VALUE_KIND_PTR;
        value.value.p = NULL;
        pointer_nonzero_constant = integer128_to_ull(p_object->value.host_integer128) != 0;
    }
    else if (p_object->state == CONSTANT_VALUE_STATE_CONSTANT || p_object->state == CONSTANT_VALUE_EQUAL)
    {
        /* a known value that does not fit in 64 bits is unknown (warning 104) */
        if (!flow_object_to_alternative_value(ctx, p_object, p_object, p_token, &value))
        {
            value_not_tracked = true;
        }
    }
    else if (type_is_signed(&p_object->type))
    {
        value.value_kind = FLOW_VALUE_KIND_SIGNED;
        value.value.i = integer128_to_ll(p_object->value.host_integer128);
    }
    else
    {
        value.value_kind = FLOW_VALUE_KIND_UNSIGNED;
        value.value.u = integer128_to_ull(p_object->value.host_integer128);
    }

    switch (p_object->state)
    {
        case CONSTANT_VALUE_STATE_UNINITIALIZED:
            relation = FLOW_RELATION_UNINITIALIZED;
        break;

        case CONSTANT_VALUE_STATE_CONSTANT:
        case CONSTANT_VALUE_EQUAL:
            relation = value_not_tracked ? FLOW_RELATION_ANY : pointer_nonzero_constant ? FLOW_RELATION_NOT_EQUAL : FLOW_RELATION_EQUAL;
        break;

        case CONSTANT_VALUE_STATE_ANY:
            relation = FLOW_RELATION_ANY;
        break;
    }

    {
        struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
        if (e == NULL)
            return; /* no entry to seed */

        flow_alternatives_clear(&e->alternatives);
        struct flow_alternative a =
        {
            .value_kind = value.value_kind,
            .value = value.value,
            .value_relation = relation,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = ctx->p_current_flow_branch,
            .p_origin_token = p_token
        };
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }
}

/*
    An if outside the code being analysed: the decision was made by the caller
    of the function (a parameter) or by the callee (a result), so its two maps,
    children of p_parent, have a loose end and are never joined. Used for an
    _Opt pointer (null / non-null) and for two pointers (same object / not).
*/
static bool flow_outside_decision(struct flow_ctx* ctx,
                                  struct flow_branch* _Opt p_parent,
                                  enum flow_branch_kind true_kind,
                                  enum flow_branch_kind false_kind,
                                  const char* _Opt p_true_label,
                                  const char* _Opt p_false_label,
                                  struct flow_branch** pp_true,
                                  struct flow_branch** pp_false)
{
    struct flow_branch* p_true = flow_ctx_arena_new(ctx, p_parent, true_kind);
    struct flow_branch* p_false = flow_ctx_arena_new(ctx, p_parent, false_kind);
    flow_tag_branch_pair(ctx, p_true, p_false);
    /* the labels are ready strings: the dump and the diagnostics print them as they are */
    if (flow_branch_set_label(p_true, p_true_label) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }
    if (flow_branch_set_label(p_false, p_false_label) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }
    *pp_true = p_true;
    *pp_false = p_false;
    return p_true != NULL && p_false != NULL;
}

/*
    p = new(), or p = new_opt() when is_opt: the pointer's alternatives and its
    pointee (none when p_pointed_type is NULL). new() is any valid object,
    local or not, it is not an allocation. An _Opt pointer splits into a
    null and a non-null map with no join: the decision was made outside, by
    the caller of a function for a parameter or by the callee for a result.
    The pointee's state is left to the caller.
*/
static bool flow_seed_pointer_new(struct flow_ctx* ctx,
                                  struct flow_key_alternatives* p_entry,
                                  const struct type* _Opt p_pointed_type,
                                  enum make_state make_state,
                                  bool is_opt,
                                  const char* _Opt p_name,
                                  const struct token* _Opt p_token,
                                  struct object** pp_pointed,
                                  struct flow_branch** pp_nonnull_map)
{
    bool ok = false;
    *pp_pointed = NULL;
    *pp_nonnull_map = NULL;
    try
    {
        struct flow_branch* p_null_map = NULL;
        struct flow_branch* p_nonnull_map = ctx->p_current_flow_branch;
        /* without both maps the two alternatives would share an origin */
        if (is_opt)
        {
            char nonnull_label[200] = { 0 };
            char null_label[200] = { 0 };
            if (p_name != NULL)
            {
                snprintf(nonnull_label, sizeof nonnull_label, "%s != null", p_name);
                snprintf(null_label, sizeof null_label, "%s == null", p_name);
            }
            if (!flow_outside_decision(ctx, ctx->p_current_flow_branch, FLOW_BRANCH_OPT_NONNULL, FLOW_BRANCH_OPT_NULL,
                                       p_name != NULL ? nonnull_label : NULL,
                                       p_name != NULL ? null_label : NULL,
                                       &p_nonnull_map, &p_null_map))
            {
                throw;
            }
        }
        if (p_nonnull_map == NULL)
        {
            throw;
        }

        struct object* p_pointed = NULL;
        if (p_pointed_type != NULL)
        {
            p_pointed = flow_ctx_object_new(ctx);
            if (p_pointed != NULL)
            {
                flow_make_object(ctx, p_pointed_type, p_pointed, make_state);
            }
        }

        flow_alternatives_clear(&p_entry->alternatives);
        if (p_null_map != NULL)
        {
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_PTR,
                .value = {.p = NULL},
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = p_null_map,
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(&p_entry->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }

        /* no pointee: a plain "non-null" alternative with no target */
        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_PTR,
            .value = {.p = p_pointed},
            .value_relation = p_pointed != NULL ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = p_nonnull_map,
            .p_origin_token = p_token
        };
        if (flow_alternatives_add(&p_entry->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }

        *pp_pointed = p_pointed;
        *pp_nonnull_map = p_nonnull_map;
        ok = true;
    }
    catch
    {
    }
    return ok;
}

static void flow_parameter_object_init_r(struct flow_ctx* ctx, struct object* p_object, const struct type* p_type, const char* _Opt p_name, const struct token* _Opt p_token, int depth, bool in_dtor);

/* p_name is how the object is printed (p, f(x)), the labels of its _Opt sides are made from it */
static void flow_parameter_object_init(struct flow_ctx* ctx, struct object* p_object, const struct type* p_type, const char* _Opt p_name, const struct token* _Opt p_token)
{
    flow_parameter_object_init_r(ctx, p_object, p_type, p_name, p_token, 0, false);
}

/* the name of p_member of the object named p_parent_name, as the dump prints it: s.m, p->m, p[0] */
static void flow_member_name(const char* _Opt p_parent_name, const struct object* p_member, struct osstream* ss)
{
    const char* member = p_member->member_designator ? p_member->member_designator : "";
    if (member[0] != 0 && member[0] != '.' && member[0] != '[')
    {
        ss_fprintf(ss, "%s", member); /* a member of a named object carries its whole path */
    }
    else if (p_parent_name != NULL && p_parent_name[0] == '*' && member[0] == '.')
    {
        ss_fprintf(ss, "%s->%s", p_parent_name + 1, member + 1);
    }
    else if (p_parent_name != NULL)
    {
        ss_fprintf(ss, "%s%s", p_parent_name, member);
    }
}

/* an _Out pointee starts UNINITIALIZED in every object, at every depth, the rests of its arrays included */
static void flow_seed_out_pointee(struct flow_ctx* ctx, struct object* p_object, const struct token* _Opt p_token)
{
    flow_array_rest(ctx, p_object);

    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
    if (e == NULL)
    {
        flow_stop_out_of_memory(ctx);
    }
    else
    {
        flow_alternatives_clear(&e->alternatives);
        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = UNINITIALIZED_VALUE},
            .value_relation = FLOW_RELATION_UNINITIALIZED,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = ctx->p_current_flow_branch,
            .p_origin_token = p_token
        };
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }

        for (struct object* p_member = p_object->members.head; p_member != NULL; p_member = p_member->next)
        {
            flow_seed_out_pointee(ctx, p_member, p_token);
        }
    }
}

static void flow_parameter_object_init_r(struct flow_ctx* ctx, struct object* p_object, const struct type* p_type, const char* _Opt p_name, const struct token* _Opt p_token, int depth, bool in_dtor)
{
    if (ctx->p_current_flow_branch == NULL)
        return;


    try
    {
        if (p_object->members.head)
        {
            struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
            if (e == NULL) throw;
            flow_alternatives_clear(&e->alternatives);
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_REF,
                .value = {.p = p_object},
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = ctx->p_current_flow_branch,
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(&e->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }

            for (struct object* p_member = p_object->members.head;
                    p_member != NULL;
                    p_member = p_member->next)
            {
                if (type_is_array(&p_member->type) && p_member->type.array_num_elements > 0 && p_member->members.head == NULL)
                {
                    continue; /* array not made yet (MAKE_STATE_ANY_LAZY_ARRAYS) */
                }
                struct osstream member_ss = { 0 };
                flow_member_name(p_name, p_member, &member_ss);
                flow_parameter_object_init_r(ctx, p_member, &p_member->type, member_ss.c_str, p_token, depth, in_dtor);
                ss_close(&member_ss);
            }
            return;
        }

        enum flow_relation relation = FLOW_RELATION_UNINITIALIZED;

        struct flow_alternative value = { 0 };
        if (type_is_pointer(&p_object->type))
        {
            value.value_kind = FLOW_VALUE_KIND_PTR;
            value.value.p = NULL;
        }
        else if (type_is_signed(&p_object->type))
        {
            value.value_kind = FLOW_VALUE_KIND_SIGNED;
            value.value.i = integer128_to_ll(p_object->value.host_integer128);
        }
        else
        {
            value.value_kind = FLOW_VALUE_KIND_UNSIGNED;
            value.value.u = integer128_to_ull(p_object->value.host_integer128);
        }

        switch (p_object->state)
        {
            case CONSTANT_VALUE_STATE_UNINITIALIZED:
                relation = FLOW_RELATION_UNINITIALIZED;
            break;

            case CONSTANT_VALUE_STATE_CONSTANT:
            case CONSTANT_VALUE_EQUAL:
                relation = FLOW_RELATION_EQUAL;
            break;

            case CONSTANT_VALUE_STATE_ANY:
                relation = FLOW_RELATION_ANY;
            break;
        }

        /*parameter are any by default*/
        relation = FLOW_RELATION_ANY;

        /* Pointer parameter initial state: with #pragma safety, non-null at entry unless _Opt => that object only, pointee ANY; _Opt => two correlated null/non-null alternatives (below). */
        if (p_type != NULL &&
                (type_is_pointer(p_type) || type_is_array(p_type)) &&
                /* only the parameter itself is non-null unless _Opt; members and pointees are nullable unless _Notnull */
                /* without -safety (standard code) there are no annotations and nothing is assumed non-null */
                ctx->ctx->options.enable_cake_contracts &&
                ((p_type->storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER) ? !type_is_opt(p_type) : type_is_nonnull(p_type)) &&
                !in_dtor)
        {
            /* Array parameters decay to pointers and are non-null too. */
            /*
                TODO decide: qualifiers inside the brackets are the adjusted pointer's
                (int a[_Opt 2] is int* _Opt a, int a[_Owner 2] is int* _Owner a, see
                type_param_array_to_pointer), but here an array parameter is always
                non-null and not an owner: a[0] on int a[_Opt 2] gives no null warning
                and int a[_Owner 2] gives no leak warning.
            */
            /*
                Only the parameter's own pointee is made here; deeper pointees stay
                "!= null" with no target and are made on demand at `->`. An _Out
                pointee is always made: its members start uninitialized.
            */
            struct type pointed_type = type_is_array(p_type)
                ? get_array_item_type(p_type)
                : type_remove_pointer(p_type);
            /*
                `struct X* _Opt p` (p itself nullable) is the _Opt-pointer branch below.
            */
            const bool make_pointee = depth == 0 || type_is_pointed_out(p_type);

            struct flow_key_alternatives* ep = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
            if (ep == NULL)
            {
                type_destroy(&pointed_type);
                throw;
            }
            struct object* p_pointed = NULL;
            struct flow_branch* p_nonnull_map = NULL;
            /* p = new(): non-null on entry, pointing exactly to its pointee; arrays are made at their first constant index, see EXPR_POSTFIX_ARRAY */
            const bool seeded =
                flow_seed_pointer_new(ctx, ep, make_pointee ? &pointed_type : NULL,
                                      type_is_pointed_out(p_type) ? MAKE_STATE_ANY : MAKE_STATE_ANY_LAZY_ARRAYS,
                                      false,
                                      p_name, p_token, &p_pointed, &p_nonnull_map);
            type_destroy(&pointed_type);
            if (!seeded)
            {
                throw;
            }
            if (p_pointed != NULL &&
                ctx->p_parameter_being_initialized != NULL &&
                p_object == &ctx->p_parameter_being_initialized->object &&
                (p_type->type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) &&
                ctx->restrict_pointees_count < (int)(sizeof ctx->restrict_pointees / sizeof ctx->restrict_pointees[0]))
            {
                /* the result cannot point into the object of a restrict parameter */
                ctx->restrict_pointees[ctx->restrict_pointees_count] = p_pointed;
                ctx->restrict_parameters[ctx->restrict_pointees_count] = ctx->p_parameter_being_initialized;
                ctx->restrict_pointees_count++;
            }

            if (p_pointed != NULL)
            {
                /*
                    _Out pointee: members start UNINITIALIZED (the callee initializes it).
                    Otherwise: ANY (unknown but valid).
                */
                if (type_is_pointed_out(p_type))
                {
                    /* an aggregate pointee keeps its own entry: its members are seeded */
                    flow_array_rest(ctx, p_pointed);
                    if (p_pointed->members.head)
                    {
                        for (struct object* p_member = p_pointed->members.head; p_member != NULL; p_member = p_member->next)
                        {
                            flow_seed_out_pointee(ctx, p_member, p_token);
                        }
                    }
                    else
                    {
                        flow_seed_out_pointee(ctx, p_pointed, p_token);
                    }
                }
                else if (depth < FLOW_PARAMETER_OBJECT_INIT_MAX_DEPTH)
                {
                    /*
                        Recurse with the pointee's real type, so a non-_Opt `T*` pointee of a
                        `T**` parameter is seeded non-null.
                    */
                    struct osstream pointee_ss = { 0 };
                    if (p_name != NULL)
                    {
                        ss_fprintf(&pointee_ss, "*%s", p_name);
                    }
                    flow_parameter_object_init_r(ctx, p_pointed, &p_pointed->type, pointee_ss.c_str, p_token, depth + 1,
                        /* a _Dtor pointee may be partially built: its pointers may be null even if _Notnull (flow.md) */
                        in_dtor || type_is_pointed_dtor(p_type));
                    ss_close(&pointee_ss);
                }
                /* Depth cap reached: members stay ANY, no recursion (self-referential types). */
            }

            return;
        }

        /* Seed an uninitialized _Opt pointer as a correlated null/non-null pair sharing origin maps with its pointee's does-not-exist/valid alternatives, so narrowing (e.g. `if (p)`) keeps both sides in sync. */

        if (relation == FLOW_RELATION_ANY &&
                p_type != NULL &&
                type_is_pointer(p_type) &&
                ((ctx->ctx->options.enable_cake_contracts && !type_is_nonnull(p_type)) || in_dtor ||
                 (!ctx->ctx->options.enable_cake_contracts && depth == 0))) /* without contracts the parameter itself may be null; deeper pointers stay ANY */
        {
            /* p = new_opt() */
            struct flow_key_alternatives* ep = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
            if (ep == NULL) throw;
            struct object* p_pointed = NULL;
            struct flow_branch* p_nonnull_map = NULL;
            struct type pointed_type = type_remove_pointer(p_type);
            const bool seeded =
                flow_seed_pointer_new(ctx, ep, &pointed_type, MAKE_STATE_ANY_LAZY_ARRAYS,
                                      true,
                                      p_name, p_token, &p_pointed, &p_nonnull_map);
            type_destroy(&pointed_type);
            if (!seeded || p_nonnull_map == NULL)
            {
                throw;
            }
            if (p_pointed != NULL &&
                ctx->p_parameter_being_initialized != NULL &&
                p_object == &ctx->p_parameter_being_initialized->object &&
                (p_type->type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) &&
                ctx->restrict_pointees_count < (int)(sizeof ctx->restrict_pointees / sizeof ctx->restrict_pointees[0]))
            {
                /* the result cannot point into the object of a restrict parameter */
                ctx->restrict_pointees[ctx->restrict_pointees_count] = p_pointed;
                ctx->restrict_parameters[ctx->restrict_pointees_count] = ctx->p_parameter_being_initialized;
                ctx->restrict_pointees_count++;
            }

            if (p_pointed != NULL)
            {
                /* Write both p_pointed alternatives (normal init from p_nonnull_map, does_not_exist from p_null_map) directly and atomically instead of via flow_parameter_object_init, which either loses the origin stamp (NULL type) or overwrites the entry before it's stamped (real type, recursive expansion). */

                struct flow_key_alternatives* eo = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_pointed);
                if (eo == NULL) throw;
                flow_alternatives_clear(&eo->alternatives);

                /* Non-null arm: ANY state, correlated with p_nonnull_map. */

                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = ANY_VALUE},
                    .value_relation = FLOW_RELATION_ANY,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = p_nonnull_map,
                    .p_origin_token = p_token
                };

                /* a pointer pointee is a pointer value; a _Notnull one (`T* _Notnull* _Opt p`) is non-null once p is, with no target yet (made on demand) */
                if (type_is_pointer(&p_pointed->type))
                {
                    a.value_kind = FLOW_VALUE_KIND_PTR;
                    a.value.p = NULL;
                    a.value_relation = (ctx->ctx->options.enable_cake_contracts && type_is_nonnull(&p_pointed->type) && !in_dtor) ? FLOW_RELATION_NOT_EQUAL : FLOW_RELATION_ANY;
                }
                if (flow_alternatives_add(&eo->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }

                /*
                    p_pointed's members are not seeded here: after narrowing they follow their
                    own declared nullability (pattern2-member-through-narrowed-opt.c), and
                    seeding them on self-referential types breaks arena/origin state
                    (do-while-nested-if-unrelated-narrow.c).
                */
            }
        }
        else
        {
            /*
                A plain non-pointer value (or any value with nullable checking
                disabled) is seeded as unknown (ANY), never UNINITIALIZED: scalar
                parameters, call results and members reached this way hold some
                value.
            */
            struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object);
            if (e == NULL) throw;
            flow_alternatives_clear(&e->alternatives);
            struct flow_alternative a =
            {
                .value_kind = value.value_kind,
                .value = value.value,
                .value_relation = FLOW_RELATION_ANY,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = ctx->p_current_flow_branch,
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(&e->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }
    catch
    {
    }
}

static void flow_seed_aggregate_from_init_exprs(struct flow_ctx* ctx, struct object* p_object)
{
    if (p_object->members.head)
    {
        for (struct object* m = p_object->members.head; m != NULL; m = m->next)
            flow_seed_aggregate_from_init_exprs(ctx, m);
        return;
    }

    /*
        Copy a non-constant initializer's flow state into its leaf member
        (owner members are moved from their source), e.g.
        `.p_token_begin = p->first_token`.
    */
    const bool seedable_member =
        type_is_integer(&p_object->type) ||
        type_is_pointer(&p_object->type);

    if (p_object->p_init_expression != NULL &&
            seedable_member &&
            p_object->state != CONSTANT_VALUE_STATE_CONSTANT &&
            p_object->state != CONSTANT_VALUE_EQUAL)
    {
        flow_check_object_init_assigment(ctx,
                                         p_object->p_init_expression,
                                         p_object,
                                         &p_object->p_init_expression->object,
                                         INIT_OBJ,
                                         false,
                                         false);
    }
}

static void flow_visit_init_declarator(struct flow_ctx* ctx, struct init_declarator* p_init_declarator)
{
    flow_visit_declarator(ctx, p_init_declarator->p_declarator);

    /* like file scope, a static without initializer is seeded as ANY on first use */
    const bool is_static_without_initializer =
        p_init_declarator->initializer == NULL &&
        !is_automatic_variable(p_init_declarator->p_declarator->object.type.storage_class_specifier_flags);

    if (is_static_without_initializer && !type_is_function(&p_init_declarator->p_declarator->object.type))
    {
        /* seeded on first use, but its arrays get their rests here */
        flow_make_array_rests(ctx, &p_init_declarator->p_declarator->object);
    }

    if (!type_is_function(&p_init_declarator->p_declarator->object.type) &&
            !is_static_without_initializer)
    {
        const struct declaration_specifiers* p_specifiers =
            p_init_declarator->p_declarator->declaration_specifiers;

        flow_object_init(ctx,
                         &p_init_declarator->p_declarator->object,
                         p_specifiers != NULL ?
                         p_specifiers->first_token :
                         p_init_declarator->p_declarator->first_token_opt);
    }

    if (p_init_declarator->initializer)
    {
        if (p_init_declarator->initializer->assignment_expression)
        {
            struct expression* p_init_expr = p_init_declarator->initializer->assignment_expression;
            const struct expression* p_saved_owner_sink = ctx->p_owner_sink;
            ctx->p_owner_sink = flow_owner_sink_of(&p_init_declarator->p_declarator->object.type, p_init_expr);
            flow_visit_expression(ctx, p_init_expr);
            ctx->p_owner_sink = p_saved_owner_sink;
            flow_check_object_init_assigment(ctx,
                                             p_init_declarator->initializer->assignment_expression,
                                             &p_init_declarator->p_declarator->object,
                                             &p_init_expr->object,
                                             INIT_OBJ,
                                             false,
                                             false
            );

            flow_apply_alloc_contract_to_dest(ctx,
                                              &p_init_declarator->p_declarator->object.type,
                                              &p_init_declarator->p_declarator->object,
                                              p_init_expr);
            /* flow_check_rhs_value(ctx, &p_init_declarator->p_declarator->type, p_init_expr); */
            /* flow_assign_rhs_to_lhs(ctx, &p_init_declarator->p_declarator->object, p_init_expr); */
        }
        else if (p_init_declarator->initializer->braced_initializer)
        {
            struct object* p_aggregate = &p_init_declarator->p_declarator->object;

            /* 1. Visit the whole braced initializer – evaluates all RHS expressions. */
            flow_visit_bracket_initializer_list(ctx, p_init_declarator->initializer->braced_initializer);

            /*
                2. Seed members set by non-constant initializers from those
                expressions' flow3 values (constant members already seeded).
            */
            flow_seed_aggregate_from_init_exprs(ctx, p_aggregate);

            /* 3. Zero‑initialise any scalar members not explicitly set. */
            if (type_is_struct_or_union(&p_aggregate->type))
            {
                /* flow_zero_initialize_uninitialized_members(ctx, p_aggregate, line); */
            }
        }
    }
}

static void flow_visit_init_declarator_list(struct flow_ctx* ctx, struct init_declarator_list* p_init_declarator_list);

static void flow_visit_declaration_specifiers(struct flow_ctx* ctx, struct declaration_specifiers* p_declaration_specifiers);

static void flow_visit_simple_declaration(struct flow_ctx* ctx, struct simple_declaration* p_simple_declaration)
{
    if (p_simple_declaration->p_declaration_specifiers)
    {
        flow_visit_declaration_specifiers(ctx, p_simple_declaration->p_declaration_specifiers);
    }
    flow_visit_init_declarator_list(ctx, &p_simple_declaration->init_declarator_list);
}


static void flow_alternative_describe_value(struct osstream* ss, const struct flow_alternative* alt, bool is_pointer);
static void flow_findings_join(struct flow_ctx* ctx);
static void flow_findings_end(struct flow_ctx* ctx);
static void flow_finding_record(struct flow_ctx* ctx,
                                const struct object* p_object,
                                enum diagnostic_id diagnostic_id,
                                const struct marker* p_marker,
                                const struct flow_alternative* p_alternative,
                                const struct flow_branch* _Opt p_path_map,
                                const char* message);

/* Warning 85: records every value of p_object that settles p_cond. True when one was recorded. */
static bool flow_record_truth_witnesses(struct flow_ctx* ctx,
                                        const struct expression* p_cond,
                                        const struct expression* p_explained,
                                        const struct object* p_object,
                                        const struct flow_alternative* _Opt p_ref,
                                        int known,
                                        int depth)
{
    bool recorded = false;

    /* REF chains are acyclic in practice; the cap is a safety net */
    const struct flow_key_alternatives* p_entry =
        depth > 10 ? NULL : flow_branch_search_up(ctx->p_current_flow_branch, p_object);

    for (int i = 0; p_entry != NULL && i < p_entry->alternatives.size; i++)
    {
        const struct flow_alternative* alt = p_entry->alternatives.data[i]; //lint 33

        if (flow_alternative_is_dead(alt) ||
            (p_ref != NULL && !flow_ref_sees_value(p_ref, alt)))
        {
            continue;
        }

        if (alt->value_kind == FLOW_VALUE_KIND_REF)
        {
            if (alt->value.p != NULL &&
                flow_record_truth_witnesses(ctx, p_cond, p_explained, alt->value.p, alt, known, depth + 1))
            {
                recorded = true;
            }
            continue;
        }

        /* a literal or unknown operand has no tracked state: the other side explains */
        if (p_explained != p_cond &&
            (alt->value_relation == FLOW_RELATION_ANY ||
             alt->value_relation == FLOW_RELATION_UNINITIALIZED))
        {
            continue;
        }

        const struct marker marker =
        {
            .p_token_begin = p_cond->first_token,
            .p_token_end = p_cond->last_token
        };

        struct osstream message = { 0 };
        ss_fprintf(&message, "condition is always %s", known ? "true" : "false");

        if (p_explained != p_cond)
        {
            /* "because '<the condition>' is 0" would only repeat the condition */
            struct osstream name_ss = { 0 };
            flow_expression_to_string(p_explained, &name_ss);
            ss_fprintf(&message, " because '%s' is ", name_ss.c_str ? name_ss.c_str : "");
            flow_alternative_describe_value(&message, alt, type_is_pointer(&p_explained->object.type));
            ss_close(&name_ss);
        }

        /* where the value was set, when it is not on the condition's line */
        if (alt->p_origin_token != NULL &&
            alt->p_origin_token->token_origin == p_cond->first_token->token_origin &&
            alt->p_origin_token->line != p_cond->first_token->line)
        {
            ss_fprintf(&message, " (see line %d)", alt->p_origin_token->line);
        }

        flow_finding_record(ctx, &p_cond->object, W_FLOW_CONDITION_KNOWN_AT_COMPILE_TIME, &marker,
                            alt, alt->p_origin_map, message.c_str ? message.c_str : "");
        ss_close(&message);
        recorded = true;
    }

    return recorded;
}

/* the value one alternative holds, in words ("null", "not 0", "greater than 3"); no internal state */
static void flow_alternative_describe_value(struct osstream* ss, const struct flow_alternative* alt, bool is_pointer)
{
    if (alt->value_kind == FLOW_VALUE_KIND_PTR || alt->value_kind == FLOW_VALUE_KIND_REF)
    {
        /* a pointer that holds an object's address */
        const bool is_null = alt->value.p == NULL;
        const bool equal = alt->value_relation == FLOW_RELATION_EQUAL;
        ss_fprintf(ss, "%s", (equal == is_null) ? "null" : "not null");
        return;
    }

    char number[32] = { 0 };
    if (alt->value_kind == FLOW_VALUE_KIND_UNSIGNED)
        snprintf(number, sizeof number, "%llu", alt->value.u);
    else
        snprintf(number, sizeof number, "%lld", alt->value.i);

    const bool is_zero = strcmp(number, "0") == 0;
    const char* value = is_pointer && is_zero ? "null" : number;

    switch (alt->value_relation)
    {
        case FLOW_RELATION_EQUAL:         ss_fprintf(ss, "%s", value); break;
        case FLOW_RELATION_NOT_EQUAL:     ss_fprintf(ss, "not %s", value); break;
        case FLOW_RELATION_GREATER:       ss_fprintf(ss, "greater than %s", value); break;
        case FLOW_RELATION_GREATER_EQUAL: ss_fprintf(ss, "greater than or equal to %s", value); break;
        case FLOW_RELATION_LESS:          ss_fprintf(ss, "less than %s", value); break;
        case FLOW_RELATION_LESS_EQUAL:    ss_fprintf(ss, "less than or equal to %s", value); break;
        case FLOW_RELATION_ANY:           ss_fprintf(ss, "unknown"); break;
        case FLOW_RELATION_UNINITIALIZED: ss_fprintf(ss, "uninitialized"); break;
    }
}


/* ==, !=, <, <=, >, >=, && and ||: each reports its own known result (warning 85) where it is evaluated */
static bool flow_expression_is_comparison(const struct expression* p)
{
    return p->expression_type == EXPR_EQUALITY_EQUAL ||
        p->expression_type == EXPR_EQUALITY_NOT_EQUAL ||
        p->expression_type == EXPR_RELATIONAL_BIGGER_THAN ||
        p->expression_type == EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN ||
        p->expression_type == EXPR_RELATIONAL_LESS_THAN ||
        p->expression_type == EXPR_RELATIONAL_LESS_OR_EQUAL_THAN ||
        p->expression_type == EXPR_LOGICAL_AND ||
        p->expression_type == EXPR_LOGICAL_OR;
}

/* Warning 85 for a condition, or for any comparison (called where it is evaluated): a known result is suspicious. */
static void flow_check_condition_known_at_compile_time(struct flow_ctx* ctx,
                                                       const struct expression* p_cond)
{
    if (ctx->expression_is_not_evaluated ||
        (ctx->p_current_flow_branch != NULL && ctx->p_current_flow_branch->is_unreachable))
    {
        return;
    }

    /* constant expression: already handled by the parser (warning 44) */
    if (object_has_constant_value(&p_cond->object))
    {
        return;
    }

    if (ctx->iteration_pass != 0)
    {
        /*
            Inside a loop body the state is one iteration's, and the next
            iteration can contradict it: a counter the body increments, a
            pointer the body advances. Saying "always" there is exactly the
            claim this pass is not entitled to make.
        */
        return;
    }

    /*
        Same question compile_assert's check_object_true asks, with a different
        answer shape: that one reports every alternative it cannot prove true,
        one diagnostic each, and explains why; this one stays silent unless the
        whole set agrees.
    */
    const int known = flow_object_truth(ctx->p_current_flow_branch, &p_cond->object, NULL, 0);
    if (known == -1)
    {
        return;
    }

    const struct marker marker =
    {
        .p_token_begin = p_cond->first_token,
        .p_token_end = p_cond->last_token
    };

    /*
        For a comparison, the fact that settles it lives in the operands, not in
        the folded result: the result's own state was recorded at the condition
        itself, so reporting it would just point back at the line the reader is
        already looking at. Explain the operand instead.
    */
    bool recorded = false;

    flow_findings_join(ctx);

    if (flow_expression_is_comparison(p_cond))
    {
        const struct expression* operands[2] = { p_cond->left, p_cond->right };

        for (int i = 0; i < 2; i++)
        {
            if (!recorded && operands[i] != NULL)
            {
                recorded = flow_record_truth_witnesses(ctx, p_cond, operands[i], &operands[i]->object, NULL, known, 0);
            }
        }
    }

    if (!recorded)
    {
        recorded = flow_record_truth_witnesses(ctx, p_cond, p_cond, &p_cond->object, NULL, known, 0);
    }

    flow_findings_end(ctx);

    if (!recorded)
    {
        /*
            flow_object_truth found a settled value, so an alternative normally
            exists; if it does not, still report the conclusion.
        */
        diagnostic(W_FLOW_CONDITION_KNOWN_AT_COMPILE_TIME, ctx->ctx, NULL, &marker,
                   "condition is always %s", known ? "true" : "false");
    }
}

/* Warning 85 for `L && R` / `L || R`, unless an operand already has a known result (reported there, or decides the whole). */
static void flow_check_logical_known_at_compile_time(struct flow_ctx* ctx, const struct expression* p_expression)
{
    assert(p_expression->left != NULL);
    assert(p_expression->right != NULL);

    if (flow_object_truth(ctx->p_current_flow_branch, &p_expression->left->object, NULL, 0) != -1 ||
        flow_object_truth(ctx->p_current_flow_branch, &p_expression->right->object, NULL, 0) != -1) //lint 33 33 assert line 1465, 1466
    {
        return;
    }
    flow_check_condition_known_at_compile_time(ctx, p_expression);
}

static void flow_check_limits(struct flow_ctx* ctx, const struct token* p_token);

/* first item of a secondary block that is a compound statement; NULL otherwise: only a compound reports warning 68, as in flow_visit_compound_statement */
static const struct token* flow_secondary_block_first_token(const struct secondary_block* p_block)
{
    const struct unlabeled_statement* p_unlabeled = p_block->statement->unlabeled_statement;
    if (p_unlabeled != NULL &&
        p_unlabeled->primary_block != NULL &&
        p_unlabeled->primary_block->compound_statement != NULL)
    {
        const struct block_item* p_head = p_unlabeled->primary_block->compound_statement->block_item_list.head;
        return (p_head != NULL && p_head->label == NULL) ? p_head->first_token : NULL;
    }
    return NULL;
}

/* visits an arm of an if; an arm its condition never takes is reported here, naming the condition */
static void flow_visit_if_arm(struct flow_ctx* ctx,
                              struct flow_branch* _Opt p_arm,
                              const struct flow_branch* _Opt p_before,
                              struct secondary_block* _Opt p_block,
                              const struct expression* _Opt p_condition,
                              bool is_true_arm,
                              bool other_arm_reachable)
{
    /* when both arms are dead the condition itself ends the path: not "never true", the block reports it */
    if (p_arm != NULL && p_arm->is_unreachable && p_arm != p_before && other_arm_reachable &&
        p_before != NULL && !p_before->is_unreachable &&
        p_block != NULL && p_condition != NULL)
    {
        const struct token* p_first = flow_secondary_block_first_token(p_block);
        if (p_first == NULL)
        {
            /* no item to report: visited as before */
            ctx->p_current_flow_branch = p_arm;
            flow_visit_secondary_block(ctx, p_block);
            return;
        }
        const struct marker m = { .p_token_begin = p_first, .p_token_end = p_first };
        struct osstream cond_ss = { 0 };
        flow_expression_to_string(p_condition, &cond_ss);
        /* a pointer is said null or non-null, as in the "Assuming" notes */
        const char* never;
        if (type_is_pointer(&p_condition->object.type))
            never = is_true_arm ? "is always null" : "is never null";
        else
            never = is_true_arm ? "is never true" : "is never false";
        if (diagnostic(W_FLOW_UNREACHABLE_CODE, ctx->ctx, NULL, &m,
                       "unreachable code: '%s' %s",
                       cond_ss.c_str ? cond_ss.c_str : "", never))
        {
            const struct marker cond_marker = { .p_token_begin = p_condition->first_token, .p_token_end = p_condition->last_token };
            diagnostic(W_LOCATION, ctx->ctx, NULL, &cond_marker, "see '%s'", cond_ss.c_str ? cond_ss.c_str : "");
        }
        ss_close(&cond_ss);

        /* the body runs under a dead child, so the block does not report it again */
        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_arm, is_true_arm ? FLOW_BRANCH_TRUE_BRANCH : FLOW_BRANCH_FALSE_BRANCH);
        if (p_dead != NULL)
        {
            p_arm = p_dead;
        }
    }
    ctx->p_current_flow_branch = p_arm;
    flow_visit_secondary_block(ctx, p_block);
}

static void flow_visit_if_statement(struct flow_ctx* ctx, struct selection_statement* p_selection_statement)
{
    try
    {
        if (p_selection_statement->last_token == NULL)
            throw;

        if (p_selection_statement->p_init_statement &&
                p_selection_statement->p_init_statement->p_expression_statement)
        {
            flow_visit_expression_statement(ctx, p_selection_statement->p_init_statement->p_expression_statement);
        }

        if (p_selection_statement->p_init_statement &&
                p_selection_statement->p_init_statement->p_simple_declaration)
        {
            flow_visit_simple_declaration(ctx, p_selection_statement->p_init_statement->p_simple_declaration);
        }

        struct expression* p_hidden_expression = NULL;

        struct flow_true_false_branches cond_pair = { 0 };

        if (p_selection_statement->condition &&
                p_selection_statement->condition->expression)
        {
            cond_pair = flow_visit_condition(ctx, p_selection_statement->condition->expression);
        }

        if (p_selection_statement->condition &&
                p_selection_statement->condition->p_init_declarator)
        {
            flow_visit_init_declarator(ctx, p_selection_statement->condition->p_init_declarator);
        }

        if (p_selection_statement->condition &&
                p_selection_statement->condition->expression == NULL &&
                p_selection_statement->condition->p_init_declarator != NULL)
        {
            if (p_selection_statement->p_hidden_expression == NULL)
            {
                p_selection_statement->p_hidden_expression = calloc(1, sizeof(struct expression));
                if (p_selection_statement->p_hidden_expression == NULL)
                {
                    flow_stop_out_of_memory(ctx);
                    throw;
                }
            }
            p_hidden_expression = p_selection_statement->p_hidden_expression;
            p_hidden_expression->expression_type = EXPR_PRIMARY_DECLARATOR;
            p_hidden_expression->declarator = p_selection_statement->condition->p_init_declarator->p_declarator;
            assert(p_selection_statement->condition->p_init_declarator->p_declarator->first_token_opt != NULL);
            p_hidden_expression->first_token = p_selection_statement->condition->p_init_declarator->p_declarator->first_token_opt; //lint 35 35 assert line 1526
            p_hidden_expression->last_token = p_hidden_expression->first_token; //lint 35 35 35 35 assert line 1526
            cond_pair = flow_visit_expression(ctx, p_hidden_expression);
        }

        assert(p_selection_statement->first_token->type == TK_KEYWORD_IF);

        if (ctx->p_current_flow_branch == NULL)
            return;

        struct flow_branch* p_before = ctx->p_current_flow_branch;

        /*
            Non-narrowing conditions return the identity pair (or none at all);
            force two distinct arm maps so branch-body writes cannot leak
            unconditionally into the state after the if.
        */
        const struct expression* p_if_cond = NULL;
        if (p_selection_statement->condition != NULL)
        {
            if (p_selection_statement->condition->expression != NULL)
            {
                p_if_cond = p_selection_statement->condition->expression;
            }
            else if (p_hidden_expression != NULL)
            {
                p_if_cond = p_hidden_expression;
            }
        }
        /* a comparison is checked where it is evaluated, condition or not */
        if (p_if_cond != NULL && !flow_expression_is_comparison(skip_parenthesis(p_if_cond)))
        {
            flow_check_condition_known_at_compile_time(ctx, p_if_cond);
        }

        cond_pair = flow_ensure_branch_pair(ctx, p_before, cond_pair, p_if_cond);

        /* the condition marks the arm it can never take unreachable; read before the bodies mark theirs */
        const bool cond_always_true = cond_pair.p_false != NULL && cond_pair.p_false->is_unreachable;
        const bool cond_always_false = cond_pair.p_true != NULL && cond_pair.p_true->is_unreachable;

        /*
            Values the condition kept can say which side of an earlier branch each
            arm is on (same condition tested twice, `if (p)` after `p = c ? &i : 0`),
            so values from the other side stay out of the arm.
        */
        if (cond_pair.p_true != NULL && cond_pair.p_false != NULL &&
                cond_pair.p_true != cond_pair.p_false)
        {
            flow_branch_derive_implied_facts(cond_pair.p_true, p_before);
            flow_branch_derive_implied_facts(cond_pair.p_false, p_before);
        }

        const struct flow_branch* p_only_arm = NULL;
        flow_visit_if_arm(ctx, cond_pair.p_true, p_before, p_selection_statement->secondary_block, p_if_cond, true, !cond_always_true);

        /* an arm whose every path jumped away is unreachable at its end, also without a trailing jump (an endless loop, a switch that returns in every case) */
        const bool true_reached_the_end = !cond_always_false &&
            !secondary_block_ends_with_jump(p_selection_statement->secondary_block) &&
            !(cond_pair.p_true != NULL && cond_pair.p_true->is_unreachable);

        if (p_selection_statement->else_secondary_block_opt)
        {
            flow_visit_if_arm(ctx, cond_pair.p_false, p_before, p_selection_statement->else_secondary_block_opt, p_if_cond, false, !cond_always_false);

            /* the merges of a long else-if chain run back to back, with no block item between them */
            flow_check_limits(ctx, p_selection_statement->first_token);
            if (ctx->stopped)
            {
                ctx->p_current_flow_branch = p_before;
                return;
            }

            const bool false_reached_the_end = !cond_always_true &&
                !secondary_block_ends_with_jump(p_selection_statement->else_secondary_block_opt) &&
                !(cond_pair.p_false != NULL && cond_pair.p_false->is_unreachable);

            /*
                A null branch map means the arena had no map to give; read it as an
                arm with no outcome to merge and leave p_before as-is.
            */
            if (cond_pair.p_true != NULL && cond_pair.p_false != NULL)
            {
                if (true_reached_the_end && false_reached_the_end)
                {
                    if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else if (true_reached_the_end)
                {
                    if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_true) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    p_only_arm = cond_pair.p_true;
                }
                else if (false_reached_the_end)
                {
                    if (flow_branch_merge_a_b(p_before, cond_pair.p_false, cond_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    p_only_arm = cond_pair.p_false;
                }
                else
                {
                    /* both jump: nothing after the if is reached from here */
                    p_before->is_unreachable = true;
                }
            }
        }
        else
        {
            /* no else: false path is already narrowed in cond_pair.p_false */
            if (cond_pair.p_true != NULL && cond_pair.p_false != NULL)
            {
                if (cond_always_true)
                {
                    if (true_reached_the_end)
                    {
                        if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_true) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                    else
                    {
                        p_before->is_unreachable = true;
                    }
                }
                else if (true_reached_the_end)
                {
                    if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else
                {
                    if (flow_branch_merge_a_b(p_before, cond_pair.p_false, cond_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    p_only_arm = cond_pair.p_false;
                }
            }
        }

        /* a path that left for an open join (break, continue, throw, goto) did not pass this if */
        if (ctx->break_join_reached || ctx->continue_join_reached || ctx->throw_join_reached || ctx->labels_size > 0)
        {
            p_only_arm = NULL;
        }

        /* the other arm returned (`if (!c) return;`): what follows is on the side of the arm that stayed */
        const int fact_capacity = (int)(sizeof p_before->implied_facts.data / sizeof p_before->implied_facts.data[0]);
        for (int fact_index = -1; p_only_arm != NULL && fact_index < p_only_arm->implied_facts.count; fact_index++)
        {
            /* index -1 is the arm's own side, the others its implied facts */
            const int branch_id = fact_index < 0 ? p_only_arm->branch_id : p_only_arm->implied_facts.data[fact_index].branch_id;
            const enum flow_branch_kind kind = fact_index < 0 ? p_only_arm->kind : p_only_arm->implied_facts.data[fact_index].kind;
            if (branch_id != 0 &&
                    flow_chain_side_of(p_before, branch_id) == FLOW_BRANCH_ROOT &&
                    p_before->implied_facts.count < fact_capacity)
            {
                p_before->implied_facts.data[p_before->implied_facts.count].branch_id = branch_id;
                p_before->implied_facts.data[p_before->implied_facts.count].kind = kind;
                p_before->implied_facts.count++;
            }
        }

        ctx->p_current_flow_branch = p_before;

        /* the objects of the init-statement and of the condition leave with the if, after its arms joined */
        flow_exit_block_visit_defer_list(ctx, &p_selection_statement->defer_list,
                                         p_selection_statement->last_token);

        flow_defer_list_set_end_of_lifetime(ctx, &p_selection_statement->defer_list,
                                            p_selection_statement->last_token);
    }
    catch
    {

    }
}

static void flow_visit_try_statement(struct flow_ctx* ctx, struct try_statement* p_try_statement)
{
    struct flow_branch* p_throw_join_map_old = ctx->p_throw_join_map;
    const bool throw_join_reached_old = ctx->throw_join_reached;

    if (ctx->p_current_flow_branch == NULL)
        return;

    struct flow_branch* p_before = ctx->p_current_flow_branch;

    /* throw paths are accumulated into this map */
    struct flow_branch* p_throw_join = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_THROW_JOIN);
    if (p_throw_join == NULL)
        return; /* no map to work with */

    ctx->p_throw_join_map = p_throw_join;
    ctx->throw_join_reached = false;

    /* --- visit the try body --- */
    struct flow_branch* p_try_branch = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_TRY_BRANCH);
    /*
        Finishing the try and throwing never happen on the same path:
        `try { p = f(); } catch { delete(p); p = 0; } if (p) p->x;` reads x from
        the try side only. Each throw copies its values under the throw join
        (the catch too), so no value there has a try origin.
    */
    flow_tag_branch_pair(ctx, p_try_branch, p_throw_join);
    if (p_try_branch == NULL)
    {
        /* no map to work with: the enclosing try gets its join back */
        ctx->p_throw_join_map = p_throw_join_map_old;
        ctx->throw_join_reached = throw_join_reached_old;
        return;
    }

    ctx->p_current_flow_branch = p_try_branch;
    flow_visit_secondary_block(ctx, p_try_statement->secondary_block);

    /*
        Restore the enclosing throw-join before the catch body: a throw inside
        catch propagates to the enclosing try, not to this one.
    */
    ctx->p_throw_join_map = p_throw_join_map_old;
    const bool throw_join_reached = ctx->throw_join_reached;
    ctx->throw_join_reached = throw_join_reached_old;

    const bool try_reached_the_end = !secondary_block_ends_with_jump(p_try_statement->secondary_block);
    /* the catch runs only after a throw of this try */
    const bool catch_reached_the_end = throw_join_reached &&
        !secondary_block_ends_with_jump(p_try_statement->catch_secondary_block_opt);

    if (p_try_statement->catch_secondary_block_opt)
    {
        /* --- visit the catch body, starting from the throw-join map --- */
        struct flow_branch* p_catch_branch = flow_ctx_arena_new(ctx, p_throw_join, FLOW_BRANCH_CATCH_BRANCH);
        if (p_catch_branch != NULL && !throw_join_reached)
        {
            /* no throw: the catch body is dead code */
            p_catch_branch->is_unreachable = true;
        }
        ctx->p_current_flow_branch = p_catch_branch;

        flow_visit_secondary_block(ctx, p_try_statement->catch_secondary_block_opt);

        /* No catch map (arena empty): treat as an empty catch arm. */
        if (try_reached_the_end && catch_reached_the_end && p_catch_branch != NULL)
        {
            if (flow_branch_merge_a_b(p_before, p_try_branch, p_catch_branch) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else if (try_reached_the_end)
        {
            /* catch jumps away (or has no map); only the try-branch outcome matters */
            if (flow_branch_merge_a_b(p_before, p_try_branch, p_try_branch) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else if (catch_reached_the_end && p_catch_branch != NULL)
        {
            /* try jumps away; only the catch-branch outcome matters */
            if (flow_branch_merge_a_b(p_before, p_catch_branch, p_catch_branch) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else
        {
            /* both jump: nothing reaches past the try */
            p_before->is_unreachable = true;
        }
    }
    else
    {
        /*
            No catch block: the state at the throw point is a possible outcome
            after the try, as is the end of the try body; both are merged.
        */
        /*
            Pre-filled with p_before so no element is ever indeterminate; only
            the first num_arms entries are read.
        */
        const struct flow_branch* arms[2] = { p_before, p_before };
        int num_arms = 0;
        if (try_reached_the_end)
        {
            arms[num_arms++] = p_try_branch;
        }
        if (throw_join_reached)
        {
            arms[num_arms++] = p_throw_join;
        }
        if (num_arms > 0)
        {
            if (flow_branch_merge_arms(p_before, arms, num_arms) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }

    ctx->p_current_flow_branch = p_before;
    /*
        ctx->p_throw_join_map was already restored before the catch body
        was visited, above.
    */
}

static void flow_visit_switch_statement(struct flow_ctx* ctx, struct selection_statement* p_selection_statement)
{
    /* Saved outside the try so the catch below restores them on every exit. */
    struct flow_branch* old_p_initial_map = ctx->p_initial_map;
    struct flow_branch* old_p_break_join_map = ctx->p_break_join_map;
    const bool old_break_join_reached = ctx->break_join_reached;
    const struct expression* old_p_switch_condition = ctx->p_switch_condition;
    const bool old_switch_is_constant = ctx->switch_is_constant;
    const struct label* old_p_switch_live_label = ctx->p_switch_live_label;
    const bool old_switch_case_dead = ctx->switch_case_dead;

    try
    {
        if (ctx->p_current_flow_branch == NULL)
        {
            throw;
        }

        struct flow_branch* p_before = ctx->p_current_flow_branch;
        struct flow_branch* p_body = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_SWITCH_BODY);
        struct flow_branch* p_break_join = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_BREAK_JOIN);
        if (p_body == NULL || p_break_join == NULL)
        {
            throw; /* no map to work with */
        }

        if (p_selection_statement->p_init_statement &&
                p_selection_statement->p_init_statement->p_expression_statement)
        {
            flow_visit_expression_statement(ctx, p_selection_statement->p_init_statement->p_expression_statement);
        }

        if (p_selection_statement->p_init_statement &&
                p_selection_statement->p_init_statement->p_simple_declaration)
        {
            flow_visit_simple_declaration(ctx, p_selection_statement->p_init_statement->p_simple_declaration);
        }

        if (p_selection_statement->condition &&
                p_selection_statement->condition->expression)
        {
            flow_visit_condition(ctx, p_selection_statement->condition->expression);
        }

        if (p_selection_statement->condition &&
                p_selection_statement->condition->p_init_declarator)
        {
            flow_visit_init_declarator(ctx, p_selection_statement->condition->p_init_declarator);
        }

        ctx->p_initial_map = p_before;
        ctx->p_break_join_map = p_break_join;
        ctx->break_join_reached = false;

        /* every object the condition refers to (`x`, `s->kind`, `*p` with several targets) is narrowed at each case */
        ctx->p_switch_condition = NULL;
        if (p_selection_statement->condition &&
                p_selection_statement->condition->expression)
        {
            ctx->p_switch_condition = p_selection_statement->condition->expression;
        }

        /* switch (5): only the matching case (or default) runs; the others do not reach the end */
        ctx->switch_is_constant = false;
        ctx->p_switch_live_label = NULL;
        ctx->switch_case_dead = false;
        if (p_selection_statement->condition &&
                p_selection_statement->condition->expression &&
                object_has_constant_value(&p_selection_statement->condition->expression->object))
        {
            ctx->switch_is_constant = true;
            ctx->p_switch_live_label = case_label_list_find(ctx->ctx, &p_selection_statement->label_list,
                                                            &p_selection_statement->condition->expression->object);
            if (ctx->p_switch_live_label == NULL)
                ctx->p_switch_live_label = case_label_list_find_default(&p_selection_statement->label_list);
        }

        ctx->p_current_flow_branch = p_body;
        flow_visit_secondary_block(ctx, p_selection_statement->secondary_block);

        bool reached_the_end = !ctx->switch_case_dead &&
            !secondary_block_ends_with_jump(p_selection_statement->secondary_block);

        {
            /*
                Pre-filled with p_before so no element is ever indeterminate;
                only the first num_arms entries are read.
            */
            const struct flow_branch* arms[3] = { p_before, p_before, p_before };
            int num_arms = 0;
            if (ctx->p_current_flow_branch == NULL)
            {
                throw;
            }

            /* without default, no case matching skips the body: p_before is an outcome */
            if (ctx->switch_is_constant ? ctx->p_switch_live_label == NULL :
                    case_label_list_find_default(&p_selection_statement->label_list) == NULL)
            {
                arms[num_arms++] = p_before;
            }

            if (reached_the_end)
            {
                arms[num_arms++] = ctx->p_current_flow_branch;
            }
            if (ctx->break_join_reached)
            {
                arms[num_arms++] = p_break_join;
            }
            if (num_arms > 0)
            {
                if (flow_branch_merge_arms(p_before, arms, num_arms) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            else
            {
                /* every case jumps away and there is a default: nothing reaches past the switch */
                p_before->is_unreachable = true;
            }
        }

        ctx->p_current_flow_branch = p_before;

        if (p_selection_statement->secondary_block != NULL)
        {
            flow_exit_block_visit_defer_list(ctx, &p_selection_statement->defer_list,
                                             p_selection_statement->secondary_block->last_token);

            flow_defer_list_set_end_of_lifetime(ctx, &p_selection_statement->defer_list,
                                                p_selection_statement->secondary_block->last_token);
        }
    }
    catch
    {
    }

    /* restore */
    ctx->p_initial_map = old_p_initial_map;
    ctx->p_break_join_map = old_p_break_join_map;
    ctx->break_join_reached = old_break_join_reached;
    ctx->p_switch_condition = old_p_switch_condition;
    ctx->switch_is_constant = old_switch_is_constant;
    ctx->p_switch_live_label = old_p_switch_live_label;
    ctx->switch_case_dead = old_switch_case_dead;
}

static void flow_visit_selection_statement(struct flow_ctx* ctx, struct selection_statement* p_selection_statement)
{
    if (p_selection_statement->first_token->type == TK_KEYWORD_IF)
    {
        flow_visit_if_statement(ctx, p_selection_statement);
    }
    else if (p_selection_statement->first_token->type == TK_KEYWORD_SWITCH)
    {
        flow_visit_switch_statement(ctx, p_selection_statement);
    }
    else
    {
        assert(false);
    }

    if (p_selection_statement->lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_selection_statement->lint_token);
    }

}

static void flow_visit_compound_statement(struct flow_ctx* ctx, struct compound_statement* p_compound_statement);
static void flow_visit_compound_statement_core(struct flow_ctx* ctx, struct compound_statement* p_compound_statement);

static void flow_visit_initializer_list(struct flow_ctx* ctx, struct initializer_list* p_initializer_list);

static void flow_visit_bracket_initializer_list(struct flow_ctx* ctx, struct braced_initializer* p_bracket_initializer_list)
{
    if (p_bracket_initializer_list->initializer_list == NULL)
    {
    }
    else
    {
        flow_visit_initializer_list(ctx, p_bracket_initializer_list->initializer_list);
    }
}

static void flow_visit_initializer_list_item(struct flow_ctx* ctx, struct initializer_list_item* p_initializer)
{
    assert(p_initializer->initializer != NULL);
    flow_visit_initializer(ctx, p_initializer->initializer);
}

static void flow_visit_initializer(struct flow_ctx* ctx, struct initializer* p_initializer)
{
    if (p_initializer->assignment_expression)
    {
        flow_visit_expression(ctx, p_initializer->assignment_expression);
    }
    else if (p_initializer->braced_initializer)
    {
        flow_visit_bracket_initializer_list(ctx, p_initializer->braced_initializer);
    }
}

static void flow_visit_initializer_list(struct flow_ctx* ctx, struct initializer_list* p_initializer_list)
{
    struct initializer_list_item* p_initializer = p_initializer_list->head;
    while (p_initializer)
    {
        flow_visit_initializer_list_item(ctx, p_initializer);
        p_initializer = p_initializer->next;
    }
}

static void flow_visit_generic_selection(struct flow_ctx* ctx, struct generic_selection* p_generic_selection)
{
    if (p_generic_selection->expression)
    {
        flow_visit_expression(ctx, p_generic_selection->expression);
    }
}

/* ".x[1].b" is ".b"; an element ".a[0]" is "[0]", its array is already named */
const char* _Notnull flow_get_only_member_name(const char* member_designator)
{
    const char* s = member_designator;
    const char* dot = s;
    const char* bracket = NULL;
    while (*s)
    {
        if (*s == '.')
            dot = s;
        else if (*s == '[')
            bracket = s;
        s++;
    }
    const bool is_element = s != member_designator && s[-1] == ']' && bracket != NULL;
    return is_element ? bracket : dot;
}

static bool flow_branch_is_ancestor_or_self(const struct flow_branch* _Opt ancestor, const struct flow_branch* _Opt m)
{
    if (ancestor == NULL)
        return true; /* no filter: everything is visible */

    for (const struct flow_branch* cur = m; cur; cur = cur->p_parent_map)
    {
        if (cur == ancestor)
            return true;
    }
    return false;
}

static bool flow_object_has_initialized_state(struct flow_ctx* ctx, const struct object* obj)
{
    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, obj);
    for (int i = 0; e != NULL && i < e->alternatives.size; i++)
    {
        if (e->alternatives.data[i]->value_relation != FLOW_RELATION_UNINITIALIZED) //lint 33
            return true;
    }
    /* A member that is itself an aggregate has no direct entry; recurse. */
    for (const struct object* m = obj->members.head; m != NULL; m = m->next)
    {
        if (flow_object_has_initialized_state(ctx, m))
            return true;
    }
    return false;
}

static bool flow_union_is_initialized(struct flow_ctx* ctx, const struct object* p_union)
{
    if (!type_is_union(&p_union->type))
        return false;
    for (const struct object* m = p_union->members.head; m != NULL; m = m->next)
    {
        if (flow_object_has_initialized_state(ctx, m))
            return true;
    }
    return false;
}

enum flow_leaf_state
{
    FLOW_LEAF_UNINITIALIZED,
    FLOW_LEAF_MOVED,
    FLOW_LEAF_ENDED,
};

/*
    Collapse a per-leaf diagnostic into one aggregate report: 'all' for
    UNINITIALIZED/MOVED (can be partial), 'any' for ENDED (ends the whole
    object). include_current_branch also accepts alternatives whose origin
    is an ancestor of the current branch.
*/
static bool flow_pointer_overwritten_in_arm(const struct flow_key_alternatives* _Opt p_pointer_alternatives,
                                            const struct flow_alternative* p_state,
                                            const struct flow_branch* _Opt p_origin_filter,
                                            bool accept_compatible_arm);

static bool flow_object_leaves_in_state(struct flow_ctx* ctx,
                                        const struct object* p_obj,
                                        enum flow_leaf_state state,
                                        const struct flow_branch* _Opt p_origin_filter,
                                        bool include_current_branch,
                                        bool require_all,
                                        int* p_line,
                                        const struct flow_branch** _Opt pp_origin,
                                        const struct flow_key_alternatives* _Opt p_pointer_alternatives)
{
    /* union members share storage: any member initialized means the union is */
    if (state == FLOW_LEAF_UNINITIALIZED && type_is_union(&p_obj->type) && flow_union_is_initialized(ctx, p_obj))
        return false;

    if (p_obj->members.head)
    {
        for (const struct object* m = p_obj->members.head; m; m = m->next)
        {
            const bool hit = flow_object_leaves_in_state(ctx, m, state, p_origin_filter, include_current_branch, require_all, p_line, pp_origin, p_pointer_alternatives);
            if (require_all)
            {
                if (!hit) return false;
            }
            else if (hit)
                return true;
        }
        return require_all;
    }

    const struct flow_key_alternatives* e =
        flow_branch_search_up(ctx->p_current_flow_branch, p_obj);

    if (e == NULL)
        return false;

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* a = e->alternatives.data[i]; //lint 33

        /*
            Same branch scoping as the per-alternative loop: a fact from one arm
            must not reach another (self-consuming-reassignment.c).
        */
        /* a fact set in one target arm of a write through the pointer: the paths of that target */
        const bool from_target_arm =
            a->p_origin_map != NULL &&
            a->p_origin_map->kind == FLOW_BRANCH_POINTER_TARGET &&
            ctx->p_current_flow_branch != NULL &&
            flow_branch_is_ancestor_or_self(a->p_origin_map->p_parent_map, ctx->p_current_flow_branch) &&
            flow_origins_compatible(a->p_origin_map, p_origin_filter);

        if (!from_target_arm &&
                !flow_branch_is_ancestor_or_self(a->p_origin_map, p_origin_filter) &&
                !(include_current_branch && ctx->p_current_flow_branch != NULL &&
                  flow_branch_is_ancestor_or_self(a->p_origin_map, ctx->p_current_flow_branch)) &&
                /* ended in an arm merged back here, where the pointer kept this target */
                !(state == FLOW_LEAF_ENDED && p_pointer_alternatives != NULL &&
                  a->imaginary == FLOW_IMAGINARY_ENDED &&
                  flow_origins_compatible(a->p_origin_map, p_origin_filter) &&
                  flow_value_on_path(a, ctx->p_current_flow_branch) &&
                  !flow_pointer_overwritten_in_arm(p_pointer_alternatives, a, p_origin_filter, true)))
            continue;

        if (!flow_origins_compatible(a->p_narrowed_from, p_origin_filter))
            continue;

        const bool match =
            (state == FLOW_LEAF_UNINITIALIZED)
            ? (a->imaginary != FLOW_IMAGINARY_ENDED &&
               a->value_relation == FLOW_RELATION_UNINITIALIZED)
            : (state == FLOW_LEAF_MOVED)
            ? (a->imaginary == FLOW_IMAGINARY_MOVED)
            : (a->imaginary == FLOW_IMAGINARY_ENDED);

        if (match)
        {
            if (*p_line == 0)
            {
                *p_line = flow_alternative_line(a);
                if (pp_origin != NULL)
                    *pp_origin = a->p_origin_map;
            }
            return true;
        }
    }
    return false;
}

/* the same-object side that p_map, or an ancestor, is on */
static const struct flow_branch* flow_same_object_side_of(const struct flow_ctx* ctx, const struct flow_branch* _Opt p_map)
{
    const struct flow_branch* p_found = NULL;
    for (const struct flow_branch* p_branch = p_map; p_branch != NULL && p_found == NULL; p_branch = p_branch->p_parent_map)
    {
        if (p_branch->kind == FLOW_BRANCH_SAME_OBJECT && p_branch->label != NULL)
        {
            p_found = p_branch;
        }
        /* an implied fact (a target arm of a write) names the side by its branch_id */
        for (int fact_index = 0; fact_index < p_branch->implied_facts.count && p_found == NULL; fact_index++)
        {
            const struct flow_branch_fact* p_fact = &p_branch->implied_facts.data[fact_index];
            for (int i = 0; p_fact->kind == FLOW_BRANCH_SAME_OBJECT && p_fact->branch_id != 0 && i < ctx->flow_branch_arena.size && p_found == NULL; i++)
            {
                const struct flow_branch* p_side = ctx->flow_branch_arena.data ? ctx->flow_branch_arena.data[i] : NULL;
                if (p_side != NULL &&
                    p_side->branch_id == p_fact->branch_id &&
                    p_side->kind == FLOW_BRANCH_SAME_OBJECT &&
                    p_side->label != NULL)
                {
                    p_found = p_side;
                }
            }
        }
    }
    return p_found;
}

/*
    if (p_dest and p_target are the same object), outside the code: p_dest_entry,
    a pointer, may point to p_target. Its own non-null value moves to the other
    side, so the two are never on the same path; several such ifs nest there.
*/
static void flow_add_same_object_target(struct flow_ctx* ctx,
                                       struct flow_key_alternatives* p_dest_entry,
                                       const struct object* p_target,
                                       const struct token* _Opt p_token,
                                       bool is_parameter,
                                       const char* p_dest_name,
                                       const char* p_target_name)
{
    struct flow_alternative* p_own = NULL;
    for (int i = 0; i < p_dest_entry->alternatives.size; i++)
    {
        struct flow_alternative* p_alternative = p_dest_entry->alternatives.data[i]; //lint 33
        if (p_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
            p_alternative->value_relation == FLOW_RELATION_EQUAL &&
            p_alternative->value.p != NULL &&
            flow_same_object_side_of(ctx, p_alternative->p_origin_map) == NULL)
        {
            p_own = p_alternative;
        }
    }

    if (p_own != NULL)
    {
        struct flow_branch* p_parent = p_own->p_origin_map != NULL ? (struct flow_branch*)p_own->p_origin_map : ctx->p_current_flow_branch;
        struct flow_branch* p_same = NULL;
        struct flow_branch* p_not_same = NULL;
        char same_label[200] = { 0 };
        char not_same_label[200] = { 0 };
        snprintf(same_label, sizeof same_label, "%s == %s", p_dest_name, p_target_name);
        snprintf(not_same_label, sizeof not_same_label, "%s != %s", p_dest_name, p_target_name);
        if (flow_outside_decision(ctx, p_parent, FLOW_BRANCH_SAME_OBJECT, FLOW_BRANCH_NOT_SAME_OBJECT,
                                  same_label, not_same_label, &p_same, &p_not_same) &&
            p_same != NULL && p_not_same != NULL)
        {
            p_own->p_origin_map = p_not_same;
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_PTR,
                .value = {.p = p_target},
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = p_same,
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            p_same->same_object_of_parameters = is_parameter;
        }
    }
}

/*
    The result of a call to a pointer-returning function may be one of its
    pointer arguments: an if (same object) per argument pointee of the same
    pointed type, not a restrict or _Owner parameter.
*/
static bool flow_dest_pointee_is_const(const struct type* p_type);

static void flow_call_result_same_objects(struct flow_ctx* ctx,
                                        struct flow_key_alternatives* p_result,
                                        const struct expression* p_call,
                                        int first_argument_record)
{
    const struct type* p_ret_type = &p_call->object.type;
    for (int k = first_argument_record; !type_is_owner(p_ret_type) && k < ctx->restrict_arguments_count; k++)
    {
        const struct flow_restrict_argument* p_record = &ctx->restrict_arguments[k];
        const struct expression* p_argument = p_record->p_argument;
        const struct object* p_pointee = p_record->pointee;
        if (p_argument == NULL || p_pointee == NULL || p_record->is_restrict || p_record->is_owner ||
            !type_is_pointer(&p_argument->object.type))
        {
            continue;
        }

        /* a const T* parameter is not returned as T* without a cast */
        if (p_record->is_pointee_const && !flow_dest_pointee_is_const(p_ret_type))
        {
            continue;
        }
        struct type ret_pointee = type_remove_pointer(p_ret_type);
        struct type arg_pointee = type_remove_pointer(&p_argument->object.type);
        const bool compatible = type_is_void(&ret_pointee) || type_is_char(&ret_pointee) ||
            type_is_same(&ret_pointee, &arg_pointee, false);
        type_destroy(&arg_pointee);
        type_destroy(&ret_pointee);
        if (compatible)
        {
            struct osstream call_ss = { 0 };
            struct osstream arg_ss = { 0 };
            flow_expression_to_string(p_call, &call_ss);
            flow_expression_to_string(p_argument, &arg_ss);
            flow_add_same_object_target(ctx, p_result, p_pointee, p_call->first_token, false,
                                        call_ss.c_str ? call_ss.c_str : "", arg_ss.c_str ? arg_ss.c_str : "");
            ss_close(&arg_ss);
            ss_close(&call_ss);
        }
    }
}

static const struct flow_branch* flow_origin_more_specific(const struct flow_branch* _Opt o1, const struct flow_branch* _Opt o2);
static bool flow_objects_overlap(const struct object* a, const struct object* b);

/*
    flow_origin_more_specific that keeps the sides of o2, as a value read through
    a pointer from an _Opt or if side: when o1 and o2 are not on one chain, a
    map under o1 that implies the sides of o2.
*/
static const struct flow_branch* flow_origin_more_specific_keep_sides(struct flow_ctx* ctx,
                                                                          const struct flow_branch* _Opt o1,
                                                                          const struct flow_branch* _Opt o2)
{
    const struct flow_branch* p_result = flow_origin_more_specific(o1, o2);
    if (o1 != NULL && o2 != NULL &&
        flow_branch_is_under_same_object(o2) &&
        !flow_branch_is_ancestor_or_self(o1, o2) &&
        !flow_branch_is_ancestor_or_self(o2, o1))
    {
        struct flow_branch* p_arm = flow_branch_new_pointer_target_arm(ctx, (struct flow_branch*)o1, o2, NULL);
        if (p_arm != NULL && p_arm->implied_facts.count > 0)
        {
            p_result = p_arm;
        }
    }
    return p_result;
}

/*
    The entry for (object, line, diagnostic), added when missing; NULL when the
    table is full.
*/
static struct flow_reported_finding* flow_finding_find_add(struct flow_ctx* ctx,
                                                           const struct object* _Opt p_object,
                                                           int line,
                                                           int diagnostic_id,
                                                           bool* is_new)
{
    const int max = FLOW_MAX_REPORTED_FINDINGS;

    *is_new = false;

    if (ctx->p_reported_findings == NULL)
    {
        ctx->p_reported_findings = calloc(max, sizeof(struct flow_reported_finding));
        if (ctx->p_reported_findings == NULL)
            return NULL;
    }
    struct flow_reported_finding* const findings = ctx->p_reported_findings;

    int i = 0;
    while (i < max && findings[i].p_object != NULL)
    {
        if (findings[i].p_object == p_object &&
                findings[i].line == line &&
                findings[i].diagnostic_id == diagnostic_id)
        {
            return &findings[i];
        }
        i++;
    }

    *is_new = true;

    /*
        Stop one short of the end so slot max-1 stays NULL and keeps
        terminating the scan above.
    */
    if (i >= max - 1)
        return NULL;

    struct flow_reported_finding* p = &findings[i];
    p->p_object = p_object;
    p->line = line;
    p->diagnostic_id = diagnostic_id;
    p->message_offset = -1;
    p->count = 0;
    p->sample_count = 0;
    p->p_same_object_side = NULL;
    p->has_plain = false;
    findings[i + 1].p_object = NULL;
    return p;
}

static bool flow_finding_already_reported(struct flow_ctx* ctx, const struct object* _Opt p_object, int line, int diagnostic_id)
{
    bool is_new = false;
    flow_finding_find_add(ctx, p_object, line, diagnostic_id, &is_new);
    return !is_new;
}

/*
    Accumulate one alternative supporting a finding about p_object at
    p_marker, keyed by line. The first stores the message; all are counted;
    the first FLOW_FINDING_MAX_SAMPLES are kept. Flushed by
    flow_findings_flush.
*/
static void flow_finding_record(struct flow_ctx* ctx,
                                const struct object* p_object,
                                enum diagnostic_id diagnostic_id,
                                const struct marker* p_marker,
                                const struct flow_alternative* p_alternative,
                                const struct flow_branch* _Opt p_path_map,
                                const char* message)
{
    /*
        Off where it was found (e.g. a loop's first pass): what diagnostic()
        would have done there -- report nothing and record nothing, so the
        pass that has it on still reports it.
    */
    if (!is_diagnostic_enabled(&ctx->ctx->options, diagnostic_id))
        return;

    /* code that never runs (`if (p != 0)` with p null; warning 85 explains why) has no findings */
    if (ctx->p_current_flow_branch != NULL && ctx->p_current_flow_branch->is_unreachable)
        return;

    /* the analysis stopped (out of memory): the values are incomplete */
    if (ctx->stopped)
        return;

    const int line = p_marker->p_token_begin ? p_marker->p_token_begin->line : 0;
    bool is_new = false;
    struct flow_reported_finding* p = flow_finding_find_add(ctx, p_object, line, diagnostic_id, &is_new);
    if (p == NULL)
    {
        /* no room to accumulate: report it now */
        if (diagnostic(diagnostic_id, ctx->ctx, NULL, p_marker, "%s", message))
            flow_explain_alternative(ctx, p_alternative, p_path_map, p_marker);
        return;
    }

    if (is_new)
    {
        p->message_offset = ctx->findings_text.size;
        ss_fprintf(&ctx->findings_text, "%s", message);
        ss_putc('\0', &ctx->findings_text);
        p->marker = *p_marker;
    }
    else if (p->message_offset < 0)
    {
        return; /* already reported */
    }

    const struct flow_branch* p_side = flow_same_object_side_of(ctx, p_alternative->p_origin_map);
    if (p_side == NULL)
    {
        p_side = flow_same_object_side_of(ctx, p_path_map);
    }
    if (p_side == NULL)
    {
        /* the value was read through a REF on a same-object side (an assignment source) */
        p_side = flow_same_object_side_of(ctx, ctx->p_source_ref_origin);
    }
    if (p_side == NULL)
    {
        p->has_plain = true;
    }
    else if (p->p_same_object_side == NULL)
    {
        p->p_same_object_side = p_side;
    }

    p->count++;
    if (p->sample_count < FLOW_FINDING_MAX_SAMPLES)
    {
        struct flow_finding_sample* sample = &p->samples[p->sample_count++];
        sample->p_origin_token = p_alternative->p_origin_token;
        sample->p_origin_map = p_alternative->p_origin_map;
        sample->p_path_map = p_path_map;
        sample->p_use_map = ctx->p_current_flow_branch;
    }
}

/*
    Report every accumulated finding once: "(+N branches)" when more than one
    alternative supports it, explained from its samples only. The entries stay,
    so the same fact is not reported again until the table is cleared.
*/
static void flow_findings_flush(struct flow_ctx* ctx)
{
    if (ctx->findings_depth > 0 || ctx->p_reported_findings == NULL)
        return; /* the outermost assignment flushes */

    for (int i = 0; i < FLOW_MAX_REPORTED_FINDINGS && ctx->p_reported_findings[i].p_object != NULL; i++)
    {
        struct flow_reported_finding* p = &ctx->p_reported_findings[i];
        if (p->message_offset < 0 || ctx->findings_text.c_str == NULL)
            continue;

        /* the analysis stopped (out of memory) while it was pending: dropped, the values were incomplete */
        if (ctx->stopped)
        {
            p->message_offset = -1;
            continue;
        }

        const char* message = ctx->findings_text.c_str + p->message_offset;

        enum diagnostic_id id = (enum diagnostic_id)p->diagnostic_id;
        /* only a same-object side supports it: say so */
        const char* same_object = "";
        const char* prefix = "";
        const char* separator = "";
        const struct flow_branch* p_side = p->has_plain ? NULL : p->p_same_object_side;
        if (p_side != NULL && p_side->label != NULL)
        {
            prefix = "in case ";
            same_object = p_side->label;
            separator = ": ";
            if (p_side->same_object_of_parameters)
            {
                id = W_FLOW_PARAM_MAY_ALIAS;
            }
        }
        const bool reported = p->count > 1 ?
            diagnostic(id, ctx->ctx, NULL, &p->marker, "%s%s%s%s (also on %d other %s)", prefix, same_object, separator, message, p->count - 1, p->count == 2 ? "path" : "paths") :
            diagnostic(id, ctx->ctx, NULL, &p->marker, "%s%s%s%s", prefix, same_object, separator, message);

        for (int k = 0; reported && k < p->sample_count; k++)
        {
            const struct flow_finding_sample* sample = &p->samples[k];

            /* every sample gets its origin note: with several, each one is a numbered path */
            const struct flow_alternative origin =
            {
                .p_origin_token = sample->p_origin_token,
                .p_origin_map = sample->p_origin_map
            };
            flow_diagnose_state_origin(ctx, &origin, &p->marker, id, p->sample_count > 1 ? k + 1 : 0);

            /* samples sharing a path would repeat its note */
            if (k == 0 || sample->p_path_map != p->samples[k - 1].p_path_map)
                flow_diagnose_map_path(ctx, sample->p_path_map, sample->p_use_map);
        }

        p->message_offset = -1;
    }
    ss_clear(&ctx->findings_text); /* every pending message was reported */
}

static void flow_reported_findings_clear(struct flow_ctx* ctx)
{
    flow_findings_flush(ctx); /* a pending report is never dropped */
    if (ctx->p_reported_findings != NULL)
        ctx->p_reported_findings[0].p_object = NULL;
}

/*
    A check whose findings are accumulated and reported together. Nested scopes
    (a recursive assignment check) join the outermost one, which starts from an
    empty table and flushes when it ends.
*/
static void flow_findings_begin(struct flow_ctx* ctx)
{
    if (ctx->findings_depth == 0)
        flow_reported_findings_clear(ctx);
    ctx->findings_depth++;
}

/*
    Like flow_findings_begin, but keeps what the table already holds: a check
    that continues the previous one (a call's pointee effects, applied after
    its arguments were checked) must not report their findings again.
*/
static void flow_findings_join(struct flow_ctx* ctx)
{
    ctx->findings_depth++;
}

static void flow_findings_end(struct flow_ctx* ctx)
{
    ctx->findings_depth--;
    flow_findings_flush(ctx);
}

/*
    One member step below the object named by parent_expression_str in
    flow_check_object_access. The recursion links them on the stack and the
    name is only built when a diagnostic needs it.
*/
struct flow_access_name_link
{
    const struct flow_access_name_link* p_previous;
    const char* _Notnull member_designator;
};

/* "*p" / "p" for the root, "p->a.b" / "s.a.b" below it */
/* base + member as the user would write it: '&x'+'m' -> 'x.m', '*p'+'m' -> 'p->m', 'x'+'m' -> 'x.m' */
static void flow_join_member_name(struct osstream* ss, const char* base, const char* member)
{
    if (base[0] == '&')
        ss_fprintf(ss, "%s.%s", base + 1, member);
    else if (base[0] == '*')
        ss_fprintf(ss, "%s->%s", base + 1, member);
    else
        ss_fprintf(ss, "%s.%s", base, member);
}

static void flow_access_name_to_string(const char* root_name,
                                       bool root_is_ptr,
                                       const struct flow_access_name_link* _Opt p_link,
                                       struct osstream* ss)
{
    if (root_is_ptr && root_name[0] == '&')
    {
        /* through '&d' is 'd' itself: '&d->m' reads as 'd.m' and '*&d' as 'd' */
        root_name++;
        root_is_ptr = false;
    }

    if (p_link == NULL)
    {
        ss_fprintf(ss, root_is_ptr ? "*%s" : "%s", root_name);
    }
    else
    {
        if (p_link->p_previous == NULL)
        {
            ss_fprintf(ss, "%s", root_name);
        }
        else
        {
            flow_access_name_to_string(root_name, root_is_ptr, p_link->p_previous, ss);
        }

        const char* only_member_name = flow_get_only_member_name(p_link->member_designator);
        if (p_link->p_previous == NULL && root_is_ptr)
        {
            ss_fprintf(ss, "->%s", only_member_name[0] == '.' ? only_member_name + 1 : only_member_name);
        }
        else
        {
            ss_fprintf(ss, "%s", only_member_name);
        }
    }
}

/* a pointee state from an arm that left with a jump (if (c) { delete(n); break; } e = n;): a pointer set after that arm is not on its path (A9.2) */
static bool flow_state_from_jumped_arm(const struct flow_alternative* p_state, const struct flow_branch* _Opt p_origin_filter)
{
    for (const struct flow_branch* p_arm = p_state->p_origin_map; p_arm != NULL; p_arm = p_arm->p_parent_map)
    {
        if (flow_branch_is_ancestor_or_self(p_arm, p_origin_filter))
            return false;
        if (p_arm->is_unreachable || p_arm->kind == FLOW_BRANCH_THROW_JOIN)
            return true;
    }
    return false;
}

/* the returned pointer was overwritten in the arm a pointee state came from (delete(p); p = NULL;): on that path it does not point to this pointee (A9.2) */
static bool flow_pointer_overwritten_in_arm(const struct flow_key_alternatives* _Opt p_pointer_alternatives,
                                            const struct flow_alternative* p_state,
                                            const struct flow_branch* _Opt p_origin_filter,
                                            bool accept_compatible_arm)
{
    for (int i = 0; p_pointer_alternatives != NULL && i < p_pointer_alternatives->alternatives.size; i++)
    {
        const struct flow_branch* p_arm = p_pointer_alternatives->alternatives.data[i]->p_origin_map; //lint 33
        if (p_arm != NULL &&
            !flow_branch_is_ancestor_or_self(p_arm, p_origin_filter) &&
            (flow_branch_is_ancestor_or_self(p_arm, p_state->p_origin_map) ||
             (p_state->p_narrowed_from != NULL && flow_branch_is_ancestor_or_self(p_arm, p_state->p_narrowed_from)) ||
             /* set on a path that may go through the arm of the state */
             (accept_compatible_arm && flow_origins_compatible(p_arm, p_state->p_origin_map))))
        {
            return true;
        }

        /* a value kept by a condition was set where it was narrowed from */
        const struct flow_branch* p_set_arm = p_pointer_alternatives->alternatives.data[i]->p_narrowed_from; //lint 33
        if (accept_compatible_arm &&
            p_set_arm != NULL &&
            !flow_branch_is_ancestor_or_self(p_set_arm, p_origin_filter) &&
            flow_origins_compatible(p_set_arm, p_state->p_origin_map))
        {
            return true;
        }
    }
    return false;
}

static void flow_check_object_access(struct flow_ctx* ctx,
                                     const char* parent_expression_str,
                                     const struct flow_access_name_link* _Opt p_name_link,
                                     const struct expression* p_expression,
                                     const struct object* p_object_src,
                                     bool check_unitialized,
                                     const struct flow_branch* _Opt p_origin_filter,
                                     bool accept_merged_arms, /* an argument: see merged_state below */
                                     bool dest_is_dtor,
                                     const struct type* _Opt p_dest_governing_type,
                                     bool check_moved,
                                     bool in_array_element,
                                     bool check_ended,
                                     bool base_is_ptr,
                                     bool is_return,
                                     const struct flow_key_alternatives* _Opt p_pointer_alternatives)
{
    /* Built on first use: most visits report nothing. */
    struct osstream bare_name_ss = { 0 };
    bool bare_name_built = false;

    try
    {
        struct marker marker = expression_to_marker(p_expression);

        /*
            Display name for this object itself: "*p" for the root pointee of an
            as-yet-undereferenced pointer expression, "p->text" or "s.a" below it.
        */
        const char* bare_name = parent_expression_str;

        if (p_object_src->members.head)
        {
            /* Union members share storage: if any member is initialized, the union is. */
            bool members_check_uninit = check_unitialized;
            if (members_check_uninit && flow_union_is_initialized(ctx, p_object_src))
                members_check_uninit = false;

                /*
                    Whole aggregate uninitialized, or wholly moved: report it once, by
                    the aggregate's own name, instead of once per leaf. See
                    flow_object_leaves_in_state.
                */
            bool members_check_moved = check_moved;

            if (members_check_uninit && !(ctx->p_current_flow_branch && ctx->p_current_flow_branch->is_unreachable))
            {
                int uninit_line = 0;
                const struct flow_branch* uninit_origin = NULL;
                if (flow_object_leaves_in_state(ctx, p_object_src, FLOW_LEAF_UNINITIALIZED, p_origin_filter, false, true, &uninit_line, &uninit_origin, NULL) &&
                        uninit_line != 0)
                {
                    /*
                        At the aggregate level parent_expression_str is empty (the
                        per-leaf reports built their names by appending the member
                        designator to it), so recover the argument's own text.
                    */
                    struct osstream ss = { 0 };
                    if (p_name_link != NULL || parent_expression_str[0] != '\0')
                        flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &ss);
                    else
                        flow_expression_to_string(p_expression, &ss);

                    const bool reported_uninit = diagnostic(W_FLOW_UNINITIALIZED,
                                                            ctx->ctx, NULL, &marker,
                                                            is_return ? "'%s' may be uninitialized, but the return type is not _Uninitialized (see line %d)" :
                                                                "passing a possibly uninitialized object '%s' (see line %d)",
                                                            ss.c_str ? ss.c_str : "", uninit_line);
                    ss_close(&ss);
                    if (reported_uninit)
                        flow_diagnose_map_path(ctx, uninit_origin, ctx->p_current_flow_branch);
                    members_check_uninit = false;
                }
            }

            /*
                Whole aggregate's lifetime ended: one report for the object rather
                than one per member. Deleting a struct ends every member at once, so
                the per-member form said the same thing 66 times for one
                `expression_delete(...)` (expressions.c:5667).
            */
            bool members_check_ended = check_ended;
            if (members_check_ended && !(ctx->p_current_flow_branch && ctx->p_current_flow_branch->is_unreachable))
            {
                int ended_line = 0;
                const struct flow_branch* ended_origin = NULL;
                if (flow_object_leaves_in_state(ctx, p_object_src, FLOW_LEAF_ENDED, p_origin_filter, true, false, &ended_line, &ended_origin, NULL) &&
                        ended_line != 0)
                {
                    struct osstream ss = { 0 };
                    if (p_name_link != NULL || parent_expression_str[0] != '\0')
                        flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &ss);
                    else
                        flow_expression_to_string(p_expression, &ss);

                    const bool reported_ended = diagnostic(W_FLOW_LIFETIME_ENDED,
                                                           ctx->ctx, NULL, &marker,
                                                           "lifetime of '%s' has ended (see line %d)",
                                                           ss.c_str ? ss.c_str : "", ended_line);
                    ss_close(&ss);
                    if (reported_ended)
                    {
                        flow_diagnose_map_path(ctx, ended_origin, ctx->p_current_flow_branch);
                        /* so the exiting-object check does not report it again */
                        flow_finding_already_reported(ctx, p_object_src, marker.p_token_begin ? marker.p_token_begin->line : 0, W_FLOW_LIFETIME_ENDED);
                    }
                    members_check_ended = false;
                }
            }

            if (members_check_moved)
            {
                int moved_line = 0;
                const struct flow_branch* moved_origin = NULL;
                if (flow_object_leaves_in_state(ctx, p_object_src, FLOW_LEAF_MOVED, p_origin_filter, false, true, &moved_line, &moved_origin, NULL) &&
                        moved_line != 0)
                {
                    struct osstream ss = { 0 };
                    if (p_name_link != NULL || parent_expression_str[0] != '\0')
                        flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &ss);
                    else
                        flow_expression_to_string(p_expression, &ss);

                    const bool reported_moved = diagnostic(W_FLOW_MOVED,
                                                           ctx->ctx, NULL, &marker,
                                                           "'%s' was moved (see line %d)",
                                                           ss.c_str ? ss.c_str : "", moved_line);
                    ss_close(&ss);
                    if (reported_moved)
                        flow_diagnose_map_path(ctx, moved_origin, ctx->p_current_flow_branch);
                    members_check_moved = false;
                }
            }

            /*
                An array parameter's elements are governed by its element type
                (`const char* _Opt argv[]` accepts null elements).
            */
            struct type dest_elem_type = { 0 };
            const struct type* p_member_governing = NULL;
            if (p_dest_governing_type != NULL && type_is_array(p_dest_governing_type))
            {
                dest_elem_type = get_array_item_type(p_dest_governing_type);
                p_member_governing = &dest_elem_type;
            }

            /*
                Once inside an array, stay inside it: the elements are usually
                structs, and it is their leaves that would report.
            */
            const bool members_in_array_element =
                in_array_element || type_is_array(&p_object_src->type);

            const struct object* member = p_object_src->members.head;
            while (member)
            {
                if (member->member_designator == NULL)
                {
                    /* no name to spell the access with */
                    member = member->next;
                    continue;
                }

                /*
                    The member's name ("p->text" when base_is_ptr, "s.a" otherwise)
                    is spelled by flow_access_name_to_string from these links.
                */
                const struct flow_access_name_link member_link = { .p_previous = p_name_link, .member_designator = member->member_designator };
                flow_check_object_access(ctx, parent_expression_str, &member_link, p_expression, member, members_check_uninit, p_origin_filter, accept_merged_arms, dest_is_dtor, p_member_governing, members_check_moved, members_in_array_element, members_check_ended, base_is_ptr, is_return, p_pointer_alternatives);
                member = member->next;
            }

            /*
                Unconditional: dest_elem_type is zero-initialized, so destroying it
                is a no-op when the array branch above never ran.
            */
            type_destroy(&dest_elem_type);
        }

        const struct flow_key_alternatives* p_source_key_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, p_object_src);
        if (p_source_key_alternatives == NULL)
        {
            throw;
        }


        for (int ri = 0; ri < p_source_key_alternatives->alternatives.size; ri++)
        {
            const struct flow_alternative* p_alternative = p_source_key_alternatives->alternatives.data[ri]; //lint 33

            /* an uninitialized or moved value from an arm merged back below the filter is on the same path (flow_dtor_arg_member_partially_initialized.c) */
            const bool merged_state =
                (accept_merged_arms || is_return) &&
                ((p_alternative->imaginary == FLOW_IMAGINARY_MOVED && !is_return) ||
                 (p_alternative->imaginary == FLOW_IMAGINARY_NONE && p_alternative->value_relation == FLOW_RELATION_UNINITIALIZED)) &&
                (is_return ?
                     (flow_origins_compatible(p_alternative->p_origin_map, p_origin_filter) && !flow_pointer_overwritten_in_arm(p_pointer_alternatives, p_alternative, p_origin_filter, false) && !flow_state_from_jumped_arm(p_alternative, p_origin_filter)) :
                     flow_branch_is_ancestor_or_self(p_origin_filter, p_alternative->p_origin_map));

            if ((!flow_branch_is_ancestor_or_self(p_alternative->p_origin_map, p_origin_filter) && !merged_state) ||
                !flow_origins_compatible(p_alternative->p_narrowed_from, p_origin_filter))
            {
                /* Origin on a sibling arm: never coexists with this pointer alternative. */
                continue;
            }

            if (p_alternative->imaginary == FLOW_IMAGINARY_ENDED && check_ended)
            {
                /*
                    accumulated across alternatives; the entry also keeps the
                    exiting-object check from reporting it again
                */
                if (!bare_name_built)
                {
                    flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &bare_name_ss);
                    bare_name_built = true;
                    bare_name = bare_name_ss.c_str ? bare_name_ss.c_str : parent_expression_str;
                }
                struct osstream ended_ss = { 0 };
                ss_fprintf(&ended_ss, "lifetime of '%s' has ended", bare_name);
                flow_finding_record(ctx, p_object_src, W_FLOW_LIFETIME_ENDED, &marker,
                                    p_alternative, p_alternative->p_origin_map,
                                    ended_ss.c_str ? ended_ss.c_str : "");
                ss_close(&ended_ss);

                continue; /* no need to print other errors */
            }

            if (p_alternative->value_kind == FLOW_VALUE_KIND_REF)
            {
                if (p_alternative->value.p != p_object_src)
                {
                    flow_check_object_access(ctx,
                                             parent_expression_str,
                                             p_name_link,
                                             p_expression,
                                             p_alternative->value.p, check_unitialized, p_origin_filter, accept_merged_arms, dest_is_dtor,
                                             p_dest_governing_type, check_moved, in_array_element, check_ended, base_is_ptr, is_return, p_pointer_alternatives);

                    continue;
                }
            }

            /*
                Skipped for a _Dtor destination: a destructor must accept a
                partially-created object, so a null member is allowed there.
            */
            /*
                The pointer's nullability is governed by the destination (parameter)
                type when one was threaded in (array-element case above); otherwise by
                the object's own declared type.
            */
            const struct type* p_null_type =
                p_dest_governing_type != NULL ? p_dest_governing_type : &p_object_src->type;
            /* non-null is what the caller of a parameter must pass: inside the function it is a local, nullable at its own level */
            const bool src_is_parameter = p_dest_governing_type == NULL && (p_object_src->type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER);
            if (ctx->ctx->options.enable_cake_contracts && /* the concept does not depend on safety; only reporting does */
                    !dest_is_dtor &&
                    !src_is_parameter &&
                    type_is_pointer(&p_object_src->type) &&
                    type_is_nonnull(p_null_type) &&
                    flow_alternative_can_be_zero(p_alternative) &&
                    !in_array_element)
            {
                /* Two different facts share this call, told apart by whether a destination type was threaded in: with one, %s is a value being read into something else that disallows null (its own type may be _Opt); without one, %s's own declared type is what's non-nullable (the recursive struct-member case). */
                /*
                    Accumulated: several alternatives may support "can be zero"; one
                    report, with the count and the path that reached it.
                */
                if (!bare_name_built)
                {
                    flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &bare_name_ss);
                    bare_name_built = true;
                    bare_name = bare_name_ss.c_str ? bare_name_ss.c_str : parent_expression_str;
                }
                struct osstream null_ss = { 0 };
                ss_fprintf(&null_ss,
                           p_dest_governing_type == NULL ? "'%s' may be null, but is declared non-nullable" :
                           type_is_array(p_dest_governing_type) ? "'%s' may be null, but the elements of the array parameter are not nullable" :
                               "'%s' may be null, but the parameter requires _Notnull there",
                           bare_name);
                flow_finding_record(ctx, p_object_src, W_FLOW_NULLABLE_TO_NON_NULLABLE, &marker,
                                    p_alternative, ctx->p_current_flow_branch,
                                    null_ss.c_str ? null_ss.c_str : "");
                ss_close(&null_ss);
            }

            if (p_alternative->imaginary != FLOW_IMAGINARY_ENDED && p_alternative->value_relation == FLOW_RELATION_UNINITIALIZED)
            {
                if (check_unitialized)
                {

                    /*
                        W_FLOW_UNINITIALIZED (30), not the nullability id: a different analysis,
                        separately suppressible.
                    */
                    if (!bare_name_built)
                    {
                        flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &bare_name_ss);
                        bare_name_built = true;
                        bare_name = bare_name_ss.c_str ? bare_name_ss.c_str : parent_expression_str;
                    }
                    struct osstream uninit_ss = { 0 };
                    ss_fprintf(&uninit_ss,
                               is_return ? "'%s' may be uninitialized, but the return type is not _Uninitialized" :
                                   "passing a possibly uninitialized object '%s'",
                               bare_name);
                    flow_finding_record(ctx, p_object_src, W_FLOW_UNINITIALIZED, &marker,
                                        p_alternative, ctx->p_current_flow_branch,
                                        uninit_ss.c_str ? uninit_ss.c_str : "");
                    ss_close(&uninit_ss);
                }
            }

            if (p_alternative->imaginary == FLOW_IMAGINARY_MOVED && check_moved)
            {
                /*
                    W_FLOW_MOVED (32): use-after-move is its own condition, and 31
                    is already carrying "lifetime has ended". flow1 uses 32 here.
                */
                if (!bare_name_built)
                {
                    flow_access_name_to_string(parent_expression_str, base_is_ptr, p_name_link, &bare_name_ss);
                    bare_name_built = true;
                    bare_name = bare_name_ss.c_str ? bare_name_ss.c_str : parent_expression_str;
                }
                struct osstream moved_ss = { 0 };
                ss_fprintf(&moved_ss, "'%s' was moved", bare_name);
                flow_finding_record(ctx, p_object_src, W_FLOW_MOVED, &marker,
                                    p_alternative, ctx->p_current_flow_branch,
                                    moved_ss.c_str ? moved_ss.c_str : "");
                ss_close(&moved_ss);
            }
        }
    }
    catch
    {
    }

    ss_close(&bare_name_ss);
}


static void flow_explain_alternative_not_true(struct osstream* ss, const struct flow_alternative* alt, int warning_line)
{
    if (alt->imaginary == FLOW_IMAGINARY_MOVED)
    {
        ss_fprintf(ss, "result uses a moved object");
    }
    else if (alt->imaginary == FLOW_IMAGINARY_ENDED)
    {
        ss_fprintf(ss, "result uses an expired object");
    }
    else if (alt->value_relation == FLOW_RELATION_UNINITIALIZED)
    {
        ss_fprintf(ss, "result may be uninitialized");
    }
    else if (alt->value_relation == FLOW_RELATION_EQUAL && flow_value_is_false(alt))
    {
        ss_fprintf(ss, "result is zero");
    }
    else if (alt->value_relation == FLOW_RELATION_ANY ||
             alt->value_relation == FLOW_RELATION_NOT_EQUAL)
    {
        /* NOT_EQUAL: only known to differ from some nonzero value */
        ss_fprintf(ss, "result may be zero");
    }
    else
    {
        ss_fprintf(ss, "result not proven nonzero");
    }

    if (flow_alternative_line(alt) != warning_line)
        ss_fprintf(ss, " (set at line %d)", flow_alternative_line(alt));
}

/*
    type_is_pointed_* answer false for an array parameter; these check the
    element type, so `char e[]` behaves as `char* e`.
*/
static enum type_qualifier_flags flow_dest_pointee_qualifiers(const struct type* p_type)
{
    if (type_is_array(p_type) && p_type->next != NULL)
    {
        /* as get_array_item_type: a const/volatile on the array node belongs to the element (C11 6.7.3p9) */
        return p_type->next->type_qualifier_flags |
            (p_type->type_qualifier_flags & (TYPE_QUALIFIER_CONST | TYPE_QUALIFIER_VOLATILE));
    }
    if (type_is_pointer(p_type) && p_type->next != NULL)
        return p_type->next->type_qualifier_flags;
    return 0;
}

static bool flow_dest_pointee_is_const(const struct type* p_type)
{
    return flow_dest_pointee_qualifiers(p_type) & TYPE_QUALIFIER_CONST;
}

static bool flow_dest_pointee_is_ctor(const struct type* p_type)
{
    return flow_dest_pointee_qualifiers(p_type) & TYPE_QUALIFIER_CAKE_OUT;
}

/*
    The model of a call, flow.md 6.3. When true, a call through a mutable
    pointer may also change what the pointer members of its argument point
    to (one level). Off: only the pointee itself is affected.
*/
static bool flow_calls_reach_pointees(const struct flow_ctx* ctx)
{
    (void)ctx;
    return false;
}

/*
    Through const the analysis assumes that nothing reachable from the
    pointee changes (warning 120 reports implementations that do not agree).
*/
static bool flow_const_calls_reach_pointees(const struct flow_ctx* ctx)
{
    (void)ctx;
    return false;
}

/*
    Worst case for a mutable pointer: the callee may have freed what the
    owner pointer members of its argument point to (flow_branch.c). On today.
*/
static bool flow_calls_release_owned_pointees(const struct flow_ctx* ctx)
{
    (void)ctx;
    return true;
}

/* Without -safety a non-const pointer parameter may only write the pointee (no _Out to say so), so only a const one is known to read it. */
static bool flow_param_reads_pointee(const struct flow_ctx* ctx, const struct type* p_type)
{
    if (flow_dest_pointee_is_ctor(p_type))
        return false;
    return ctx->ctx->options.enable_cake_contracts || flow_dest_pointee_is_const(p_type);
}

static bool flow_dest_pointee_is_dtor(const struct type* p_type)
{
    return flow_dest_pointee_qualifiers(p_type) & TYPE_QUALIFIER_CAKE_DTOR;
}

static bool flow_dest_pointee_is_clear(const struct type* p_type)
{
    return flow_dest_pointee_qualifiers(p_type) & TYPE_QUALIFIER_CAKE_CLEAR;
}

/*
    An _Owner member of a _View object is a view: no move on assignment,
    no "owner not moved" at exit. _View is on the aggregate, so walk parents.
*/
static bool flow_object_under_view(const struct object* obj)
{
    for (const struct object* p = obj->parent; p != NULL; p = p->parent)
    {
        if (type_is_view(&p->type))
            return true;
    }
    return false;
}

/*
    Every leaf member gets a flow state before a leak check walks them, so a
    member the source never reads is still checked
    (github.com/thradams/cake/issues/459, owner-resource-059.c).
*/
static void flow_seed_all_members_default(struct flow_ctx* ctx, struct object* p_obj, const struct token* _Opt p_token)
{
    if (p_obj->members.head)
    {
        for (struct object* member = p_obj->members.head; member; member = member->next)
        {
            flow_seed_all_members_default(ctx, member, p_token);
        }
        return;
    }
    flow_seed_member_default(ctx, p_obj, NULL, p_token);
}

/*
    True if p_obj is ctx's pending pre-reported object or a member of it.
    See the field comment in flow3.h.
*/
/*
    The callee receives a reference to `pointee` through a pointer (or array)
    parameter: record what the call does to it and check what it reads.
    Array destinations go through the element type (flow_dest_pointee_is_*).
*/
/* after a call, a pointer the parameter points to holds what its type allows: 0 not a pointer, 1 non-null, 2 may be null */
static int flow_param_pointee_nullability(const struct flow_ctx* ctx, const struct type* p_param_type)
{
    if (!type_is_pointer(p_param_type) || p_param_type->next == NULL || !type_is_pointer(p_param_type->next))
        return 0;
    return !type_is_nonnull(p_param_type->next) ? 2 : 1;
}

/* the call wrote the pointee: its value is what the parameter's type allows, whatever the pointee's own type says */
static void flow_set_pointee_after_call(struct flow_ctx* ctx, const struct object* pointee, const struct token* p_token, int nullability)
{
    if (nullability == 0 || !type_is_pointer(&pointee->type))
        return;
    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, pointee);
    if (e == NULL)
        return;
    flow_alternatives_clear(&e->alternatives);
    struct flow_alternative a =
    {
        .value_kind = FLOW_VALUE_KIND_PTR,
        .value = {.p = NULL},
        .value_relation = FLOW_RELATION_NOT_EQUAL,
        .imaginary = FLOW_IMAGINARY_NONE,
        .p_origin_map = ctx->p_current_flow_branch,
        .p_origin_token = p_token
    };
    if (flow_alternatives_add(&e->alternatives, &a) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }
    if (nullability == 2)
    {
        a.value_relation = FLOW_RELATION_EQUAL;
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }
}

/*
    What a call does to the pointee its parameter receives, recorded for
    flow_visit_function_arguments: it runs after all arguments are evaluated.
    skip_own_object: a mutable parameter does not change the argument's own object.
*/
static void flow_defer_pointee_effect(struct flow_ctx* ctx,
                                      const struct expression* p_expression,
                                      const struct object* p_object_dest,
                                      const struct object* pointee,
                                      const struct flow_branch* _Opt p_target_origin,
                                      const struct object* p_pointer_object,
                                      bool skip_own_object)
{
    const struct token* p_token = p_expression->first_token;
    const bool own_object = skip_own_object && pointee == &p_expression->object;
    enum flow_pointee_effect_kind effect_kind = FLOW_EFFECT_NONE;

    /*
        _Out promises the callee handles a fully uninitialized pointee: owners
        still alive in it are lost (issue #484). Plain _Clear may free owned
        members itself before zeroing (issue #468).
    */
    if (flow_dest_pointee_is_ctor(&p_object_dest->type))
    {
        struct marker clear_marker = expression_to_marker(p_expression);
        flow_check_discarding_owner_before_overwrite(ctx, p_expression, pointee, &clear_marker);
    }

    if (flow_dest_pointee_is_clear(&p_object_dest->type))
        effect_kind = FLOW_EFFECT_CLEAR;
    else if (flow_dest_pointee_is_dtor(&p_object_dest->type))
        effect_kind = FLOW_EFFECT_DTOR;
    else if (flow_dest_pointee_is_ctor(&p_object_dest->type))
        effect_kind = FLOW_EFFECT_ANY;
    else if (type_is_owner(&p_object_dest->type))
        effect_kind = FLOW_EFFECT_LIFETIME_ENDED;
    else if (!flow_dest_pointee_is_const(&p_object_dest->type) && !own_object)
        effect_kind = FLOW_EFFECT_ANY;
    else if (flow_const_calls_reach_pointees(ctx) && !own_object)
        effect_kind = FLOW_EFFECT_REACHABLE_ANY;

    if (effect_kind == FLOW_EFFECT_ANY || effect_kind == FLOW_EFFECT_REACHABLE_ANY)
    {
        /* the state a call leaves starts at the argument's last token: a pointee fabricated while reading the argument starts at its first */
        p_token = p_expression->last_token;
        flow_record_call_effect_argument(ctx, p_expression);
    }

    if (effect_kind != FLOW_EFFECT_NONE &&
        ctx->deferred_effects_count < (int)(sizeof ctx->deferred_effects / sizeof ctx->deferred_effects[0]))
    {
        struct flow_deferred_pointee_effect* e = &ctx->deferred_effects[ctx->deferred_effects_count++];
        e->pointee = pointee;
        e->kind = effect_kind;
        e->p_token = p_token;
        e->p_target_origin = p_target_origin;
        e->p_pointer_object = p_pointer_object;
        e->argument_serial = ctx->argument_serial;
        e->pointee_nullability = flow_param_pointee_nullability(ctx, &p_object_dest->type);
    }
}

static void flow_apply_pointee_param_effect(struct flow_ctx* ctx,
                                            const struct expression* p_expression,
                                            const struct object* p_object_dest,
                                            const struct object* pointee,
                                            bool dtor_here,
                                            const struct flow_branch* _Opt p_origin_filter,
                                            const struct object* p_pointer_object)
{
    const int pointee_nullability = flow_param_pointee_nullability(ctx, &p_object_dest->type);
    flow_defer_pointee_effect(ctx, p_expression, p_object_dest, pointee, p_origin_filter, p_pointer_object, false);

    /*
        An _Out pointee is only written by the callee: what it holds now (null,
        uninitialized...) is not read. Owners it still holds were checked above.
    */
    if (flow_dest_pointee_is_ctor(&p_object_dest->type))
        return;

    /* Also check the pointee for uninitialized / moved state (when the argument itself is read). */
    const bool source_uninit = type_is_uninit(&p_expression->object.type) || type_is_pointed_uninit(&p_expression->object.type);
    const bool check_uninitialized = flow_param_reads_pointee(ctx, &p_object_dest->type) && !source_uninit;
    /* the parameter says if its pointee may be null: an array its elements, `T* _Notnull* p` says *p may not, `T** p` says it may */
    const struct type* gov =
        type_is_array(&p_object_dest->type) ? &p_object_dest->type :
        pointee_nullability != 0 ? p_object_dest->type.next : NULL;
    struct osstream arg_ss = { 0 };
    flow_expression_to_string(p_expression, &arg_ss);
    flow_findings_join(ctx);
    /* an array argument names its elements' storage directly: 'buf', not '*buf' */
    const bool base_is_ptr = !type_is_array(&p_expression->object.type);
    flow_check_object_access(ctx, arg_ss.c_str ? arg_ss.c_str : "", NULL, p_expression, pointee, check_uninitialized, p_origin_filter, true, dtor_here, gov, true, false, true, base_is_ptr, false, NULL);
    flow_findings_end(ctx);
    ss_close(&arg_ss);
}

/* the rest of a parameter pointee's array (MAKE_STATE_ANY_LAZY_ARRAYS), seeded at the function root as it would have been on entry */
static void flow_make_lazy_array(struct flow_ctx* ctx, struct object* _Opt p_array, const struct token* _Opt p_token)
{
    if (p_array == NULL ||
        !type_is_array(&p_array->type) ||
        p_array->type.array_num_elements == 0 ||
        p_array->members.head != NULL)
    {
        return;
    }

    struct flow_branch* p_current = ctx->p_current_flow_branch;
    for (struct flow_branch* p_branch = p_current; p_branch != NULL; p_branch = p_branch->p_parent_map)
    {
        ctx->p_current_flow_branch = p_branch;
    }

    struct object* p_rest = flow_array_rest(ctx, p_array);
    if (p_rest != NULL)
    {
        flow_parameter_object_init_r(ctx, p_rest, &p_rest->type, p_rest->member_designator, p_token, 1, false);
    }
    ctx->p_current_flow_branch = p_current;
}

/*
    Alternative i of p_entry, when it is a non-null pointer with no target,
    gets *pp_pointee, made on first use: one pointee per entry (owner-if-else-052.c).
    Returns the entry to keep walking (the owned copy once written), NULL on out of memory.
*/
static const struct flow_key_alternatives* flow_pointee_resolve_at(struct flow_ctx* ctx,
                                                                         const struct type* p_pointer_type,
                                                                         const struct flow_key_alternatives* p_entry,
                                                                         int i,
                                                                         struct object* * pp_pointee)
{
    const struct flow_key_alternatives* p_result = p_entry;
    const struct flow_alternative* p_alternative = p_entry->alternatives.data[i]; //lint 33
    if (p_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
        p_alternative->value.p == NULL &&
        p_alternative->value_relation == FLOW_RELATION_NOT_EQUAL &&
        !type_is_void_ptr(p_pointer_type))
    {
        if (*pp_pointee == NULL)
        {
            struct object* p_new_pointee = flow_ctx_object_new(ctx);
            if (p_new_pointee != NULL)
            {
                /* make_object, not flow_object_init: an _Opt member is not asserted possibly null, so `if (p->q)` can narrow it (safety-049) */
                struct type pointed_type = type_remove_pointer(p_pointer_type);
                flow_make_object(ctx, &pointed_type, p_new_pointee, MAKE_STATE_ANY);
                type_destroy(&pointed_type);
            }
            *pp_pointee = p_new_pointee;
        }

        /* no pointee past the arena limit: the value stays without a target */
        if (*pp_pointee != NULL)
        {
            struct flow_key_alternatives* p_owned = flow_branch_own_entry(ctx->p_current_flow_branch, p_entry->p_obj_key);
            if (p_owned != NULL && i < p_owned->alternatives.size)
            {
                p_owned->alternatives.data[i]->value.p = *pp_pointee; //lint 33
                p_owned->alternatives.data[i]->value_relation = FLOW_RELATION_EQUAL; //lint 33
                p_result = p_owned;
            }
            else
            {
                flow_stop_out_of_memory(ctx);
                p_result = NULL;
            }
        }
    }
    return p_result;
}

static void flow_check_object_init_assigment(struct flow_ctx* ctx,
                                             const struct expression* p_expression,
                                             const struct object* _Opt p_object_dest, /* uninitialized always */
                                             const struct object* _Opt p_object_src,
                                             enum init_type init_type,
                                             bool dest_is_dtor,
                                             bool dest_is_view)
{
    bool findings_scope_opened = false;

    /*
        The values the destination gets, stored after every source value was
        read: the destination can be reached through the source (`p->last = c`
        with c == p), and a read there must not find what is being written.
    */
    struct flow_alternatives dest_values = { 0 };

    try
    {
        if (ctx->p_current_flow_branch == NULL)
            throw;

        if (p_object_src == NULL || p_object_dest == NULL)
            return;

        /*
            A _Dtor destination accepts a partially-created object: members may be
            null. Propagates down the recursion (dtor_is_opt.c).
        */
        const bool dtor_here = dest_is_dtor || flow_dest_pointee_is_dtor(&p_object_dest->type);

        /*
            A _View destination borrows: nothing moves into it. Propagates down the
            recursion like dest_is_dtor (ownership.c).
        */
        const bool view_here = dest_is_view || type_is_view(&p_object_dest->type) ||
            flow_object_under_view(p_object_dest);

        /*
            Skip only when forwarding an _Out pointee as another call's argument.
            Only INIT_PARAMETER: in `*p = 1;` (INIT_OBJ) p_object_dest is also the
               _Out-qualified pointee, and that write is a real assignment (issue #471).
        */
        if (init_type == INIT_PARAMETER && type_is_out(&p_object_dest->type))
            return;

        struct marker marker = expression_to_marker(p_expression);

        /*
            An array parameter is a pointer: the callee gets the caller's array, so
            apply pointer-parameter effects, not an element copy (issue #461).
            Only the argument itself: an array member of a by-value struct is copied.
        */

        if (init_type == INIT_PARAMETER &&
                p_object_src == &p_expression->object &&
                type_is_array(&p_object_dest->type) &&
                type_is_array(&p_object_src->type))
        {
            /*
                Apply the effect to the caller's array via the argument's REF
                alternatives (`f(p->buf)`); without a REF the argument's own object is
                the array.
            */
            bool array_reached_through_ref = false;
            const struct flow_key_alternatives* p_src_alternatives =
                flow_branch_search_up(ctx->p_current_flow_branch, p_object_src);

            for (int src_index = 0; p_src_alternatives != NULL && src_index < p_src_alternatives->alternatives.size; src_index++)
            {
                const struct flow_alternative* p_src_alternative = p_src_alternatives->alternatives.data[src_index]; //lint 33
                if (p_src_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                        p_src_alternative->value.p != NULL &&
                        p_src_alternative->value.p != p_object_src)
                {
                    flow_apply_pointee_param_effect(ctx, p_expression, p_object_dest,
                                                    p_src_alternative->value.p, dtor_here,
                                                    p_src_alternative->p_origin_map, p_object_src);
                    array_reached_through_ref = true;
                }
            }

            if (!array_reached_through_ref)
            {
                flow_apply_pointee_param_effect(ctx, p_expression, p_object_dest,
                                                p_object_src, dtor_here, NULL, p_object_src);
            }
            return;
        }

        /* a side made without elements (MAKE_STATE_ANY_LAZY_ARRAYS) gets them when the other has them */
        if (p_object_src->members.head && !p_object_dest->members.head)
        {
            flow_make_lazy_array(ctx, (struct object*)p_object_dest, p_expression->first_token);
        }
        else if (!p_object_src->members.head && p_object_dest->members.head)
        {
            flow_make_lazy_array(ctx, (struct object*)p_object_src, p_expression->first_token);
        }

        if (p_object_src->members.head && p_object_dest->members.head)
        {
            /*
                A dereference (`*p`) is a placeholder: its state is in its REF
                alternatives, handled by the per-alternative loop below
                (swap-through-pointers.c).
            */
            const struct flow_key_alternatives* p_src_alts =
                flow_branch_search_up(ctx->p_current_flow_branch, p_object_src);

            /*
                Read each alternative: a REF source is read through the object it names;
                an aggregate with its own state keeps the member path below.
            */
            bool handled_by_reference = false;
            for (int ai = 0; p_src_alts != NULL && ai < p_src_alts->alternatives.size; ai++)
            {
                const struct flow_alternative* a = p_src_alts->alternatives.data[ai]; //lint 33
                if (a->value_kind != FLOW_VALUE_KIND_REF) continue;
                if (a->value.p == NULL || a->value.p == p_object_src) continue;
                if (!a->value.p->members.head) continue;

                const struct flow_branch* p_old_source_ref_origin = ctx->p_source_ref_origin;
                ctx->p_source_ref_origin = a->p_origin_map;
                flow_check_object_init_assigment(ctx, p_expression, p_object_dest,
                                                 a->value.p, init_type, dtor_here, view_here);
                ctx->p_source_ref_origin = p_old_source_ref_origin;
                handled_by_reference = true;
            }
            if (handled_by_reference)
                return;

            /*
                A struct-copy source with no tracked state: the assignment happened with
                unknown values, so the destination's members become ANY
                (struct-copy-from-deref-keeps-initializer.c).
            */
            if (init_type == INIT_OBJ &&
                    !type_is_array(&p_object_src->type) &&
                    !type_is_array(&p_object_dest->type))
            {
                /*
                    Not arrays: C zero-fills elements the initializer omits
                    (array-string-init-zero-fill.c).
                */
                bool src_member_state_known = false;
                for (const struct object* m = p_object_src->members.head;
                        m != NULL && !src_member_state_known;
                        m = m->next)
                {
                    const struct flow_key_alternatives* e =
                        flow_branch_search_up(ctx->p_current_flow_branch, m);
                    if (e != NULL && e->alternatives.size > 0)
                    {
                        src_member_state_known = true;
                    }
                }

                if (!src_member_state_known)
                {
                    if (flow_branch_set_object_any_n(ctx->p_current_flow_branch, p_object_dest,
                                                     p_expression->first_token,
                                                     ctx->ctx->options.enable_cake_contracts,
                                                     flow_calls_release_owned_pointees(ctx), false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    return;
                }
            }

            {
                /*
                    A union's members share storage: once any member is initialized the
                    whole union is, so recurse only on the initialized member(s) and skip
                    the uninitialized siblings.
                */
                const bool union_init = flow_union_is_initialized(ctx, p_object_src);

                if (type_is_array(&p_object_dest->type) && type_is_array(&p_object_src->type))
                {
                    /* each side gets the elements the other has, so they pair up by index (the rests last) */
                    for (const struct object* m = p_object_src->members.head; m != NULL; m = m->next)
                    {
                        if (m->my_index_on_array != OBJECT_ARRAY_REST_INDEX)
                        {
                            flow_array_element(ctx, (struct object*)p_object_dest, m->my_index_on_array);
                        }
                    }
                    for (const struct object* m = p_object_dest->members.head; m != NULL; m = m->next)
                    {
                        if (m->my_index_on_array != OBJECT_ARRAY_REST_INDEX)
                        {
                            flow_array_element(ctx, (struct object*)p_object_src, m->my_index_on_array);
                        }
                    }
                }

                const struct object* member_dest = p_object_dest->members.head;
                const struct object* member_src = p_object_src->members.head; //lint 31 31 31
                while (member_src && member_dest)
                {
                    if (member_src->my_index_on_array == OBJECT_ARRAY_REST_INDEX &&
                        member_dest->my_index_on_array == OBJECT_ARRAY_REST_INDEX &&
                        p_object_src->type.array_num_elements != p_object_dest->type.array_num_elements)
                    {
                        break; /* the rests stand for different elements: `char s[512] = "";` */
                    }
                    if (type_is_array(&p_object_dest->type) &&
                        member_src->my_index_on_array != member_dest->my_index_on_array)
                    {
                        /* sparse arrays: the elements pair up by index, not by position */
                        if (member_src->my_index_on_array < member_dest->my_index_on_array)
                        {
                            member_src = member_src->next;
                        }
                        else
                        {
                            member_dest = member_dest->next;
                        }
                        continue;
                    }
                    if (!(union_init && !flow_object_has_initialized_state(ctx, member_src)))
                        flow_check_object_init_assigment(ctx, p_expression, member_dest, member_src, init_type, dtor_here, view_here);
                    member_src = member_src->next;
                    member_dest = member_dest->next;
                }

                /*
                    C zero-fills the elements an initializer does not supply
                    (`char s[512] = "";`).
                */
                if (init_type == INIT_OBJ && type_is_array(&p_object_dest->type))
                {
                    while (member_dest)
                    {
                        if (flow_branch_set_object_zero(ctx->p_current_flow_branch, member_dest,
                                                        p_expression->first_token) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                        member_dest = member_dest->next;
                    }
                }
                return;
            }
        }
        /* Array-to-pointer decay: a pointer from an array is non-null. */
        if (init_type == INIT_OBJ &&
                type_is_array(&p_object_src->type) &&
                type_is_pointer(&p_object_dest->type))
        {
            struct flow_key_alternatives* e =
                flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest);
            if (e == NULL) throw;
            /* like &array[0] when the array is known, so its lifetime can be checked (issue #210) */
            struct flow_alternatives decayed = { 0 };
            const struct flow_key_alternatives* p_src_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, p_object_src);
            for (int i = 0; p_src_alternatives != NULL && i < p_src_alternatives->alternatives.size; i++)
            {
                const struct flow_alternative* p_src_alt = p_src_alternatives->alternatives.data[i]; //lint 33
                if (p_src_alt->value_kind != FLOW_VALUE_KIND_REF || p_src_alt->value.p == NULL)
                {
                    continue;
                }
                /* each array on its own path (c ? a : b) */
                const struct object* p_first = flow_array_element(ctx, (struct object*)p_src_alt->value.p, 0);
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_PTR,
                    .value = {.p = p_first},
                    .value_relation = p_first != NULL ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                };
                if (flow_alternatives_add(&decayed, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            if (decayed.size == 0)
            {
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_PTR,
                    .value = {.p = NULL},
                    .value_relation = FLOW_RELATION_NOT_EQUAL,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                };
                if (flow_alternatives_add(&decayed, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            flow_alternatives_clear(&e->alternatives);
            e->alternatives = decayed; /* move */
            return;
        }

        /* Function-to-pointer decay: a pointer to a function is non-null. */
        const struct expression* p_designator = skip_parenthesis(p_expression);
        if (init_type == INIT_OBJ &&
                type_is_pointer(&p_object_dest->type) &&
                (type_is_function(&p_object_src->type) ||
                 (p_designator->expression_type == EXPR_PRIMARY_DECLARATOR &&
                  p_designator->declarator != NULL &&
                  type_is_function(&p_designator->declarator->object.type))))
        {
            struct flow_key_alternatives* e =
                flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest);
            if (e == NULL) throw;
            flow_alternatives_clear(&e->alternatives);
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_PTR,
                .value = {.p = NULL},
                .value_relation = FLOW_RELATION_NOT_EQUAL,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = ctx->p_current_flow_branch,
                .p_origin_token = p_expression->first_token
            };
            if (flow_alternatives_add(&e->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            return;
        }

        if (p_object_src->members.head && !p_object_dest->members.head)
        {
            /* Array-to-pointer decay: handled above. */
            /* fall through */
        }

        const struct flow_key_alternatives* p_src_key_alternatives =
            flow_branch_search_up(ctx->p_current_flow_branch, p_object_src);

        /*
            An empty entry is unknown too: `bool n; n = a && b;` when a is not a
            known boolean leaves the result with no values. Not for a pointer:
            ANY would read as "may be null".
        */
        if (p_src_key_alternatives == NULL ||
            (p_src_key_alternatives->alternatives.size == 0 && !type_is_pointer(&p_object_dest->type)))
        {
            /*
                An unknown source ('we know nothing about this value') is not
                uninitialized: a real INIT_OBJ assignment records ANY on the
                destination, e.g. `const bool e = (a || b);`.
            */
            if (init_type == INIT_OBJ)
            {
                /*
                    Only replace an UNINITIALIZED destination: zero-fill / decay paths may
                    already have set a precise state (array-string-init-zero-fill.c).
                */
                const struct flow_key_alternatives* e_cur =
                    flow_branch_search_up(ctx->p_current_flow_branch, p_object_dest);

                bool dest_is_uninitialized = true;
                if (e_cur != NULL && !ctx->assignment_overwrites)
                {
                    for (int i = 0; i < e_cur->alternatives.size; i++)
                    {
                        if (e_cur->alternatives.data[i]->value_relation != FLOW_RELATION_UNINITIALIZED) //lint 33
                        {
                            dest_is_uninitialized = false;
                            break;
                        }
                    }
                }

                struct flow_key_alternatives* e_any = dest_is_uninitialized
                    ? flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest)
                    : NULL;

                if (e_any != NULL)
                {
                    flow_alternatives_clear(&e_any->alternatives);
                    struct flow_alternative a =
                    {
                        .value_kind = FLOW_VALUE_KIND_SIGNED,
                        .value = {.i = ANY_VALUE},
                        .value_relation = FLOW_RELATION_ANY,
                        .imaginary = FLOW_IMAGINARY_NONE,
                        .p_origin_map = ctx->p_current_flow_branch,
                        .p_origin_token = p_expression->first_token
                    };
                    if (flow_alternatives_add(&e_any->alternatives, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }
            return;
        }

        struct flow_key_alternatives* p_dest_key_alternatives = NULL;
        if (init_type == INIT_OBJ)
        {
            p_dest_key_alternatives = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest);
            if (p_dest_key_alternatives == NULL) throw;
            flow_alternatives_clear(&p_dest_key_alternatives->alternatives);
        }

        /*
            One report per finding per assignment (flow_finding_record), not per
            source alternative. The recursive calls (REF sources, members) join the
            outermost scope.
        */
        flow_findings_begin(ctx);
        findings_scope_opened = true;
        const int marker_line = marker.p_token_begin ? marker.p_token_begin->line : 0;

        /* the callee's effects and checks need an argument's pointee as an object, one per entry */
        const bool argument_needs_pointee = init_type == INIT_PARAMETER &&
            type_is_pointer(&p_object_dest->type) &&
            type_is_pointer(&p_expression->object.type);
        struct object* p_argument_pointee = NULL;

        for (int ri = 0; ri < p_src_key_alternatives->alternatives.size; ri++)
        {
            if (argument_needs_pointee)
            {
                /* before the filters below: every value of the entry shares the pointee */
                p_src_key_alternatives = flow_pointee_resolve_at(ctx, &p_expression->object.type, p_src_key_alternatives, ri, &p_argument_pointee);
                if (p_src_key_alternatives == NULL)
                    throw;
            }

            const struct flow_alternative* p_src_alternative = p_src_key_alternatives->alternatives.data[ri]; //lint 33

            if (ctx->p_source_ref_origin != NULL &&
                    !flow_value_on_path(p_src_alternative, ctx->p_source_ref_origin))
            {
                /*
                    a value the followed REF cannot see (other target of a split write,
                    or merged at a join from the other same-object side)
                */
                continue;
            }

            if (p_src_alternative->imaginary == FLOW_IMAGINARY_ENDED &&
                    !flow_branch_is_ancestor_or_self(p_src_alternative->p_origin_map, ctx->p_current_flow_branch))
            {
                /*
                    ENDED fact from a sibling branch not open on this path
                    (deref-after-catch-reset-false-positive.c).
                */
                continue;
            }

            if (p_src_alternative->imaginary == FLOW_IMAGINARY_ENDED)
            {
                /*
                    Already reported by EXPR_UNARY_CONTENT for this object/line; consume it
                    once (see the field comment in flow3.h).
                */
                if (ctx->p_pending_ended_report_obj != NULL &&
                        flow_alternative_line(p_src_alternative) == ctx->pending_ended_report_line)
                {
                    /* an entry with no message: the rest are not reported */
                    flow_finding_already_reported(ctx, p_object_src, marker_line, W_FLOW_LIFETIME_ENDED);
                    ctx->p_pending_ended_report_obj = NULL;
                    continue;
                }

                struct osstream name_ss = { 0 };
                flow_expression_to_string(p_expression, &name_ss);
                struct osstream ss = { 0 };
                ss_fprintf(&ss, "lifetime of '%s' has ended", name_ss.c_str ? name_ss.c_str : "");
                flow_finding_record(ctx, p_object_src, W_FLOW_LIFETIME_ENDED, &marker,
                                    p_src_alternative, p_src_alternative->p_origin_map,
                                    ss.c_str ? ss.c_str : "");
                ss_close(&ss);
                ss_close(&name_ss);
                continue;
            }

            if (init_type == INIT_PARAMETER &&
                    type_is_array(&p_object_dest->type) &&
                    p_object_dest->type.array_num_elements > 0 &&
                    p_src_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
                    p_src_alternative->value.p != NULL)
            {
                /* p points to a[k]: the callee may use a[k] .. a[k + n - 1] */
                size_t element_index = 0;
                const struct object* p_array = object_get_array_of_element(p_src_alternative->value.p, &element_index);
                if (p_array != NULL && p_array->type.array_num_elements > 0)
                {
                    const long long available = (long long)p_array->type.array_num_elements - (long long)element_index;
                    const long long required = (long long)p_object_dest->type.array_num_elements;
                    if (available < required)
                    {
                        struct osstream size_ss = { 0 };
                        ss_fprintf(&size_ss, "only %lld element(s) from the argument pointer, but the parameter array size is %lld",
                                   available, required);
                        flow_finding_record(ctx, p_object_src, W_FLOW_ARGUMENT_SMALLER_THAN_ARRAY_PARAMETER, &marker,
                                            p_src_alternative, p_src_alternative->p_origin_map,
                                            size_ss.c_str ? size_ss.c_str : "");
                        ss_close(&size_ss);
                    }
                }
            }

            if (p_src_alternative->value_kind == FLOW_VALUE_KIND_REF)
            {
                if (p_src_alternative->value.p != p_object_src)
                {
                    const struct flow_branch* p_old_source_ref_origin = ctx->p_source_ref_origin;
                    ctx->p_source_ref_origin = p_src_alternative->p_origin_map;
                    flow_check_object_init_assigment(ctx,
                                                     p_expression,
                                                     p_object_dest,
                                                     p_src_alternative->value.p,
                                                     init_type,
                                                     dtor_here,
                                                     view_here);
                    ctx->p_source_ref_origin = p_old_source_ref_origin;

                    /* on a same-object side the source may be the destination: moving it into itself is not a move */
                    const bool self_move =
                        flow_same_object_side_of(ctx, p_src_alternative->p_origin_map) != NULL &&
                        flow_objects_overlap(p_src_alternative->value.p, p_object_dest);
                    if (type_is_owner(&p_object_dest->type) && !view_here && !self_move)
                    {
                        if (flow_branch_set_object_moved(ctx->p_current_flow_branch,
                                                         p_src_alternative->value.p,
                                                         p_expression->first_token) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                    continue;
                }

                if (init_type == INIT_PARAMETER &&
                        type_is_pointer_or_array(&p_object_dest->type) &&
                        p_src_alternative->value.p != NULL)
                {
                    flow_apply_pointee_param_effect(ctx,
                                                    p_expression,
                                                    p_object_dest,
                                                    p_src_alternative->value.p,
                                                    dtor_here,
                                                    p_src_alternative->p_origin_map,
                                                    p_object_src);
                }

            }

            if (init_type == INIT_OBJ && p_dest_key_alternatives != NULL)
            {
                /* the destination gets the value converted to its type */
                struct flow_alternative dest_value = *p_src_alternative;
                flow_convert_alternative_to_type(ctx, &dest_value, p_object_src, p_object_dest, p_expression->first_token);

                const bool integer_zero =
                    p_src_alternative->value_relation == FLOW_RELATION_EQUAL &&
                    ((p_src_alternative->value_kind == FLOW_VALUE_KIND_SIGNED && p_src_alternative->value.i == 0) ||
                     (p_src_alternative->value_kind == FLOW_VALUE_KIND_UNSIGNED && p_src_alternative->value.u == 0));

                if (integer_zero && type_is_pointer(&p_object_dest->type))
                {
                    /* A null pointer constant assigned to a pointer is a null pointer. */
                    struct flow_alternative null_pointer = *p_src_alternative;
                    null_pointer.value_kind = FLOW_VALUE_KIND_PTR;
                    null_pointer.value.p = NULL;
                    if (flow_alternatives_add(&dest_values, &null_pointer) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else if (flow_same_object_side_of(ctx, ctx->p_source_ref_origin) != NULL &&
                         flow_same_object_side_of(ctx, p_src_alternative->p_origin_map) == NULL)
                {
                    /* the value reached through a REF on a same-object side keeps the side */
                    struct flow_alternative copied = dest_value;
                    copied.p_origin_map = flow_origin_more_specific_keep_sides(ctx, copied.p_origin_map, ctx->p_source_ref_origin);
                    if (flow_alternatives_add(&dest_values, &copied) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else if (ctx->p_current_flow_branch != NULL &&
                         p_src_alternative->p_origin_map != ctx->p_current_flow_branch &&
                         flow_branch_is_ancestor_or_self(p_src_alternative->p_origin_map, ctx->p_current_flow_branch))
                {
                    /* the destination got this value on this path, as a narrowing does */
                    struct flow_alternative assigned = dest_value;
                    assigned.p_origin_map = ctx->p_current_flow_branch;
                    assigned.p_narrowed_from = flow_alternative_narrowed_provenance(p_src_alternative, ctx->p_current_flow_branch);
                    if (flow_alternatives_add(&dest_values, &assigned) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else
                {
                    if (flow_alternatives_add(&dest_values, &dest_value) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }

            if (init_type == INIT_RETURN &&
                    p_src_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
                    p_src_alternative->value.p != NULL)
            {
                /* a pointer into the object of a restrict parameter is not returned */
                for (const struct object* p_target = p_src_alternative->value.p; p_target != NULL; p_target = p_target->parent)
                {
                    for (int k = 0; k < ctx->restrict_pointees_count; k++)
                    {
                        if (ctx->restrict_pointees[k] == p_target && ctx->restrict_parameters[k] != NULL)
                        {
                            const struct token* p_name = ctx->restrict_parameters[k]->name_opt;
                            struct osstream ss = { 0 };
                            ss_fprintf(&ss, "returning a pointer to the object of the restrict parameter '%s'", p_name ? p_name->lexeme : "");
                            flow_finding_record(ctx, p_object_src, W_FLOW_RESTRICT_PARAMETER_RETURNED, &marker,
                                                p_src_alternative, p_src_alternative->p_origin_map, ss.c_str ? ss.c_str : "");
                            ss_close(&ss);
                        }
                    }
                }
            }

            if (p_src_alternative->value_relation == FLOW_RELATION_EQUAL &&
                    p_src_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
                    p_src_alternative->value.p)
            {
                struct osstream ss = { 0 };
                flow_expression_to_string(p_expression, &ss);
                struct osstream ss2 = { 0 };
                ss_fprintf(&ss2, "%s", empty_if_null(ss.c_str));

                if (ss2.c_str == NULL)
                {
                    ss_close(&ss);
                    ss_close(&ss2);
                    throw;
                }

                /* an _Out pointee is only written by the callee: what it holds now is not read */
                if (!type_is_void_ptr(&p_object_dest->type) &&
                    !(init_type == INIT_PARAMETER && flow_dest_pointee_is_ctor(&p_object_dest->type)))
                {
                    const bool source_uninit = type_is_uninit(&p_expression->object.type) || type_is_pointed_uninit(&p_expression->object.type);

                    /*
                        A returned pointee must be initialized unless the return type declares it
                        _Uninitialized (issue #531). INIT_PARAMETER stays checked unless the callee is _Out.
                    */
                    const bool check_unitialized =
                        !flow_dest_pointee_is_ctor(&p_object_dest->type) &&
                        (init_type != INIT_PARAMETER || flow_param_reads_pointee(ctx, &p_object_dest->type)) &&
                        (init_type == INIT_RETURN ? !type_is_pointed_uninit(&p_object_dest->type) : !source_uninit);

                    /*
                        An argument also sees states from arms merged after the pointer was
                        made; an _Owner or _Out parameter may receive consumed members
                        (param-owner-may-leave-object-consumed.c).
                    */
                    const bool is_argument = init_type == INIT_PARAMETER;
                    const bool check_moved =
                        !is_argument ||
                        (!type_is_owner(&p_object_dest->type) && !flow_dest_pointee_is_ctor(&p_object_dest->type));

                    flow_check_object_access(ctx, ss2.c_str ? ss2.c_str : "", NULL, p_expression, p_src_alternative->value.p,
                                             check_unitialized, p_src_alternative->p_origin_map, is_argument, dtor_here, is_argument && flow_param_pointee_nullability(ctx, &p_object_dest->type) != 0 ? p_object_dest->type.next : NULL, check_moved, false, true, true, init_type == INIT_RETURN, init_type == INIT_RETURN ? flow_branch_search_up(ctx->p_current_flow_branch, p_object_src) : NULL);
                }

                /*
                    Moving into `void* _Owner` erases the pointee's type: check its owner
                    members now (void-owner-erasure-leaks-member.c).
                */
                if (type_is_owner(&p_object_dest->type) &&
                        type_is_void_ptr(&p_object_dest->type) &&
                        p_src_alternative->value.p != NULL)
                {
                    /* Force every member's flow state to exist before the leak check (else 'no state' reads as 'nothing to report'), and blame the pointer's own acquisition line rather than this call site, since the member itself was never assigned in this function. User-reported. */
                    struct object* p_pointed_obj =
                        (struct object*)(uintptr_t)p_src_alternative->value.p;
                    if (p_pointed_obj != NULL)
                    {
                        flow_seed_all_members_default(ctx, p_pointed_obj,
                                                      p_src_alternative->p_origin_token);
                    }

                    /* Use the erased expression as root name ("p->m", not ".m"). */
                    struct osstream root_name_ss = { 0 };
                    flow_expression_to_string(p_expression, &root_name_ss);
                    flow_check_object_at_exit(ctx,
                                              &p_src_alternative->value.p->type,
                                              p_src_alternative->value.p,
                                              &marker,
                                              p_expression->first_token,
                                              view_here,
                                              root_name_ss.c_str,
                                              true);
                    ss_close(&root_name_ss);
                }

                if (init_type == INIT_PARAMETER)
                {
                    /* Determine write-effect on the pointee (same as above, but for a PTR alternative). */
                    const struct object* pointee = p_src_alternative->value.p;

                    /* read by the restrict check and by the call result (it may be this pointee) */
                    if (ctx->restrict_arguments_count < FLOW_MAX_RESTRICT_ARGUMENTS)
                    {
                        struct flow_restrict_argument* r = &ctx->restrict_arguments[ctx->restrict_arguments_count++];
                        r->pointee = pointee;
                        r->argument_serial = ctx->argument_serial;
                        r->is_restrict = (p_object_dest->type.type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) != 0;
                        r->is_owner = type_is_owner(&p_object_dest->type);
                        r->is_pointee_const = flow_dest_pointee_is_const(&p_object_dest->type);
                        r->p_argument = p_expression;
                        r->p_same_object_side = flow_same_object_side_of(ctx, p_src_alternative->p_origin_map);
                        if (r->p_same_object_side == NULL)
                        {
                            r->p_same_object_side = flow_same_object_side_of(ctx, ctx->p_source_ref_origin);
                        }
                    }
                    flow_defer_pointee_effect(ctx, p_expression, p_object_dest, pointee, p_src_alternative->p_origin_map, p_object_src, true);
                }

                ss_close(&ss);
                ss_close(&ss2);
            }

            /*
                Null-pointer check for non-optional destination.
                Skipped for a _Dtor destination: a destructor must accept a
                partially-created object, so a null member is allowed there.
            */
            /* An array decays to a non-null pointer: skip it. */
            const bool src_is_array = type_is_array(&p_object_src->type);

            if (ctx->ctx->options.enable_cake_contracts && /* the concept does not depend on safety; only reporting does */
                    !dtor_here &&
                    !src_is_array &&
                    type_is_pointer(&p_object_dest->type) &&
                    /* a parameter not annotated _Opt is assumed non-null: the caller must not pass null */
                    /* only the parameter itself, not its members or a variadic argument */
                    ((init_type == INIT_PARAMETER && (p_object_dest->type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)) ?
                        !type_is_opt(&p_object_dest->type) :
                        type_is_nonnull(&p_object_dest->type)) &&
                    flow_alternative_can_be_zero(p_src_alternative))
            {
                struct osstream name_ss = { 0 };
                flow_expression_to_string(p_expression, &name_ss);
                /* inside a struct copy the null pointer is a member: name 'x.m', not the struct 'x' */
                const char* member = p_object_src->member_designator;
                /* one report for all the targets of the expression (`*pp` to a or b); a member is its own fact */
                const struct object* p_finding_key = p_object_src->parent != NULL ? p_object_src : &p_expression->object;
                if (member && member[0] == '.' && name_ss.c_str &&
                    type_is_struct_or_union(&p_expression->object.type))
                {
                    struct osstream full_ss = { 0 };
                    flow_join_member_name(&full_ss, name_ss.c_str, member + 1);
                    ss_swap(&name_ss, &full_ss);
                    ss_close(&full_ss);
                }
                /* Always name the DESTINATION's type in this message, never the source expression's own type -- the source may legitimately be _Opt itself; it's the destination that disallows null. User-reported: parser.c:5214, `p_token = ctx->current;` where ctx->current is _Opt but p_token isn't. */
                struct osstream ss = { 0 };
                const bool is_null_constant = expression_is_null_pointer_constant(p_expression);

                /* a call: the function is what may return null, 'calloc' instead of 'calloc(1, sizeof(*y))' */
                const struct expression* p_call = skip_parenthesis(p_expression);
                const bool is_call =
                    p_call->expression_type == EXPR_POSTFIX_FUNCTION_CALL &&
                    p_call->left != NULL &&
                    type_is_pointer(&p_expression->object.type); /* not a member of a returned struct */
                if (is_call && p_call->left)
                {
                    struct osstream callee_ss = { 0 };
                    flow_expression_to_string(p_call->left, &callee_ss);
                    ss_swap(&name_ss, &callee_ss);
                    ss_close(&callee_ss);
                }

                const char* fmt =
                    is_call ?
                        (init_type == INIT_PARAMETER ? "'%s' returns a nullable pointer: cannot pass a possibly null value to a parameter that is not _Opt" :
                         init_type == INIT_RETURN ? "'%s' returns a nullable pointer, but the return type is not nullable" :
                                                    "'%s' returns a nullable pointer, but it is assigned to a non-nullable one") :
                    init_type == INIT_PARAMETER ?
                        (is_null_constant ? "cannot pass null pointer '%s' to a parameter that is not _Opt" :
                                            "'%s' may be null: cannot pass a possibly null value to a parameter that is not _Opt") :
                    init_type == INIT_RETURN ?
                        (is_null_constant ? "null pointer '%s' returned, but the return type is not nullable" :
                                            "'%s' may be null, but the return type is not nullable") :
                        (is_null_constant ? "null pointer '%s' assigned to a non-nullable pointer" :
                                            "'%s' may be null, but it is assigned to a non-nullable pointer");
                ss_fprintf(&ss, fmt, name_ss.c_str ? name_ss.c_str : "");
                flow_finding_record(ctx, p_finding_key, W_FLOW_NULLABLE_TO_NON_NULLABLE, &marker,
                                    p_src_alternative, ctx->p_current_flow_branch,
                                    ss.c_str ? ss.c_str : "");
                ss_close(&ss);
                ss_close(&name_ss);
            }

            /*
                Uninitialized check. Not for a value set on a branch this path did
                not take (`if (c) { d(p); p = 0; } if (p) f(p->x);`), the same check
                the null dereference applies.
            */
            if (p_src_alternative->value_relation == FLOW_RELATION_UNINITIALIZED &&
                flow_value_on_path(p_src_alternative, ctx->p_current_flow_branch))
            {
                /*
                    A union member is initialized if any sibling is, also after a branched
                    write (union-branched-member-init.c).
                */
                const bool in_initialized_union =
                    p_object_src->parent != NULL &&
                    flow_union_is_initialized(ctx, p_object_src->parent);

                /* Honour the _Uninitialized contract on the write/return path too (already done on read): a source or destination declared _Uninitialized is not a finding -- e.g. malloc()'s return. Genuinely uninitialized locals still warn. */
                const bool source_uninit =
                    type_is_uninit(&p_expression->object.type) ||
                    type_is_pointed_uninit(&p_expression->object.type);

                const bool dest_accepts_uninit =
                    type_is_uninit(&p_object_dest->type) ||
                    type_is_pointed_uninit(&p_object_dest->type);

                if (!type_is_pointed_out(&p_object_dest->type) && !in_initialized_union &&
                        !source_uninit && !dest_accepts_uninit)
                {
                    const char* verb =
                        init_type == INIT_PARAMETER ? "passing" :
                        init_type == INIT_RETURN ? "returning" :
                        "assigning";

                    struct osstream name_ss = { 0 };
                    const char* object_name = p_object_src->member_designator;
                    if (object_name == NULL || object_name[0] == '\0' || object_name[0] == '.')
                    {
                        /* a '.member' designator is relative: put the expression that reaches it in front */
                        struct osstream expr_ss = { 0 };
                        flow_expression_to_string(p_expression, &expr_ss);
                        if (object_name != NULL && object_name[0] == '.' && expr_ss.c_str &&
                            type_is_struct_or_union(&p_expression->object.type))
                            flow_join_member_name(&name_ss, expr_ss.c_str, object_name + 1);
                        else
                            ss_fprintf(&name_ss, "%s", expr_ss.c_str ? expr_ss.c_str : "");
                        ss_close(&expr_ss);
                        object_name = name_ss.c_str ? name_ss.c_str : "";
                    }

                    struct osstream ss = { 0 };
                    ss_fprintf(&ss, "%s a possibly uninitialized object '%s'", verb, object_name);
                    flow_finding_record(ctx, p_object_src, W_FLOW_UNINITIALIZED, &marker,
                                        p_src_alternative, p_src_alternative->p_origin_map,
                                        ss.c_str ? ss.c_str : "");
                    ss_close(&ss);
                    ss_close(&name_ss);
                }
            }

            /* Moved check (use-after-move) */
            if (p_src_alternative->imaginary == FLOW_IMAGINARY_MOVED &&
                    type_is_owner(&p_object_dest->type))
            {
                struct osstream name_ss = { 0 };
                flow_expression_to_string(p_expression, &name_ss);
                /* W_FLOW_MOVED (32) -- see the note at the other move site. */
                struct osstream ss = { 0 };
                ss_fprintf(&ss, "'%s' was moved", name_ss.c_str ? name_ss.c_str : "");
                flow_finding_record(ctx, p_object_src, W_FLOW_MOVED, &marker,
                                    p_src_alternative, p_src_alternative->p_origin_map,
                                    ss.c_str ? ss.c_str : "");
                ss_close(&ss);
                ss_close(&name_ss);
            }
        }

        if (init_type == INIT_OBJ && dest_values.size > 0)
        {
            /* search again: the checks above may have added entries */
            struct flow_key_alternatives* p_dest_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest);
            if (p_dest_entry == NULL) throw;
            if (flow_alternatives_append(&p_dest_entry->alternatives, &dest_values) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }

        /*
            A copy is a move: copying an _Owner leaf consumes the source. Aggregates
            reach here once per member (`struct S t = *p;`)
            (swap-through-pointers.c).
        */
        /* on a same-object side the source may be the destination: moving it into itself is not a move */
        const bool self_move =
            flow_same_object_side_of(ctx, ctx->p_source_ref_origin) != NULL &&
            flow_objects_overlap(p_object_src, p_object_dest);
        if (!view_here &&
                !self_move &&
                type_is_owner(&p_object_src->type) &&
                type_is_owner(&p_object_dest->type) &&
                !p_object_src->members.head)
        {
            if (flow_branch_set_object_moved(ctx->p_current_flow_branch,
                                             p_object_src,
                                             p_expression->first_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }
    catch
    {
    }

    flow_alternatives_clear(&dest_values);

    if (findings_scope_opened)
        flow_findings_end(ctx);
}

/*
    Overwriting an _Owner member that is live OR unknown (ANY) is a possible
    leak. SPECIAL CASE / known false positive: a member reached through a
    plain pointer parameter is unknown, so it is reported even if the caller
    released it (owner-moved-into-struct-member.c).
*/
/* Collect owner leaves an overwrite would discard first, report afterwards, so one assignment produces one diagnostic instead of once per leaf -- and name the single leaf individually when there's exactly one, otherwise collapse to the aggregate the assignment actually targets. */
struct flow_discarded_owner_scan
{
    int count;
    const char* name; /* designator of the first leaf found */
    const struct flow_alternative* p_alternative; /* where the first leaf's resource came from */
};

static void flow_scan_discarded_owners(struct flow_ctx* ctx,
                                       const struct object* _Opt p_object_dest,
                                       struct flow_discarded_owner_scan* scan)
{
    if (p_object_dest == NULL)
    {
        /*
            A REF alternative's value.p can be NULL when the destination
            pointer (e.g. an _Opt parameter) may itself be null at this
            point -- there is no pointee object to check in that case.
            (The null-dereference itself is reported elsewhere.)
        */
        return;
    }

    if (p_object_dest->members.head)
    {
        for (const struct object* member = p_object_dest->members.head; member; member = member->next)
        {
            flow_scan_discarded_owners(ctx, member, scan);
        }
        return;
    }

    if (!type_is_owner(&p_object_dest->type))
    {
        return;
    }

    /*
        Synthetic parameter-seed placeholders are checked like any other
        member (see the rule above flow_discarded_owner_scan).
    */

    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, p_object_dest);
    if (e == NULL)
    {
        return;
    }

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

        if (p_alternative->imaginary == FLOW_IMAGINARY_MOVED ||
                p_alternative->imaginary == FLOW_IMAGINARY_ENDED)
        {
            continue;
        }

        if (p_alternative->value_relation == FLOW_RELATION_UNINITIALIZED)
        {
            continue;
        }

        /* An ANY-valued _Owner member (unknown, possibly live) counts as live. */

        if (flow_alternative_is_zero(p_alternative))
        {
            continue;
        }

        /*
            One report per LEAF, not per alternative. Alternatives differ only in
            provenance -- the same rule flow_check_object_access and
               flow_check_object_init_assigment apply through
               flow_finding_record.
        */
        if (scan->count == 0)
        {
            scan->name = p_object_dest->member_designator;
            scan->p_alternative = p_alternative;
        }
        scan->count++;
        break;
    }
}

static void flow_check_discarding_owner_before_overwrite(struct flow_ctx* ctx,
                                                         const struct expression* p_expression_dest,
                                                         const struct object* _Opt p_object_dest,
                                                         const struct marker* marker)
{
    struct flow_discarded_owner_scan scan = { 0 };
    flow_scan_discarded_owners(ctx, p_object_dest, &scan);

    if (scan.count == 0)
        return;

    /*
        One leaf: name it. Several: name the assigned object. A top-level
        destination has an empty (not null) designator: test for content.
    */
    const char* designator = scan.name;
    if (scan.count > 1 &&
            p_object_dest != NULL &&
            p_object_dest->member_designator != NULL &&
            p_object_dest->member_designator[0] != '\0')
    {
        designator = p_object_dest->member_designator;
    }

    /*
        The designator is relative to the destination expression: print both
        ("*list" + ".head").
    */
    struct osstream expr_ss = { 0 };
    flow_expression_to_string(p_expression_dest, &expr_ss);
    const char* base = expr_ss.c_str ? expr_ss.c_str : "";

    /* the leaf's designator is a path from the root object; the destination expression already reaches p_object_dest, so only what is below it is appended ('member->key', not 'member->key.key') */
    if (designator != NULL &&
        p_object_dest != NULL &&
        p_object_dest->member_designator != NULL &&
        p_object_dest->member_designator[0] == '.')
    {
        const size_t n = strlen(p_object_dest->member_designator);
        if (strncmp(designator, p_object_dest->member_designator, n) == 0 &&
            (designator[n] == '\0' || designator[n] == '.'))
        {
            designator = designator + n;
        }
    }

    struct osstream name_ss = { 0 };
    if (designator != NULL && designator[0] != '\0' && designator[0] != '.')
    {
        /* without a leading '.' the designator is the whole name, root included ("t.lexeme", "p") */
        ss_fprintf(&name_ss, "%s", designator);
    }
    else if (designator != NULL && designator[0] != '\0')
    {
        flow_join_member_name(&name_ss, base, designator + 1);
    }
    else
    {
        ss_fprintf(&name_ss, "%s", base);
    }

    if (diagnostic(W_FLOW_DISCARDING_OWNER,
               ctx->ctx,
               NULL,
               marker,
               "assignment discards _Owner '%s' without releasing it first",
               name_ss.c_str ? name_ss.c_str : "") &&
        scan.p_alternative != NULL)
    {
        /* where the discarded resource came from, as a note like the other flow diagnostics */
        flow_diagnose_state_origin(ctx, scan.p_alternative, marker, W_FLOW_DISCARDING_OWNER, 0);
    }

    ss_close(&name_ss);
    ss_close(&expr_ss);
}

/*
    Apply a _Clear/_Uninitialized allocation contract to the destination's
    pointee (void* from calloc/malloc loses it at the conversion).
*/
static void flow_apply_alloc_contract_to_dest(struct flow_ctx* ctx,
                                              const struct type* _Opt p_dest_type,
                                              const struct object* _Opt p_object_dest,
                                              const struct expression* _Opt p_src_expression)
{
    if (p_dest_type == NULL || p_object_dest == NULL || p_src_expression == NULL)
        return;

    const struct type* const p_src_type = &p_src_expression->object.type;
    const bool want_zero = type_is_pointed_clear(p_src_type);
    const bool want_uninit = type_is_pointed_uninit(p_src_type);
    /* no contract: a void* _Owner (allocation) still gets a typed pointee, in ANY state */
    const bool want_any = !want_zero && !want_uninit && type_is_void_ptr(p_src_type) && type_is_owner(p_src_type);
    if (!want_zero && !want_uninit && !want_any)
        return;

    if (!type_is_pointer(p_dest_type))
        return;

    struct type pointed_type = type_remove_pointer(p_dest_type);
    if (!type_is_void(&pointed_type))
    {
        struct object* p_pointed = flow_ctx_object_new(ctx);
        if (p_pointed != NULL)
        {
            const struct token* p_token = p_src_expression->first_token;
            flow_make_object(ctx, &pointed_type, p_pointed, MAKE_STATE_ANY);
            if (want_zero)
            {
                if (flow_branch_set_object_zero(ctx->p_current_flow_branch, p_pointed, p_token) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            else if (want_uninit)
            {
                if (flow_branch_set_object_uninitialized(ctx->p_current_flow_branch, p_pointed, p_token) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            /* Repoint the destination's non-null arm; keep its null arm. */
            struct flow_key_alternatives* e =
                flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_object_dest);
            if (e != NULL)
            {
                for (int i = 0; i < e->alternatives.size; i++)
                {
                    struct flow_alternative* a = e->alternatives.data[i]; //lint 33
                    if (a->value_kind != FLOW_VALUE_KIND_PTR) continue;
                    if (flow_alternative_is_zero(a)) continue;
                    a->value.p = p_pointed;
                    a->value_relation = FLOW_RELATION_EQUAL;
                }
            }
        }
    }
    type_destroy(&pointed_type);
}

static void flow_check_assigment(struct flow_ctx* ctx,
                                 const struct expression* p_expression_dest,
                                 const struct expression* p_expression_src)
{
    const struct flow_key_alternatives* p_expression_dest_key_alternatives =
        flow_branch_search_up(ctx->p_current_flow_branch, &p_expression_dest->object);

    /*
        Several possible targets (`*p` after `p = c ? &a : &b`): each is written
        in its own arm and the arms merged. One target: plain overwrite.
    */
    const struct flow_branch* target_origins[16] = { 0 };
    const struct flow_branch* target_narrowed_from[16] = { 0 };
    const struct object* target_objects[16] = { 0 };
    int target_count = 0;
    for (int i = 0;
            p_expression_dest_key_alternatives != NULL &&
            i < p_expression_dest_key_alternatives->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = p_expression_dest_key_alternatives->alternatives.data[i]; //lint 33
        if (p_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                p_alternative->value.p != NULL)
        {
            if (target_count < (int)(sizeof target_origins / sizeof target_origins[0]))
            {
                target_origins[target_count] = p_alternative->p_origin_map;
                target_narrowed_from[target_count] = p_alternative->p_narrowed_from;
                target_objects[target_count] = p_alternative->value.p;
            }
            target_count++;
        }
    }

    struct flow_branch* p_before = ctx->p_current_flow_branch;
    const struct flow_branch* target_arms[16] = { 0 };
    const bool write_in_arms = p_before != NULL &&
        target_count > 1 &&
        target_count <= (int)(sizeof target_arms / sizeof target_arms[0]) &&
        flow_target_origins_exclusive(target_origins, target_narrowed_from, target_objects, target_count);
    /*
        Targets that are not exclusive (a pointer carried by a loop): which one
        is written is not known, so each target may keep its old value. Only the
        values without ownership facts are kept: a moved or ended old value kept
        on a path where the write happened would be a false report.
    */
    const bool write_may_miss = p_before != NULL &&
        target_count > 1 &&
        target_count <= (int)(sizeof target_arms / sizeof target_arms[0]) &&
        !write_in_arms;
    int target_arm_count = 0;

    for (int i = 0;
            p_expression_dest_key_alternatives != NULL &&
            i < p_expression_dest_key_alternatives->alternatives.size; i++)
    {
        const struct flow_alternative* p_expression_dest_alternative =
            p_expression_dest_key_alternatives->alternatives.data[i]; //lint 33

        if (p_expression_dest_alternative->value_kind == FLOW_VALUE_KIND_REF)
        {
            const struct object* p_object_dest = p_expression_dest_alternative->value.p;

            struct flow_branch* p_target_arm = NULL;
            if (write_in_arms && p_before != NULL && p_object_dest != NULL)
            {
                p_target_arm = flow_branch_new_pointer_target_arm(ctx, p_before, p_expression_dest_alternative->p_origin_map, p_expression_dest_alternative->p_narrowed_from);
                if (p_target_arm == NULL)
                {
                    /* never this object on this path */
                    continue;
                }
                ctx->p_current_flow_branch = p_target_arm;
            }

            /* the arms of a write that may miss this target: written, or kept as it was */
            struct flow_branch* p_written_arm = NULL;
            struct flow_branch* p_kept_arm = NULL;
            if (write_may_miss && p_before != NULL && p_object_dest != NULL && p_object_dest->members.head == NULL)
            {
                p_written_arm = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_POINTER_TARGET);
                p_kept_arm = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_POINTER_TARGET);
                struct flow_key_alternatives* p_kept_entry = (p_written_arm != NULL && p_kept_arm != NULL) ?
                    flow_ctx_find_add(ctx, p_kept_arm, p_object_dest) : NULL;

                const struct flow_key_alternatives* p_old = flow_branch_search_up(p_before, p_object_dest);
                for (int k = 0; p_kept_entry != NULL && p_old != NULL && k < p_old->alternatives.size; k++)
                {
                    const struct flow_alternative* p_old_alternative = p_old->alternatives.data[k]; //lint 33
                    if (p_old_alternative->imaginary == FLOW_IMAGINARY_NONE &&
                        p_old_alternative->value_relation != FLOW_RELATION_UNINITIALIZED &&
                        !p_old_alternative->contradicted)
                    {
                        struct flow_alternative kept = *p_old_alternative;
                        kept.p_origin_map = p_kept_arm;
                        if (flow_alternatives_add(&p_kept_entry->alternatives, &kept) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }

                if (p_kept_entry == NULL || p_kept_entry->alternatives.size == 0)
                {
                    /* nothing to keep: a plain overwrite */
                    p_written_arm = NULL;
                    p_kept_arm = NULL;
                }
                else
                {
                    /* written or kept, never both on one path */
                    flow_tag_exclusive_sides(ctx, p_written_arm, p_kept_arm);
                    ctx->p_current_flow_branch = p_written_arm;
                }
            }

            struct marker marker = expression_to_marker(p_expression_dest);
            flow_check_discarding_owner_before_overwrite(ctx, p_expression_dest, p_object_dest, &marker);

            const bool old_assignment_overwrites = ctx->assignment_overwrites;
            ctx->assignment_overwrites = true;
            flow_check_object_init_assigment(ctx,
                                             p_expression_src,
                                             p_object_dest,
                                             &p_expression_src->object,
                                             INIT_OBJ,
                                             false,
                                             false);
            ctx->assignment_overwrites = old_assignment_overwrites;

            /* Retype a void calloc() pointee on the split declare-then-assign path too (already done for the combined declarator-initializer form) -- otherwise member access through it kept manufacturing fresh ANY alternatives, defeating guards like `if (p->m)`. */
            flow_apply_alloc_contract_to_dest(ctx,
                                              &p_expression_dest->object.type,
                                              p_object_dest,
                                              p_expression_src);

            if (p_target_arm != NULL)
            {
                flow_branch_tag_pointer_target_arm(p_target_arm);
                ctx->p_current_flow_branch = p_before;
                target_arms[target_arm_count] = p_target_arm;
                target_arm_count++;
            }

            if (p_written_arm != NULL && p_kept_arm != NULL && p_before != NULL)
            {
                flow_branch_tag_pointer_target_arm(p_written_arm);
                ctx->p_current_flow_branch = p_before;
                const struct flow_branch* const weak_arms[2] = { p_written_arm, p_kept_arm };
                if (flow_branch_merge_arms(p_before, weak_arms, 2) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
        }
    }

    if (p_before != NULL && target_arm_count > 0)
    {
        if (flow_branch_merge_arms(p_before, target_arms, target_arm_count) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }

    /*
        Assigning to an owner lvalue moves the source. Also done here for an
        untracked deep member destination; idempotent with the loop above.
    */
    if (type_is_owner(&p_expression_dest->object.type))
    {
        const struct flow_key_alternatives* p_src =
            flow_branch_search_up(ctx->p_current_flow_branch, &p_expression_src->object);

        for (int i = 0; p_src != NULL && i < p_src->alternatives.size; i++)
        {
            const struct flow_alternative* a = p_src->alternatives.data[i]; //lint 33
            /* on a same-object side the source may be the destination: moving it into itself is not a move */
            bool self_move = false;
            if (a->value_kind == FLOW_VALUE_KIND_REF && a->value.p != NULL && flow_same_object_side_of(ctx, a->p_origin_map) != NULL)
            {
                for (int k = 0; k < target_count && k < (int)(sizeof target_objects / sizeof target_objects[0]); k++)
                {
                    const struct object* p_target = target_objects[k];
                    if (p_target != NULL && flow_objects_overlap(a->value.p, p_target))
                    {
                        self_move = true;
                    }
                }
            }
            if (a->value_kind == FLOW_VALUE_KIND_REF && a->value.p != NULL && !self_move)
            {
                if (flow_branch_set_object_moved(ctx->p_current_flow_branch, a->value.p, p_expression_dest->first_token) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
        }
    }
}

/*
    Make the pointees of a pointer expression's non-null values with no target:
    one per entry, in each REF target's entry (safety-049) and in the expression's own.
*/
static bool flow_pointer_pointee_on_demand(struct flow_ctx* ctx,
                                           const struct expression* p_pointer_expression,
                                           const struct flow_key_alternatives* _Opt p_entry)
{
    bool ok = true;
    struct object* p_own_pointee = NULL;
    for (int i = 0; ok && p_entry != NULL && i < p_entry->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = p_entry->alternatives.data[i]; //lint 33
        if (p_alternative->value_kind == FLOW_VALUE_KIND_REF && p_alternative->value.p != NULL)
        {
            const struct flow_key_alternatives* p_target = flow_branch_search_up(ctx->p_current_flow_branch, p_alternative->value.p);
            struct object* p_target_pointee = NULL;
            for (int k = 0; ok && p_target != NULL && k < p_target->alternatives.size; k++)
            {
                p_target = flow_pointee_resolve_at(ctx, &p_pointer_expression->object.type, p_target, k, &p_target_pointee);
                ok = p_target != NULL;
            }
        }
        else
        {
            p_entry = flow_pointee_resolve_at(ctx, &p_pointer_expression->object.type, p_entry, i, &p_own_pointee);
            ok = p_entry != NULL;
        }
    }
    return ok;
}

/* a is b, or one is a member (at any depth) of the other: `&x->y` and `x` overlap */
static bool flow_objects_overlap(const struct object* a, const struct object* b)
{
    for (const struct object* p = a; p; p = p->parent)
    {
        if (p == b)
            return true;
    }
    for (const struct object* p = b; p; p = p->parent)
    {
        if (p == a)
            return true;
    }
    return false;
}

/*
    Two arguments of a call that may point to the same object, when one of
    them goes to a restrict parameter (C23 6.7.4.2). The pointees were recorded
    by flow_check_object_init_assigment, from index first on.
*/
static void flow_check_restrict_arguments(const struct flow_ctx* ctx, int first)
{
    /* an overlap that exists only on a same-object side is reported in that case, after the plain ones */
    const struct flow_restrict_argument* p_same_object_a = NULL;
    const struct flow_restrict_argument* p_same_object_b = NULL;
    bool reported = false;

    for (int i = first; i < ctx->restrict_arguments_count && !reported; i++)
    {
        const struct flow_restrict_argument* a = &ctx->restrict_arguments[i];
        for (int j = i + 1; j < ctx->restrict_arguments_count && !reported; j++)
        {
            const struct flow_restrict_argument* b = &ctx->restrict_arguments[j];
            const struct expression* p_argument_a = a->p_argument;
            const struct expression* p_argument_b = b->p_argument;
            const struct object* p_pointee_a = a->pointee;
            const struct object* p_pointee_b = b->pointee;
            if (p_pointee_a == NULL ||
                    p_pointee_b == NULL ||
                    !flow_objects_overlap(p_pointee_a, p_pointee_b) ||
                    a->argument_serial == b->argument_serial ||
                    !(a->is_restrict || b->is_restrict) ||
                    p_argument_a == NULL ||
                    p_argument_b == NULL)
                continue;

            if (a->p_same_object_side != NULL || b->p_same_object_side != NULL)
            {
                if (p_same_object_a == NULL)
                {
                    p_same_object_a = a;
                    p_same_object_b = b;
                }
                continue;
            }

            struct osstream name_a = { 0 };
            struct osstream name_b = { 0 };
            flow_expression_to_string(p_argument_a, &name_a);
            flow_expression_to_string(p_argument_b, &name_b);
            const struct marker marker = expression_to_marker(p_argument_b);
            diagnostic(W_FLOW_RESTRICT_ARGUMENTS_ALIAS, ctx->ctx, NULL, &marker,
                       "'%s' and '%s' may point to the same object, but the parameter is restrict",
                       name_a.c_str ? name_a.c_str : "", name_b.c_str ? name_b.c_str : "");
            ss_close(&name_a);
            ss_close(&name_b);
            reported = true; /* one report per call */
        }
    }

    if (!reported && p_same_object_a != NULL && p_same_object_b != NULL &&
        p_same_object_a->p_argument != NULL && p_same_object_b->p_argument != NULL)
    {
        const struct flow_branch* p_side =
            p_same_object_a->p_same_object_side != NULL ? p_same_object_a->p_same_object_side : p_same_object_b->p_same_object_side;
        struct osstream name_a = { 0 };
        struct osstream name_b = { 0 };
        flow_expression_to_string(p_same_object_a->p_argument, &name_a);
        flow_expression_to_string(p_same_object_b->p_argument, &name_b);
        const char* a_text = name_a.c_str ? name_a.c_str : "";
        const char* b_text = name_b.c_str ? name_b.c_str : "";
        const struct marker marker = expression_to_marker(p_same_object_b->p_argument);
        if (p_side != NULL && p_side->same_object_of_parameters)
        {
            /* the restrict of the callee moves up to this function */
            diagnostic(W_FLOW_PARAM_MAY_ALIAS, ctx->ctx, NULL, &marker,
                       "'%s' and '%s' may reach a restrict parameter as the same object; add restrict to '%s' or '%s', or handle %s == %s",
                       a_text, b_text, a_text, b_text, a_text, b_text);
        }
        else
        {
            diagnostic(W_FLOW_RESTRICT_ARGUMENTS_ALIAS, ctx->ctx, NULL, &marker,
                       "in case %s: '%s' and '%s' may point to the same object, but the parameter is restrict",
                       p_side != NULL && p_side->label != NULL ? p_side->label : "", a_text, b_text);
        }
        ss_close(&name_a);
        ss_close(&name_b);
    }
}

static void check_object_true(struct flow_ctx* ctx, const struct object* p_object, const struct flow_alternative* _Opt p_ref, const struct token* p_position_token, const char* _Opt p_argument, const char* _Opt p_contract);

/* the parameter gets the argument's values, not REFs to them: the condition resolves one REF only */
static void flow_add_resolved_values(struct flow_ctx* ctx, struct flow_alternatives* p_dest, const struct object* p_object, const struct flow_alternative* _Opt p_ref, int depth)
{
    const struct flow_key_alternatives* p_entry = flow_branch_search_up(ctx->p_current_flow_branch, p_object);
    if (p_entry == NULL || depth > 8)
        return;

    for (int i = 0; i < p_entry->alternatives.size; i++)
    {
        const struct flow_alternative* alt = p_entry->alternatives.data[i]; //lint 33
        if (p_ref != NULL && !flow_ref_sees_value(p_ref, alt))
            continue;
        if (alt->value_kind == FLOW_VALUE_KIND_REF && alt->value.p != NULL)
            flow_add_resolved_values(ctx, p_dest, alt->value.p, alt, depth + 1);
        else
        {
            if (flow_alternatives_add(p_dest, alt) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }
}

/*
    int f(int a, int b) compile_assert(a > b) compile_assert(result > 0)
    A call checks the conditions in a scratch map where every parameter takes its
    argument's values (taken right after the argument is visited) and 'result'
    takes the call's. The map is dropped after the check.
*/
static struct flow_branch* flow_compile_assert_scratch_new(struct flow_ctx* ctx, const struct param_list* p_param_list)
{
    struct function_declarator* p_function_declarator = p_param_list->p_function_declarator; //lint 120
    if (p_function_declarator == NULL || p_function_declarator->p_compile_assert == NULL)
        return NULL;

    return flow_ctx_arena_new(ctx, ctx->p_current_flow_branch, FLOW_BRANCH_MERGE_TEMP);
}

static void flow_bind_object_values(struct flow_ctx* ctx,
                                    struct flow_branch* p_scratch,
                                    const struct object* p_declared,
                                    const struct object* p_value)
{
    struct flow_key_alternatives* p_entry = flow_ctx_find_add(ctx, p_scratch, p_declared);
    if (p_entry != NULL)
        flow_add_resolved_values(ctx, &p_entry->alternatives, p_value, NULL, 0);
}

static void flow_bind_parameter_argument(struct flow_ctx* ctx,
                                         struct flow_branch* p_scratch,
                                         const struct param* p_param,
                                         const struct expression* p_arg_expr)
{
    const struct parameter_declaration* p_parameter_declaration = p_param->p_parameter_declaration;
    if (p_parameter_declaration == NULL || p_parameter_declaration->declarator == NULL)
        return;

    flow_bind_object_values(ctx, p_scratch, &p_parameter_declaration->declarator->object, &p_arg_expr->object);
}

/*
    After the call, the conditions that use _result hold: the call's value is
    narrowed as `if (condition)` would narrow it (compile_assert and
    runtime_assert alike), in the order they were written.
*/
static void flow_assume_result_compile_asserts(struct flow_ctx* ctx,
                                               struct flow_branch* p_scratch,
                                               struct function_declarator* p_function_declarator,
                                               const struct expression* p_call_expr)
{
    const struct declarator* p_result = p_function_declarator->p_result_declarator;
    if (p_result == NULL)
        return;

    struct flow_branch* p_saved = ctx->p_current_flow_branch;
    struct flow_branch* p_assumed = p_scratch;
    bool narrowed = false;

    flow_bind_object_values(ctx, p_scratch, &p_result->object, &p_call_expr->object);

    for (struct static_assertion* p_assertion = p_function_declarator->p_compile_assert;
         p_assertion;
         p_assertion = p_assertion->next)
    {
        if (p_assertion->constant_expression == NULL || !p_assertion->uses_result)
            continue;

        ctx->p_current_flow_branch = p_assumed;
        const bool saved_not_evaluated = ctx->expression_is_not_evaluated;
        ctx->expression_is_not_evaluated = true;
        struct flow_true_false_branches pair = flow_visit_condition(ctx, p_assertion->constant_expression);
        ctx->expression_is_not_evaluated = saved_not_evaluated;
        if (pair.p_true != NULL)
        {
            p_assumed = pair.p_true;
            narrowed = true;
        }
    }
    ctx->p_current_flow_branch = p_saved;

    if (!narrowed)
        return;

    const struct flow_key_alternatives* p_narrowed = flow_branch_search_up(p_assumed, &p_result->object);
    struct flow_key_alternatives* p_dest = flow_ctx_find_add(ctx, p_saved, &p_call_expr->object);
    if (p_narrowed != NULL && p_dest != NULL)
    {
        flow_alternatives_clear(&p_dest->alternatives);
        if (flow_alternatives_append(&p_dest->alternatives, &p_narrowed->alternatives) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }
}

/*
    The caller checks the conditions that do not use _result (result_conditions
    false); the function checks the ones that do, at each return, with _result
    taking the returned expression (result_conditions true).
*/
static void flow_check_function_compile_asserts(struct flow_ctx* ctx,
                                                struct flow_branch* p_scratch,
                                                struct function_declarator* p_function_declarator,
                                                const struct expression* p_value_expr,
                                                bool result_conditions)
{
    if (result_conditions && p_function_declarator->p_result_declarator != NULL)
        flow_bind_object_values(ctx, p_scratch, &p_function_declarator->p_result_declarator->object, &p_value_expr->object);

    struct flow_branch* p_saved = ctx->p_current_flow_branch;
    ctx->p_current_flow_branch = p_scratch;
    const bool saved_not_evaluated = ctx->expression_is_not_evaluated;
    ctx->expression_is_not_evaluated = true;

    struct osstream call_ss = { 0 };
    flow_expression_to_string(p_value_expr, &call_ss);

    for (struct static_assertion* p_assertion = p_function_declarator->p_compile_assert;
         p_assertion;
         p_assertion = p_assertion->next)
    {
        struct expression* p_condition = p_assertion->constant_expression;
        /* runtime_assert: the caller does not have to prove it */
        if (p_condition == NULL || p_assertion->uses_result != result_conditions ||
            p_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT)
            continue;

        flow_visit_expression(ctx, p_condition);
        struct osstream condition_ss = { 0 };
        flow_expression_to_string(p_condition, &condition_ss);
        struct osstream contract_ss = { 0 };
        ss_fprintf(&contract_ss, "'%s' of the function", condition_ss.c_str ? condition_ss.c_str : "");

        check_object_true(ctx, &p_condition->object, NULL, p_value_expr->first_token,
                          call_ss.c_str ? call_ss.c_str : "", contract_ss.c_str);

        ss_close(&contract_ss);
        ss_close(&condition_ss);
    }

    ss_close(&call_ss);
    ctx->expression_is_not_evaluated = saved_not_evaluated;
    ctx->p_current_flow_branch = p_saved;
}

static struct flow_branch* flow_visit_function_arguments(struct flow_ctx* ctx,
                                          const struct type* p_type,
                                          struct argument_expression_list* p_argument_expression_list)
{
    struct flow_branch* p_assert_scratch = NULL;
    try
    {
        if (ctx->p_current_flow_branch == NULL)
            throw;

        const struct param_list* p_param_list = type_get_func_or_func_ptr_params(p_type);
        if (p_param_list == NULL)
        {
            throw;
        }

        const struct param* p_current_parameter_type = p_param_list->head;
        struct argument_expression* p_current_argument = p_argument_expression_list->head;

        p_assert_scratch = flow_compile_assert_scratch_new(ctx, p_param_list);

        const bool saved_call_has_restrict = ctx->call_has_restrict;
        const int saved_restrict_count = ctx->restrict_arguments_count;
        ctx->call_has_restrict = false;
        for (const struct param* p = p_param_list->head; p; p = p->next)
        {
            if (type_is_pointer(&p->type) && (p->type.type_qualifier_flags & TYPE_QUALIFIER_RESTRICT))
                ctx->call_has_restrict = true;
        }

        /*
            Collect pointee write-effects and apply them after all arguments:
            C evaluates every argument before the call.
        */
        const bool saved_collect = ctx->collect_deferred_effects;
        const int saved_count = ctx->deferred_effects_count;
        ctx->collect_deferred_effects = true;
        ctx->deferred_effects_count = saved_count;

        while (p_current_argument)
        {
            struct expression* p_arg_expr = p_current_argument->expression;
            /* a variadic argument is only read: its own type, as a view */
            struct type variadic_type = { 0 };
            const struct type* p_param_type = &variadic_type;
            if (p_current_parameter_type)
            {
                p_param_type = &p_current_parameter_type->type;
            }
            else
            {
                variadic_type = type_dup(&p_arg_expr->object.type);
                variadic_type.type_qualifier_flags &= ~(TYPE_QUALIFIER_CAKE_OWNER | TYPE_QUALIFIER_CAKE_DTOR |
                                                        TYPE_QUALIFIER_CAKE_OUT | TYPE_QUALIFIER_CAKE_UNINIT);
            }

            struct object param_object = { 0 };
            flow_make_object(ctx, p_param_type, &param_object, MAKE_STATE_UNITIALIZED);

            const struct expression* p_saved_owner_sink = ctx->p_owner_sink;
            ctx->p_owner_sink = flow_owner_sink_of(p_param_type, p_arg_expr);
            flow_visit_expression(ctx, p_arg_expr);
            ctx->p_owner_sink = p_saved_owner_sink;

            ctx->argument_serial++;
            flow_check_object_init_assigment(ctx, p_arg_expr, &param_object, &p_arg_expr->object, INIT_PARAMETER, false, false);

            if (p_current_parameter_type && p_assert_scratch)
                flow_bind_parameter_argument(ctx, p_assert_scratch, p_current_parameter_type, p_arg_expr);

            p_current_argument = p_current_argument->next;
            p_current_parameter_type = p_current_parameter_type ? p_current_parameter_type->next : NULL;
            flow_forget_array_rests_in(ctx, &param_object);
            object_destroy(&param_object);
            type_destroy(&variadic_type);
        }

        if (ctx->call_has_restrict)
        {
            flow_check_restrict_arguments(ctx, saved_restrict_count);
        }
        /* the records stay for the call result; the call removes them */
        ctx->call_has_restrict = saved_call_has_restrict;

        /*
            All arguments evaluated: now apply the deferred write-effects (the
            callee "runs"). Restore the collection state for the caller.
        */
        ctx->collect_deferred_effects = saved_collect;
        for (int group_start = saved_count; group_start < ctx->deferred_effects_count;)
        {
            /*
                The effects of one pointer's values are alternatives: the pointer
                points to one of them. With several, each is applied in its own
                arm (see flow_branch_new_pointer_target_arm) and the arms merged.
            */
            int group_end = group_start + 1;
            while (group_end < ctx->deferred_effects_count &&
                   ctx->deferred_effects[group_end].p_pointer_object == ctx->deferred_effects[group_start].p_pointer_object &&
                   ctx->deferred_effects[group_end].argument_serial == ctx->deferred_effects[group_start].argument_serial)
            {
                group_end++;
            }

            struct flow_branch* p_before = ctx->p_current_flow_branch;
            const struct flow_branch* target_arms[64] = { 0 };
            int target_arm_count = 0;

            const struct flow_branch* target_origins[64] = { 0 };
            for (int i = group_start; i < group_end; i++)
            {
                target_origins[i - group_start] = ctx->deferred_effects[i].p_target_origin;
            }
            const bool apply_in_arms = group_end - group_start > 1 &&
                flow_target_origins_exclusive(target_origins, NULL, NULL, group_end - group_start);

            for (int i = group_start; i < group_end; i++)
            {
                const struct flow_deferred_pointee_effect* e = &ctx->deferred_effects[i];

                /*
                    Copied into a local: the member state of an array element read
                    through a variable index is not tracked, so testing e->pointee
                    in place would not narrow it.
                */
                const struct object* pointee = e->pointee;
                if (pointee == NULL)
                {
                    continue; /* no object to apply the effect to */
                }

                struct flow_branch* p_target_arm = NULL;
                if (apply_in_arms && p_before != NULL)
                {
                    p_target_arm = flow_branch_new_pointer_target_arm(ctx, p_before, e->p_target_origin, NULL);
                    if (p_target_arm == NULL)
                    {
                        continue; /* never this pointee on this path */
                    }
                    ctx->p_current_flow_branch = p_target_arm;
                }

                switch (e->kind)
                {
                    case FLOW_EFFECT_CLEAR:
                        if (flow_branch_apply_dtor_or_clear_effect(ctx->p_current_flow_branch, pointee, true, e->p_token) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    break;
                    case FLOW_EFFECT_LIFETIME_ENDED:
                        if (flow_branch_set_object_lifetime_ended(ctx->p_current_flow_branch, pointee, e->p_token) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    break;
                    case FLOW_EFFECT_ANY:
                        
                        if (flow_branch_set_object_any_n(ctx->p_current_flow_branch,
                            pointee,
                            e->p_token,
                            ctx->ctx->options.enable_cake_contracts,
                            flow_calls_release_owned_pointees(ctx),
                            flow_calls_reach_pointees(ctx)) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }

                        flow_set_pointee_after_call(ctx, pointee, e->p_token, e->pointee_nullability);
                    break;
                    case FLOW_EFFECT_REACHABLE_ANY:
                        if (flow_branch_set_reachable_any_n(ctx->p_current_flow_branch,
                            pointee,
                            e->p_token,
                            ctx->ctx->options.enable_cake_contracts) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    break;

                    case FLOW_EFFECT_DTOR:
                        if (flow_branch_apply_dtor_or_clear_effect(ctx->p_current_flow_branch, pointee, false, e->p_token) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    break;
                    default:
                    break;
                }

                if (p_target_arm != NULL && p_before != NULL)
                {
                    flow_branch_tag_pointer_target_arm(p_target_arm);
                    ctx->p_current_flow_branch = p_before;
                    target_arms[target_arm_count] = p_target_arm;
                    target_arm_count++;
                }
            }

            if (p_before != NULL && target_arm_count > 0)
            {
                if (flow_branch_merge_arms(p_before, target_arms, target_arm_count) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            group_start = group_end;
        }
        ctx->deferred_effects_count = saved_count;

        /* Variadic tail – visit remaining arguments with no paired parameter */
        while (p_current_argument)
        {
            flow_visit_expression(ctx, p_current_argument->expression);
            p_current_argument = p_current_argument->next;
        }
    }
    catch
    {
    }
    return p_assert_scratch;
}

static void flow_check_dianostic_suppression(struct flow_ctx* ctx, const struct token* p_token)
{
    check_dianostic_suppression_phase(ctx->ctx, p_token, 2);
}


/* The value for ctx->p_owner_sink while visiting p_src, the source of a p_dest_type destination. */
static const struct expression* flow_owner_sink_of(const struct type* p_dest_type, const struct expression* p_src)
{
    return type_is_owner(p_dest_type) ? skip_parenthesis(p_src) : NULL;
}

/*
    A write through an unknown index writes some element: invalidate the
    whole array. The array is reached through the left operand's REF
    alternatives (pointer into an array: follow object.parent).
    ctx->p_subscript_being_written keeps that entry until the write.
*/
static void flow_invalidate_unknown_index_write(struct flow_ctx* ctx,
                                                const struct expression* _Opt p_dest)
{
    const struct expression* p_subscript = NULL;
    if (p_dest != NULL)
    {
        p_subscript = skip_parenthesis(p_dest);
    }

    if (p_subscript != NULL &&
            p_subscript->expression_type == EXPR_POSTFIX_ARRAY &&
            p_subscript->left != NULL &&
            p_subscript->right != NULL)
    {
        /*
            Pinned to one element: the normal assignment path updates it. Inside a
            loop body only a constant expression is pinned; a flow-derived index
            changes every iteration.
        */
        const bool index_is_pinned =
            object_has_constant_value(&p_subscript->right->object) ||
            (ctx->iteration_pass == 0 && object_has_known_value(&p_subscript->right->object));

        if (!index_is_pinned)
        {
            const bool left_is_array = type_is_array(&p_subscript->left->object.type);
            const bool enable_cake_contracts = ctx->ctx->options.enable_cake_contracts;

            /*
                Pass 0 counts the arrays the write can land in, pass 1 invalidates them:
                each in its own arm when there are several; past the arm limit, on every
                path.
            */
            struct flow_branch* p_before = ctx->p_current_flow_branch;
            const struct flow_branch* target_arms[16] = { 0 };
            const struct flow_branch* target_origins[16] = { 0 };
            int target_arm_count = 0;
            int target_count = 0;
            bool write_in_arms = false;

            const struct flow_key_alternatives* p_left_entry =
                flow_branch_search_up(ctx->p_current_flow_branch, &p_subscript->left->object);

            for (int pass = 0; pass < 2; pass++)
            {
                if (pass == 1)
                {
                    write_in_arms = p_before != NULL &&
                        target_count > 1 &&
                        target_count <= (int)(sizeof target_arms / sizeof target_arms[0]) &&
                        flow_target_origins_exclusive(target_origins, NULL, NULL, target_count);
                }

                for (int left_index = 0; p_left_entry != NULL && left_index < p_left_entry->alternatives.size; left_index++)
                {
                    const struct flow_alternative* p_left_alternative = p_left_entry->alternatives.data[left_index]; //lint 33

                    /*
                        p[i]: the REF target is the pointer; the write lands in what
                        it points to, the pointer keeps its value
                    */
                    const struct flow_key_alternatives* p_pointer_entry = NULL;
                    if (!left_is_array &&
                            p_left_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                            p_left_alternative->value.p != NULL)
                    {
                        p_pointer_entry = flow_branch_search_up(p_before, p_left_alternative->value.p);
                    }

                    const int candidate_count = p_pointer_entry != NULL ? p_pointer_entry->alternatives.size : 1;
                    for (int candidate_index = 0; candidate_index < candidate_count; candidate_index++)
                    {
                        const struct flow_alternative* p_candidate =
                            p_pointer_entry != NULL ? p_pointer_entry->alternatives.data[candidate_index] : p_left_alternative; //lint 33

                        const struct object* p_target = NULL;
                        if (left_is_array)
                        {
                            /* v[i]: the REF target is the array itself */
                            if (p_candidate->value_kind == FLOW_VALUE_KIND_REF)
                            {
                                p_target = p_candidate->value.p;
                            }
                        }
                        else if (p_candidate->value_kind == FLOW_VALUE_KIND_PTR && p_candidate->value.p != NULL)
                        {
                            /*
                                p[i], or (p + 1)[i] whose operand is a pointer value.
                                `int* p = a;` points at a[0]; p[i] can reach every element of a
                            */
                            p_target = p_candidate->value.p;
                            const struct object* p_enclosing = p_candidate->value.p->parent;
                            while (p_enclosing != NULL && type_is_array(&p_enclosing->type))
                            {
                                p_target = p_enclosing;
                                p_enclosing = p_enclosing->parent;
                            }
                        }

                        if (p_target != NULL && pass == 0)
                        {
                            if (target_count < (int)(sizeof target_origins / sizeof target_origins[0]))
                            {
                                target_origins[target_count] = p_candidate->p_origin_map;
                            }
                            target_count++;
                        }
                        else if (p_target != NULL)
                        {
                            struct flow_branch* p_target_arm = NULL;
                            if (write_in_arms && p_before != NULL)
                            {
                                p_target_arm = flow_branch_new_pointer_target_arm(ctx, p_before, p_candidate->p_origin_map, NULL);
                            }

                            if (!write_in_arms || p_target_arm != NULL)
                            {
                                if (p_target_arm != NULL)
                                {
                                    ctx->p_current_flow_branch = p_target_arm;
                                }

                                if (flow_branch_set_object_any_n(ctx->p_current_flow_branch,
                                                                 p_target,
                                                                 p_subscript->first_token,
                                                                 enable_cake_contracts, flow_calls_release_owned_pointees(ctx), false) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }

                                if (p_target_arm != NULL && p_before != NULL)
                                {
                                    flow_branch_tag_pointer_target_arm(p_target_arm);
                                    ctx->p_current_flow_branch = p_before;
                                    target_arms[target_arm_count] = p_target_arm;
                                    target_arm_count++;
                                }
                            }
                        }
                    }
                }
            }

            if (p_before != NULL && target_arm_count > 0)
            {
                if (flow_branch_merge_arms(p_before, target_arms, target_arm_count) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
        }

        flow_branch_remove(ctx->p_current_flow_branch, &p_subscript->left->object);
    }
}

/* "file:line:col: note: static_debug", so the output is linked to the line like a diagnostic */
static void flow_static_debug_header(const struct flow_ctx* ctx, const struct token* p_token)
{
    struct osstream ss = { 0 };
    ss_print_diagnostic_header(&ss,
                               p_token->token_origin ? p_token->token_origin->lexeme : "",
                               p_token->line, p_token->col,
                               ctx->ctx->options.diagnostic_ouput_format,
                               !ctx->ctx->options.color_disabled,
                               false,
                               W_LOCATION, false, false, true, "static_debug");
    printf("%s", ss.c_str ? ss.c_str : "");
    ss_close(&ss);
}

static void flow_expression_static_debug(struct flow_ctx* ctx, const struct expression* p_expression)
{
    p_expression = skip_parenthesis(p_expression);
    struct flow_debug_filter filter = { 0 };
    object_static_debug_collect(ctx, &p_expression->object, &filter, 0);
    flow_branch_raw_dump(ctx->p_current_flow_branch, &ctx->flow_branch_arena, !ctx->ctx->options.color_disabled, &filter);
}

/*
    Visits an expression whose value is tested (if, loops, ?:, !, &&, ||):
    flow_narrow_map_into then checks it for warning 30.
*/
static struct flow_true_false_branches flow_visit_condition(struct flow_ctx* ctx, struct expression* p_expression)
{
    const struct expression* p_previous = ctx->p_condition;
    ctx->p_condition = skip_parenthesis(p_expression);
    struct flow_true_false_branches pair = flow_visit_expression(ctx, p_expression);
    ctx->p_condition = p_previous;
    return pair;
}


/* alt as a condition keeps it: now on the arm origin */
static struct flow_alternative flow_alt_narrowed(const struct flow_alternative* alt, const struct flow_branch* _Opt origin, const struct token* _Opt p_token)
{
    struct flow_alternative tagged = *alt;
    tagged.p_origin_map = origin;
    tagged.p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin);
    tagged.p_origin_token = p_token;
    return tagged;
}

static int narrow_value_by_constant(const struct flow_alternative* alt,
                                     long long c,
                                     bool is_equal, /* true for ==, false for != */
                                     struct flow_alternatives* true_alts,
                                     struct flow_alternatives* false_alts,
                                     const struct flow_branch* _Opt origin,
                                     const struct token* _Opt p_token,
                                     bool object_is_pointer /* an unknown value of a pointer narrows to a pointer */,
                                     bool c_is_address /* c came from a pointer value: NULL or a real object */)
{
    int error = 0;
    if (alt->value_relation == FLOW_RELATION_UNINITIALIZED)
    {
        return error;
    }

    /* Extract numeric value from the alternative if possible */
    long long val = 0;
    bool is_ptr = object_is_pointer;
    if (alt->value_kind == FLOW_VALUE_KIND_SIGNED)
    {
        val = alt->value.i;
    }
    else if (alt->value_kind == FLOW_VALUE_KIND_UNSIGNED)
    {
        val = (long long)alt->value.u;
    }
    else if (alt->value_kind == FLOW_VALUE_KIND_PTR)
    {
        val = (uintptr_t)alt->value.p;
        is_ptr = true;
    }
    else if (alt->value_kind == FLOW_VALUE_KIND_REF)
    {
        /* REF should have been resolved before calling this function */
        return error;
    }
    else
    {
        return error;
    }

    /* a pointer compared with a nonzero integer, e.g. p == (T*)10: .p must stay NULL or a real object, so keep alt on both sides */
    if (is_ptr && c != 0 && !c_is_address)
    {
        struct flow_alternative t = flow_alt_narrowed(alt, origin, p_token);
        struct flow_alternative f = flow_alt_narrowed(alt, origin, p_token);
        if (flow_alternatives_add(true_alts, &t) != 0 || flow_alternatives_add(false_alts, &f) != 0)
        {
            error = ENOMEM;
        }
        return error;
    }

    if (alt->value_relation == FLOW_RELATION_EQUAL)
    {
        bool result = is_equal ? (val == c) : (val != c);
        if (result)
        {
            struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
            if (flow_alternatives_add(true_alts, &tagged) != 0)
            {
                error = ENOMEM;
            }
        }
        else
        {
            struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
            if (flow_alternatives_add(false_alts, &tagged) != 0)
            {
                error = ENOMEM;
            }
        }
    }
    else if (alt->value_relation == FLOW_RELATION_NOT_EQUAL)
    {
        if (val == c)
        {
            /* Already known to be NOT_EQUAL c */
            if (is_equal)
            {
                /* == c is false, keep NOT_EQUAL c in false branch only */
                struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
                if (flow_alternatives_add(false_alts, &tagged) != 0)
                {
                    error = ENOMEM;
                }
            }
            else
            {
                /* != c is true, keep NOT_EQUAL c in true branch only */
                struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
                if (flow_alternatives_add(true_alts, &tagged) != 0)
                {
                    error = ENOMEM;
                }
            }
        }
        else
        {
            /* val != c */
            if (is_equal)
            {
                /* For true branch of ==, we must enforce x == c, overriding the NOT_EQUAL val */
                struct flow_alternative v = { 0 };
                if (is_ptr)
                {
                    v.value_kind = FLOW_VALUE_KIND_PTR;
                    v.value.p = (const struct object*)(uintptr_t)c;
                }
                else
                {
                    v.value_kind = FLOW_VALUE_KIND_SIGNED;
                    v.value.i = c;
                }
                struct flow_alternative a_eq =
                {
                    .value_kind = v.value_kind,
                    .value = v.value,
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = origin,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(true_alts, &a_eq) != 0)
                {
                    error = ENOMEM;
                }
                /* For false branch, keep the original NOT_EQUAL val (we lose the info x != c) */
                struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
                if (flow_alternatives_add(false_alts, &tagged) != 0)
                {
                    error = ENOMEM;
                }
            }
            else
            {
                /*
                    For !=, the condition x != c is not determined by x != val when val != c,
                    so we keep NOT_EQUAL val in both branches
                */
                {
                    struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
                    if (flow_alternatives_add(true_alts, &tagged) != 0)
                    {
                        error = ENOMEM;
                    }
                }
                {
                    struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
                    if (flow_alternatives_add(false_alts, &tagged) != 0)
                    {
                        error = ENOMEM;
                    }
                }
            }
        }
    }
    else if (alt->value_relation == FLOW_RELATION_ANY)
    {
        /* Unknown value – refine to EQUAL c for true, NOT_EQUAL c for false */
        struct flow_alternative v = { 0 };
        if (is_ptr)
        {
            v.value_kind = FLOW_VALUE_KIND_PTR;
            v.value.p = (const struct object*)(uintptr_t)c;
        }
        else
        {
            v.value_kind = FLOW_VALUE_KIND_SIGNED;
            v.value.i = c;
        }
        if (is_equal)
        {
            struct flow_alternative a_eq =
            {
                .value_kind = v.value_kind,
                .value = v.value,
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = alt->imaginary,
                .p_origin_map = origin,
                .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
                .p_origin_token = p_token
            };
            struct flow_alternative a_ne =
            {
                .value_kind = v.value_kind,
                .value = v.value,
                .value_relation = FLOW_RELATION_NOT_EQUAL,
                .imaginary = alt->imaginary,
                .p_origin_map = origin,
                .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(true_alts, &a_eq) != 0)
            {
                error = ENOMEM;
            }
            if (flow_alternatives_add(false_alts, &a_ne) != 0)
            {
                error = ENOMEM;
            }
        }
        else
        {
            struct flow_alternative a_ne =
            {
                .value_kind = v.value_kind,
                .value = v.value,
                .value_relation = FLOW_RELATION_NOT_EQUAL,
                .imaginary = alt->imaginary,
                .p_origin_map = origin,
                .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
                .p_origin_token = p_token
            };
            struct flow_alternative a_eq =
            {
                .value_kind = v.value_kind,
                .value = v.value,
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = alt->imaginary,
                .p_origin_map = origin,
                .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(true_alts, &a_ne) != 0)
            {
                error = ENOMEM;
            }
            if (flow_alternatives_add(false_alts, &a_eq) != 0)
            {
                error = ENOMEM;
            }
        }
    }
    else
    {
        /*
            Half-line constraint meets ==/!=: the equality branch pins the value,
            the other keeps the range (`x > 0 && x == 5`).
        */
        struct flow_alternative a_eq =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = c},
            .value_relation = FLOW_RELATION_EQUAL,
            .imaginary = alt->imaginary,
            .p_origin_map = origin,
            .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
            .p_origin_token = p_token
        };
        struct flow_alternative a_range = flow_alt_narrowed(alt, origin, p_token);
        if (is_equal)
        {
            if (flow_alternatives_add(true_alts, &a_eq) != 0)
            {
                error = ENOMEM;
            }
            if (flow_alternatives_add(false_alts, &a_range) != 0)
            {
                error = ENOMEM;
            }
        }
        else
        {
            if (flow_alternatives_add(true_alts, &a_range) != 0)
            {
                error = ENOMEM;
            }
            if (flow_alternatives_add(false_alts, &a_eq) != 0)
            {
                error = ENOMEM;
            }
        }
    }
    return error;
}

/*
    Map a relational operator (variable on the LEFT: `var OP c`) to the
    flow_relation recorded for the variable on the requested branch.
*/
static enum flow_relation flow_relation_for_op(enum expression_type op, bool true_branch)
{
    switch (op)
    {
        case EXPR_RELATIONAL_BIGGER_THAN:
            return true_branch ? FLOW_RELATION_GREATER : FLOW_RELATION_LESS_EQUAL;
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            return true_branch ? FLOW_RELATION_GREATER_EQUAL : FLOW_RELATION_LESS;
        case EXPR_RELATIONAL_LESS_THAN:
            return true_branch ? FLOW_RELATION_LESS : FLOW_RELATION_GREATER_EQUAL;
        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            return true_branch ? FLOW_RELATION_LESS_EQUAL : FLOW_RELATION_GREATER;
        default:
            return FLOW_RELATION_ANY;
    }
}

/* `c OP var` is equivalent to `var swapped(OP) c`. */
static enum expression_type flow_swap_relational(enum expression_type op)
{
    switch (op)
    {
        case EXPR_RELATIONAL_BIGGER_THAN:
            return EXPR_RELATIONAL_LESS_THAN;
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            return EXPR_RELATIONAL_LESS_OR_EQUAL_THAN;
        case EXPR_RELATIONAL_LESS_THAN:
            return EXPR_RELATIONAL_BIGGER_THAN;
        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            return EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN;
        default:
            break;
    }
    return op;
}

/*
    Narrow one value of `var` for `var OP c` into true/false alternatives: an
    EQUAL value goes to the branch it satisfies, ANY becomes a half-line, the
    rest goes to both branches.
*/
static int narrow_value_by_relational(const struct flow_alternative* alt,
                                       long long c,
                                       enum expression_type op, /* var OP c */
                                       struct flow_alternatives* true_alts,
                                       struct flow_alternatives* false_alts,
                                       const struct flow_branch* _Opt origin,
                                       const struct token* _Opt p_token)
{
    int error = 0;
    if (alt->value_relation == FLOW_RELATION_UNINITIALIZED)
    {
        return error;
    }

    long long lo = 0, hi = 0;
    if (alt->value_relation == FLOW_RELATION_EQUAL &&
            flow_alt_to_interval(alt, &lo, &hi))
    {
        /* Concrete value: route to whichever branch it satisfies. */
        bool t = flow_scalar_relation_holds(lo, op, c);
        struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
        if (flow_alternatives_add(t ? true_alts : false_alts, &tagged) != 0)
        {
            error = ENOMEM;
        }
        return error;
    }

    if (alt->value_relation == FLOW_RELATION_ANY &&
            (alt->value_kind == FLOW_VALUE_KIND_SIGNED ||
                alt->value_kind == FLOW_VALUE_KIND_UNSIGNED) &&
            alt->imaginary == FLOW_IMAGINARY_NONE)
    {
        struct flow_alternative a_true =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = c},
            .value_relation = flow_relation_for_op(op, true),
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = origin,
            .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
            .p_origin_token = p_token
        };
        struct flow_alternative a_false =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = c},
            .value_relation = flow_relation_for_op(op, false),
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = origin,
            .p_narrowed_from = flow_alternative_narrowed_provenance(alt, origin),
            .p_origin_token = p_token
        };
        if (flow_alternatives_add(true_alts, &a_true) != 0)
        {
            error = ENOMEM;
        }
        if (flow_alternatives_add(false_alts, &a_false) != 0)
        {
            error = ENOMEM;
        }
        return error;
    }

    /*
        An existing half-line constraint is intersected with a later,
        different relational condition's range, not copied unchanged into
        both branches (narrow-half-line-against-relational.c). Non-numeric
        cases fall through unchanged.
    */
    long long alt_lo = 0, alt_hi = 0;
    if (alt->imaginary == FLOW_IMAGINARY_NONE && flow_alt_to_interval(alt, &alt_lo, &alt_hi))
    {
        struct flow_alternative cond_true =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = c},
            .value_relation = flow_relation_for_op(op, true)
        };
        struct flow_alternative cond_false =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = c},
            .value_relation = flow_relation_for_op(op, false)
        };
        long long t_lo = 0, t_hi = 0, f_lo = 0, f_hi = 0;
        bool have_t = flow_alt_to_interval(&cond_true, &t_lo, &t_hi);
        bool have_f = flow_alt_to_interval(&cond_false, &f_lo, &f_hi);

        if (have_t && alt_lo <= t_hi && t_lo <= alt_hi)
        {
            struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
            /*
                Clip to the intersection -- overlapping is not enough. An
                alternative already known `<= 0` narrowed by `< 0` must
                become `< 0` on the true branch; keeping it at `<= 0` left
                zero live and reported a false division by zero.
            */
            flow_alt_set_interval(&tagged,
                                  alt_lo > t_lo ? alt_lo : t_lo,
                                  alt_hi < t_hi ? alt_hi : t_hi);
            if (flow_alternatives_add(true_alts, &tagged) != 0)
            {
                error = ENOMEM;
            }
        }
        if (have_f && alt_lo <= f_hi && f_lo <= alt_hi)
        {
            struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
            flow_alt_set_interval(&tagged,
                                  alt_lo > f_lo ? alt_lo : f_lo,
                                  alt_hi < f_hi ? alt_hi : f_hi);
            if (flow_alternatives_add(false_alts, &tagged) != 0)
            {
                error = ENOMEM;
            }
        }
        return error;
    }

    /*
        NOT_EQUAL, pointers, or MOVED/ENDED state: keep unchanged in both
        branches (conservative fallback).
    */
    struct flow_alternative tagged = flow_alt_narrowed(alt, origin, p_token);
    if (flow_alternatives_add(true_alts, &tagged) != 0)
    {
        error = ENOMEM;
    }
    if (flow_alternatives_add(false_alts, &tagged) != 0)
    {
        error = ENOMEM;
    }
    return error;
}

/*
    The constant values one operand of a comparison has, one per path, as the
    pair walk of flow_comparison_result_alts finds them. A var compared with
    them is narrowed on each (flow_narrow_operand). A pointer keeps one
    value: two addresses are the sides of a same-object hypothesis (p == p2),
    which the condition walk handles, not this narrowing (param-alias-guard.c).
*/
#define FLOW_CONSTANT_SET_MAX 8
struct flow_constant_set
{
    long long values[FLOW_CONSTANT_SET_MAX];
    int count;
    /* some value is not a known constant, or there are too many */
    bool not_constant;
    bool is_pointer;
};

static void flow_constant_set_record(struct flow_constant_set* p_set, const struct flow_alternative* p_value)
{
    if (p_set->not_constant)
    {
        return;
    }

    if (p_value->value_relation != FLOW_RELATION_EQUAL)
    {
        p_set->not_constant = true;
        return;
    }

    long long c = 0;
    if (p_value->value_kind == FLOW_VALUE_KIND_SIGNED)
    {
        c = p_value->value.i;
    }
    else if (p_value->value_kind == FLOW_VALUE_KIND_UNSIGNED)
    {
        c = (long long)p_value->value.u;
    }
    else if (p_value->value_kind == FLOW_VALUE_KIND_PTR)
    {
        c = (long long)(uintptr_t)p_value->value.p;
        p_set->is_pointer = true;
    }
    else
    {
        p_set->not_constant = true;
        return;
    }

    for (int i = 0; i < p_set->count; i++)
    {
        if (p_set->values[i] == c)
        {
            return;
        }
    }
    if (p_set->count == (p_set->is_pointer ? 1 : FLOW_CONSTANT_SET_MAX))
    {
        p_set->not_constant = true;
        return;
    }
    p_set->values[p_set->count++] = c;
}

static bool flow_constant_set_is_known(const struct flow_constant_set* p_set)
{
    return !p_set->not_constant && p_set->count > 0;
}

/* p_map is on a side of a same-object hypothesis: its own, or as an implied fact */
static bool flow_map_has_same_object_fact(const struct flow_branch* _Opt p_map)
{
    bool found = false;
    for (const struct flow_branch* p_branch = p_map; p_branch != NULL && !found; p_branch = p_branch->p_parent_map)
    {
        found = p_branch->kind == FLOW_BRANCH_SAME_OBJECT || p_branch->kind == FLOW_BRANCH_NOT_SAME_OBJECT;
        for (int fact_index = 0; fact_index < p_branch->implied_facts.count && !found; fact_index++)
        {
            const enum flow_branch_kind kind = p_branch->implied_facts.data[fact_index].kind;
            found = kind == FLOW_BRANCH_SAME_OBJECT || kind == FLOW_BRANCH_NOT_SAME_OBJECT;
        }
    }
    return found;
}

/* what `var OP c` says on an arm no value of p_object takes (see flow_alternative.contradicted) */
static int flow_add_contradicted_fact(struct flow_alternatives* p_arm_values,
                                       const struct object* p_object,
                                       long long c,
                                       enum expression_type op,
                                       bool true_branch,
                                       const struct flow_branch* p_arm,
                                       const struct token* _Opt p_token)
{
    int error = 0;
    enum flow_relation relation = flow_relation_for_op(op, true_branch);
    if (op == EXPR_EQUALITY_EQUAL || op == EXPR_EQUALITY_NOT_EQUAL)
        relation = (op == EXPR_EQUALITY_EQUAL) == true_branch ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL;

    /* comparing with another pointer: c is that object's address, and a value no path has must not point to it */
    const bool is_pointer = type_is_pointer(&p_object->type);
    if (is_pointer && c != 0)
    {
        c = 0;
        relation = FLOW_RELATION_NOT_EQUAL;
    }

    struct flow_alternative a =
    {
        .value_kind = is_pointer ? FLOW_VALUE_KIND_PTR : FLOW_VALUE_KIND_SIGNED,
        .value = {.i = c},
        .value_relation = relation,
        .imaginary = FLOW_IMAGINARY_NONE,
        .p_origin_map = p_arm,
        .contradicted = true,
        .p_origin_token = p_token
    };
    if (flow_alternatives_add(p_arm_values, &a) != 0)
    {
        error = ENOMEM;
    }
    return error;
}

/*
    Narrow the variable operand `p_expr` for `var OP c` (relational, == or !=),
    writing refined alternatives into p_true/p_false. Per-alternative REF
    pattern: for every REF alternative of the operand, narrow the object it
    references. c is each of p_constants, the values the other operand has
    on its paths: on the true branch of `var == c` it holds for one of them.
*/
static void flow_narrow_operand(struct flow_ctx* ctx,
                                const struct expression* p_expr,
                                const struct flow_constant_set* p_constants,
                                enum expression_type op,
                                struct flow_branch* p_true,
                                struct flow_branch* p_false,
                                const struct token* _Opt p_token)
{
    const struct flow_key_alternatives* entry = flow_branch_search_up(ctx->p_current_flow_branch, &p_expr->object);
    if (entry == NULL)
    {
        return;
    }

    for (int i = 0; i < entry->alternatives.size; i++)
    {
        const struct flow_alternative* alt = entry->alternatives.data[i]; //lint 33
        if (alt->value_kind != FLOW_VALUE_KIND_REF || alt->value.p == NULL)
        {
            continue;
        }

        const struct object* obj = alt->value.p;
        const struct flow_key_alternatives* obj_entry =
            flow_branch_search_up(ctx->p_current_flow_branch, obj);
        if (obj_entry == NULL)
        {
            continue;
        }

        /*
            A REF reached on a same-object side (or its other side), or on an
            arm that is already closed (p->m when p has one value per arm),
            tests only the values of that side or arm. A value of the object on
            the other one (on the side q == p, q->m is p's member, not this
            one) is kept as it is.
        */
        const bool ref_on_side = flow_map_has_same_object_fact(alt->p_origin_map) ||
            !flow_branch_is_ancestor_or_self(alt->p_origin_map, ctx->p_current_flow_branch);
        const bool is_equality = op == EXPR_EQUALITY_EQUAL || op == EXPR_EQUALITY_NOT_EQUAL;
        struct flow_alternatives other_side = { 0 };
        struct flow_alternatives true_alts = { 0 }, false_alts = { 0 };
        for (int k = 0; k < obj_entry->alternatives.size; k++)
        {
            const struct flow_alternative* p_value = obj_entry->alternatives.data[k]; //lint 33
            /* a value merged at a join keeps its side as the narrowed-from map */
            if (ref_on_side && !flow_ref_sees_value(alt, p_value))
            {
                if (flow_alternatives_push(&other_side, p_value) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                continue;
            }
            for (int c_index = 0; c_index < p_constants->count; c_index++)
            {
                const long long c = p_constants->values[c_index];
                if (is_equality)
                {
                    if (narrow_value_by_constant(p_value, c, op == EXPR_EQUALITY_EQUAL,
                                                 &true_alts, &false_alts, p_true, p_token, false /* TODO type_is_pointer(&obj->type): failing/parameter-alias-ended-member-after-call.c */,
                                                 p_constants->is_pointer) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                else
                {
                    if (narrow_value_by_relational(p_value, c, op,
                                                   &true_alts, &false_alts, p_true, p_token) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }
        }
        /*
            Tag each branch's alternatives with ITS OWN map so join
            correlation can tell them apart (true values belong to p_true,
            false values to p_false -- not both to p_true).
        */
        for (int k = 0; k < true_alts.size; k++)
        {
            true_alts.data[k]->p_origin_map = p_true; //lint 33
        }
        for (int k = 0; k < false_alts.size; k++)
        {
            false_alts.data[k]->p_origin_map = p_false; //lint 33
        }
        if (true_alts.size > 0 || false_alts.size > 0)
        {
            for (int k = 0; k < other_side.size; k++)
            {
                if (flow_alternatives_push(&true_alts, other_side.data[k]) != 0)  //lint 33
                {
                    flow_stop_out_of_memory(ctx);
                }
                if (flow_alternatives_push(&false_alts, other_side.data[k]) != 0)  //lint 33
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
        }
        flow_alternatives_clear(&other_side);

        /*
            No value of this object takes one arm: an empty list would fall through
            to the ancestor's values, the ones the condition just excluded. As in
            flow_narrow_map_into, a contradicted value keeps the entry from being empty.
        */
        if (true_alts.size == 0 && false_alts.size > 0)
        {
            if (flow_add_contradicted_fact(&true_alts, obj, p_constants->values[0], op, true, p_true, p_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else if (false_alts.size == 0 && true_alts.size > 0)
        {
            if (flow_add_contradicted_fact(&false_alts, obj, p_constants->values[0], op, false, p_false, p_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }

        if (true_alts.size > 0)
        {
            struct flow_key_alternatives* e = flow_ctx_find_add(ctx, p_true, obj);
            if (e != NULL)
            {
                flow_alternatives_clear(&e->alternatives);
                e->alternatives = true_alts;
            }
            else
            {
                /* nowhere to move them: release rather than leak */
                flow_alternatives_clear(&true_alts);
            }
        }
        else
        {
            /*
                the narrowing helper may have reserved capacity without adding
                any alternative; that buffer is ours to release.
            */
            flow_alternatives_clear(&true_alts);
        }

        if (false_alts.size > 0)
        {
            struct flow_key_alternatives* e = flow_ctx_find_add(ctx, p_false, obj);
            if (e != NULL)
            {
                flow_alternatives_clear(&e->alternatives);
                e->alternatives = false_alts;
            }
            else
            {
                /* nowhere to move them: release rather than leak */
                flow_alternatives_clear(&false_alts);
            }
        }
        else
        {
            /*
                the narrowing helper may have reserved capacity without adding
                any alternative; that buffer is ours to release.
            */
            flow_alternatives_clear(&false_alts);
        }
    }
}

/*
    Decide `alt <op> c` for ONE alternative: 1 (holds), 0 (does not hold),
    -1 (undecidable). Split out of the loop below so a single alternative can
    be evaluated directly, without wrapping it in a one-element list.
*/
static int flow_evaluate_alternative_against_constant(const struct flow_alternative* alt,
                                                      long long c,
                                                      bool is_equal)
{
    bool result = false, known = false;

    if (alt->value_kind == FLOW_VALUE_KIND_PTR)
    {
        if (c == 0)
        {
            if (alt->value_relation == FLOW_RELATION_EQUAL)
            {
                result = is_equal ? (alt->value.p == NULL) : (alt->value.p != NULL);
                known = true;
            }
            else if (alt->value_relation == FLOW_RELATION_NOT_EQUAL)
            {
                /*
                    A NOT_EQUAL pointer alternative is non-null (whether it
                    records `!= null` directly or a concrete non-null target,
                    e.g. the result of array-decay pointer arithmetic) --
                    consistent with flow_alternative_can_be_zero.
                */
                result = is_equal ? false : true;
                known = true;
            }
        }
    }
    else if (alt->value_kind == FLOW_VALUE_KIND_SIGNED || alt->value_kind == FLOW_VALUE_KIND_UNSIGNED)
    {
        long long val = (alt->value_kind == FLOW_VALUE_KIND_SIGNED) ? alt->value.i : (long long)alt->value.u;
        if (alt->value_relation == FLOW_RELATION_EQUAL)
        {
            result = is_equal ? (val == c) : (val != c);
            known = true;
        }
        else if (alt->value_relation == FLOW_RELATION_NOT_EQUAL && val == c)
        {
            result = is_equal ? false : true;
            known = true;
        }
    }
    
    if (!known) return -1;

    return result ? 1 : 0;
}

/*
    Which side of the branch pair branch_id the chain from `chain` to the root is
    on, through a map's own kind or its implied facts. FLOW_BRANCH_ROOT when the
    chain says nothing about that pair.
*/
/*
    The sides of `L && R` (and `L || R`) are made from several branches: the
    merged side has no id of its own. A new pair, kept as an implied fact on
    each side, says no path takes both.
*/
static void flow_tag_exclusive_sides(struct flow_ctx* ctx, struct flow_branch* _Opt p_true, struct flow_branch* _Opt p_false)
{
    const int capacity = (int)(sizeof p_true->implied_facts.data / sizeof p_true->implied_facts.data[0]);
    if (p_true == NULL || p_false == NULL || p_true == p_false ||
        p_true->is_unreachable || p_false->is_unreachable ||
        p_true->implied_facts.count >= capacity || p_false->implied_facts.count >= capacity)
    {
        return;
    }
    const int id = ++ctx->next_branch_id;
    p_true->implied_facts.data[p_true->implied_facts.count].branch_id = id;
    p_true->implied_facts.data[p_true->implied_facts.count].kind = FLOW_BRANCH_TRUE_BRANCH;
    p_true->implied_facts.count++;
    p_false->implied_facts.data[p_false->implied_facts.count].branch_id = id;
    p_false->implied_facts.data[p_false->implied_facts.count].kind = FLOW_BRANCH_FALSE_BRANCH;
    p_false->implied_facts.count++;
}

static enum flow_branch_kind flow_chain_side_of(const struct flow_branch* _Opt chain, int branch_id)
{
    enum flow_branch_kind side = FLOW_BRANCH_ROOT;
    for (const struct flow_branch* m = chain; m != NULL && side == FLOW_BRANCH_ROOT; m = m->p_parent_map)
    {
        if (m->branch_id == branch_id)
        {
            side = m->kind;
        }
        for (int fact_index = 0; fact_index < m->implied_facts.count && side == FLOW_BRANCH_ROOT; fact_index++)
        {
            if (m->implied_facts.data[fact_index].branch_id == branch_id)
            {
                side = m->implied_facts.data[fact_index].kind;
            }
        }
    }
    return side;
}

static bool flow_origins_compatible(const struct flow_branch* _Opt o1, const struct flow_branch* _Opt o2)
{
    bool compatible = true;
    if (o1 != NULL && o2 != NULL && o1 != o2)
    {
        for (const struct flow_branch* a = o1; a != NULL && compatible; a = a->p_parent_map)
        {
            /* index -1 is the map's own side, the others its implied facts */
            for (int fact_index = -1; fact_index < a->implied_facts.count && compatible; fact_index++)
            {
                const int branch_id = fact_index < 0 ? a->branch_id : a->implied_facts.data[fact_index].branch_id;
                const enum flow_branch_kind kind = fact_index < 0 ? a->kind : a->implied_facts.data[fact_index].kind;
                if (branch_id != 0)
                {
                    const enum flow_branch_kind other_side = flow_chain_side_of(o2, branch_id);
                    if (other_side != FLOW_BRANCH_ROOT && other_side != kind)
                    {
                        compatible = false;
                    }
                }
            }
        }
    }
    return compatible;
}

/* a value read through a REF is seen only when it is on the path of that REF */
static bool flow_ref_sees_value(const struct flow_alternative* p_ref, const struct flow_alternative* p_value)
{
    return flow_origins_compatible(p_value->p_origin_map, p_ref->p_origin_map) &&
        flow_origins_compatible(p_value->p_narrowed_from, p_ref->p_origin_map);
}

/* a value exists only on paths through its origin and its narrowed-from map */
static bool flow_value_on_path(const struct flow_alternative* p_value, const struct flow_branch* _Opt p_path)
{
    return flow_origins_compatible(p_value->p_origin_map, p_path) &&
        flow_origins_compatible(p_value->p_narrowed_from, p_path);
}

static int flow_alternative_truth(struct flow_branch* _Opt map,
                                  const struct flow_alternative* alt,
                                  int depth)
{
    if (alt->value_kind == FLOW_VALUE_KIND_REF)
    {
        if (alt->value.p == NULL)
        {
            return -1;
        }
        return flow_object_truth(map, alt->value.p, alt, depth + 1);
    }

    if (alt->imaginary != FLOW_IMAGINARY_NONE ||
            alt->value_relation == FLOW_RELATION_UNINITIALIZED)
    {
        /*
            moved/ended/absent/uninitialized objects have their own
            diagnostics; reading one as a truth value would just pile a
            second, less useful answer on top of them.
        */
        return -1;
    }

    if (flow_alternative_is_true(alt))
    {
        return 1;
    }

    if (flow_alternative_is_false(alt))
    {
        return 0;
    }

    return -1;
}

static int flow_object_truth(struct flow_branch* _Opt map, const struct object* p_object, const struct flow_alternative* _Opt p_ref, int depth)
{
    if (depth > 10)
    {
        /* REF chains are acyclic in practice; the cap is a safety net. */
        return -1;
    }

    const struct flow_key_alternatives* p_entry = flow_branch_search_up(map, p_object);

    if (p_entry == NULL || p_entry->alternatives.size == 0)
    {
        return -1;
    }

    int result = -1;

    for (int i = 0; i < p_entry->alternatives.size; i++)
    {
        /*
            NOTE: deliberately no flow_alternative_is_dead() skip here. The
            seed loops and the loop widening do skip dead-origin alternatives,
            but this predicate must not: a branch the FIRST pass folded away can
            still contribute a real value later. find_next_subobject_old's

                for (;;) { if (it == NULL) break; ... it = it->parent; }
                if (it != NULL)                      <- reported always true

            reaches the trailing test with `it` null through exactly such a
            branch, and skipping it left only the non-null alternatives.
            See flow3/loop-break-from-folded-branch.c.
        */
        const struct flow_alternative* p_value = p_entry->alternatives.data[i]; //lint 33
        if (p_ref != NULL && !flow_ref_sees_value(p_ref, p_value))
        {
            continue;
        }
        const int this_alternative = flow_alternative_truth(map, p_value, depth);

        if (this_alternative == -1)
        {
            return -1;
        }

        if (result == -1)
        {
            result = this_alternative;
        }
        else if (result != this_alternative)
        {
            return -1;
        }
    }

    return result;
}

/*
    After a condition narrowed its arm, record the earlier branch sides that
    every kept value comes from. In `if (c > 2) p = &i; if (c > 2) *p;` the
    second true arm is on the first true side. A write in between ends the
    correlation. A side is implied only when the object had a value from the
    other side before and the condition dropped all of them.
*/
static void flow_branch_derive_implied_facts(struct flow_branch* p_arm, struct flow_branch* p_before)
{
    struct flow_branch_entries it = flow_branch_entries_begin(p_arm, p_before);
    for (const struct flow_key_alternatives* p_entry; (p_entry = flow_branch_entries_next(&it)) != NULL;)
    {
        /* a contradicted value exists on no path (see flow_alternative) */
        int first_index = 0;
        while (first_index < p_entry->alternatives.size &&
               p_entry->alternatives.data[first_index]->contradicted) //lint 33
        {
            first_index++;
        }

        /*
            A value exists only on paths through its origin (and its narrowed-from
            map). Index 0 walks the origin chain, index 1 the narrowed-from chain.
        */
        for (int chain_index = 0; first_index < p_entry->alternatives.size && chain_index < 2; chain_index++)
        {
            const struct flow_alternative* p_first = p_entry->alternatives.data[first_index]; //lint 33
            const struct flow_branch* p_chain = chain_index == 0 ? p_first->p_origin_map : p_first->p_narrowed_from;
            for (const struct flow_branch* p_origin = p_chain; p_origin != NULL; p_origin = p_origin->p_parent_map)
            {
                /* index -1 is the map's own side, the others its implied facts */
                for (int fact_index = -1; fact_index < p_origin->implied_facts.count; fact_index++)
                {
                    const int branch_id = fact_index < 0 ? p_origin->branch_id : p_origin->implied_facts.data[fact_index].branch_id;
                    const enum flow_branch_kind kind = fact_index < 0 ? p_origin->kind : p_origin->implied_facts.data[fact_index].kind;

                    bool every_value_from_side = branch_id != 0;
                    for (int alternative_index = 0; every_value_from_side && alternative_index < p_entry->alternatives.size; alternative_index++)
                    {
                        const struct flow_alternative* p_alternative = p_entry->alternatives.data[alternative_index]; //lint 33
                        if (p_alternative->contradicted)
                        {
                            continue;
                        }
                        enum flow_branch_kind side = flow_chain_side_of(p_alternative->p_origin_map, branch_id);
                        if (side == FLOW_BRANCH_ROOT)
                        {
                            side = flow_chain_side_of(p_alternative->p_narrowed_from, branch_id);
                        }
                        if (side != kind)
                        {
                            every_value_from_side = false;
                        }
                    }

                    /* the condition must have dropped values from the other side */
                    bool other_side_dropped = false;
                    const struct flow_key_alternatives* p_before_entry =
                        every_value_from_side ? flow_branch_search_up(p_before, p_entry->p_obj_key) : NULL;
                    for (int before_index = 0; p_before_entry != NULL && !other_side_dropped && before_index < p_before_entry->alternatives.size; before_index++)
                    {
                        const struct flow_alternative* p_before_alternative = p_before_entry->alternatives.data[before_index]; //lint 33
                        if (p_before_alternative->contradicted)
                        {
                            continue;
                        }
                        enum flow_branch_kind side = flow_chain_side_of(p_before_alternative->p_origin_map, branch_id);
                        if (side == FLOW_BRANCH_ROOT)
                        {
                            side = flow_chain_side_of(p_before_alternative->p_narrowed_from, branch_id);
                        }
                        if (side != FLOW_BRANCH_ROOT && side != kind)
                        {
                            other_side_dropped = true;
                        }
                    }

                    if (every_value_from_side &&
                            other_side_dropped &&
                            flow_chain_side_of(p_arm, branch_id) == FLOW_BRANCH_ROOT &&
                            p_arm->implied_facts.count < (int)(sizeof p_arm->implied_facts.data / sizeof p_arm->implied_facts.data[0]))
                    {
                        p_arm->implied_facts.data[p_arm->implied_facts.count].branch_id = branch_id;
                        p_arm->implied_facts.data[p_arm->implied_facts.count].kind = kind;
                        p_arm->implied_facts.count++;
                    }
                }
            }
        }
    }
}

/*
    Write through a pointer with several targets (`p = c ? &a : &b; *p = 10;`):
    each target is written in its own arm, made from the origin of the value
    that gave that target. NULL when that origin cannot happen here.
*/
static struct flow_branch* flow_branch_new_pointer_target_arm(struct flow_ctx* ctx, struct flow_branch* p_before, const struct flow_branch* _Opt p_target_origin, const struct flow_branch* _Opt p_target_narrowed_from)
{
    /* an entry side never closes in a join: it takes the write itself */
    if (p_target_origin != NULL && p_target_narrowed_from == NULL && p_target_origin->p_parent_map == p_before && flow_branch_kind_is_entry_side(p_target_origin->kind))
    {
        return (struct flow_branch*)p_target_origin;
    }

    struct flow_branch* p_arm = NULL;
    if (flow_origins_compatible(p_target_origin, p_before) &&
        flow_origins_compatible(p_target_narrowed_from, p_before))
    {
        p_arm = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_POINTER_TARGET);
    }

    /* the target is the pointer's on the paths through its origin (index 0) and its narrowed-from map (index 1) */
    for (int chain_index = 0; chain_index < 2; chain_index++)
    for (const struct flow_branch* p_origin = chain_index == 0 ? p_target_origin : p_target_narrowed_from; p_arm != NULL && p_origin != NULL; p_origin = p_origin->p_parent_map)
    {
        /* index -1 is the map's own side, the others its implied facts */
        for (int fact_index = -1; fact_index < p_origin->implied_facts.count; fact_index++)
        {
            const int branch_id = fact_index < 0 ? p_origin->branch_id : p_origin->implied_facts.data[fact_index].branch_id;
            const enum flow_branch_kind kind = fact_index < 0 ? p_origin->kind : p_origin->implied_facts.data[fact_index].kind;
            if (branch_id != 0 &&
                    flow_chain_side_of(p_arm, branch_id) == FLOW_BRANCH_ROOT &&
                    p_arm->implied_facts.count < (int)(sizeof p_arm->implied_facts.data / sizeof p_arm->implied_facts.data[0]))
            {
                p_arm->implied_facts.data[p_arm->implied_facts.count].branch_id = branch_id;
                p_arm->implied_facts.data[p_arm->implied_facts.count].kind = kind;
                p_arm->implied_facts.count++;
            }
        }
    }
    return p_arm;
}

/*
    Split a write into target arms only when every two targets come from
    opposite sides of a branch; otherwise (loop-carried pointer) overwrite
    each target.
*/
static bool flow_target_origins_exclusive(const struct flow_branch* const target_origins[], const struct flow_branch* const* _Opt target_narrowed_from, const struct object* const* _Opt target_objects, int target_count)
{
    bool exclusive = true;
    for (int i = 0; i < target_count && exclusive; i++)
    {
        for (int j = i + 1; j < target_count && exclusive; j++)
        {
            /* the same object on two paths is one target: the write goes to it on both, they need not be exclusive */
            if (target_objects != NULL && target_objects[i] == target_objects[j])
            {
                continue;
            }

            /* a value exists on the paths through its origin and through its narrowed-from map */
            const struct flow_branch* p_narrowed_i = target_narrowed_from != NULL ? target_narrowed_from[i] : NULL;
            const struct flow_branch* p_narrowed_j = target_narrowed_from != NULL ? target_narrowed_from[j] : NULL;
            if (flow_origins_compatible(target_origins[i], target_origins[j]) &&
                flow_origins_compatible(target_origins[i], p_narrowed_j) &&
                flow_origins_compatible(p_narrowed_i, target_origins[j]) &&
                flow_origins_compatible(p_narrowed_i, p_narrowed_j))
            {
                exclusive = false;
            }
        }
    }
    return exclusive;
}

static void flow_branch_tag_pointer_target_arm(const struct flow_branch* p_arm)
{
    struct flow_branch_entries it = flow_branch_entries_begin(p_arm, p_arm->p_parent_map);
    for (const struct flow_key_alternatives* p_entry; (p_entry = flow_branch_entries_next(&it)) != NULL;)
    {
        for (int alternative_index = 0; alternative_index < p_entry->alternatives.size; alternative_index++)
        {
            /* the iterator hands out const entries, but narrowing records its origin on the alternative */
            struct flow_alternative* p_alternative = (struct flow_alternative*)p_entry->alternatives.data[alternative_index];
            bool origin_on_chain = p_alternative->p_origin_map == NULL;
            for (const struct flow_branch* m = p_arm; m != NULL && !origin_on_chain; m = m->p_parent_map)
            {
                if (m == p_alternative->p_origin_map)
                {
                    origin_on_chain = true;
                }
            }

            if (origin_on_chain)
            {
                p_alternative->p_origin_map = p_arm;
            }
            else if (p_alternative->p_narrowed_from == NULL || !flow_branch_is_under_same_object(p_alternative->p_narrowed_from))
            {
                /* a same-object side wins over a merged arm: the slot holds one map */
                p_alternative->p_narrowed_from = p_arm;
            }
        }
    }
}

static const struct flow_branch* flow_origin_more_specific(const struct flow_branch* _Opt o1,
                                                             const struct flow_branch* _Opt o2)
{
    if (o1 == NULL) return o2;
    if (o2 == NULL) return o1;
    if (o1 == o2) return o1;
    if (flow_branch_is_ancestor_or_self(o1, o2)) return o2; /* o1 is ancestor -> o2 deeper */
    return o1; /* o2 is ancestor -> o1 deeper */
}

static bool flow_alt_concrete_int(const struct flow_alternative* alt, long long* out)
{

    if (alt->value_relation != FLOW_RELATION_EQUAL) return false;
    switch (alt->value_kind)
    {
        case FLOW_VALUE_KIND_SIGNED:
            *out = alt->value.i;
            return true;
        case FLOW_VALUE_KIND_UNSIGNED:
            *out = (long long)alt->value.u;
            return true;
        case FLOW_VALUE_KIND_PTR:
            *out = (long long)(uintptr_t)alt->value.p;
            return true;
        default:
            break;
    }
    return false;
}

static int flow_pair_equality(const struct flow_alternative* lval,
                              const struct flow_alternative* rval,
                              bool is_equal)
{
    long long lc = 0, rc = 0;
    bool lk = flow_alt_concrete_int(lval, &lc);
    bool rk = flow_alt_concrete_int(rval, &rc);

    /*
        Two non-null pointers to DIFFERENT objects may still alias: not
        decidable. Only NULL vs non-null and same-object are. REF values keep
        the exact comparison below.
    */
    if (lval->value_relation == FLOW_RELATION_EQUAL && lval->value_kind == FLOW_VALUE_KIND_PTR && lval->value.p != NULL &&
            rval->value_relation == FLOW_RELATION_EQUAL && rval->value_kind == FLOW_VALUE_KIND_PTR && rval->value.p != NULL &&
            lval->value.p != rval->value.p)
    {
        return -1; /* different non-null pointers: may or may not alias */
    }

    if (lk && rk)
    {
        bool eq = (lc == rc);
        return (is_equal ? eq : !eq) ? 1 : 0;
    }
    if (rk)
    {
        return flow_evaluate_alternative_against_constant(lval, rc, is_equal);
    }
    if (lk)
    {
        return flow_evaluate_alternative_against_constant(rval, lc, is_equal);
    }
    return -1;
}

/*
    Warning 30 for one value of an operand (comparison or arithmetic), recorded
    in the caller's findings scope: every uninitialized value is counted, and the
    operand is reported once.
*/
static void flow_record_uninitialized_operand_value(struct flow_ctx* ctx,
                                                    const struct expression* p_operand,
                                                    const struct flow_alternative* val,
                                                    const struct marker* p_marker)
{
    if (ctx->expression_is_not_evaluated ||
        val->imaginary == FLOW_IMAGINARY_ENDED ||
        val->value_relation != FLOW_RELATION_UNINITIALIZED ||
        type_is_uninit(&p_operand->object.type) ||
        /*
            set on a branch this path did not take (`if (c) { delete(p->x); p = 0; }
            if (p) p->x ...`): the same check the null dereference applies
        */
        !flow_value_on_path(val, ctx->p_current_flow_branch))
    {
        return;
    }

    struct osstream name_ss = { 0 };
    flow_expression_to_string(p_operand, &name_ss);
    struct osstream ss = { 0 };
    ss_fprintf(&ss, "using a possibly uninitialized object '%s'", name_ss.c_str ? name_ss.c_str : "");
    flow_finding_record(ctx, &p_operand->object, W_FLOW_UNINITIALIZED, p_marker,
                        val, val->p_origin_map, ss.c_str ? ss.c_str : "");
    ss_close(&ss);
    ss_close(&name_ss);
}

/*
    With p_ref, p_obj_key is read through that REF: a value on another path of
    the REF is kept as it is, and the caller marks p_dest unreachable from the
    returned "some value takes this arm" of every target.
*/
static bool flow_narrow_map_into(struct flow_ctx* ctx, const struct expression* _Opt p_read, struct flow_branch* p_dest, struct flow_branch* _Opt p_before, const struct object* p_obj_key, bool true_branch, const struct token* _Opt p_token, const struct flow_alternative* _Opt p_ref)
{
    struct flow_key_alternatives* p_existing = flow_branch_search_up(p_before, p_obj_key);
    if (p_existing == NULL || p_existing->alternatives.size == 0)
    {
        /*
            No known value here (untracked or empty entry): narrow like ANY --
            true arm nonzero, false arm exactly 0. Only the tested object's own
            fact; no ancestor alternatives are pulled in.
        */
        struct flow_key_alternatives* p_dest_entry0 = flow_ctx_find_add(ctx, p_dest, p_obj_key);
        if (p_dest_entry0 != NULL)
        {
            flow_alternatives_clear(&p_dest_entry0->alternatives);
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_SIGNED,
                .value = {.i = 0},
                .value_relation = true_branch ? FLOW_RELATION_NOT_EQUAL : FLOW_RELATION_EQUAL,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = p_dest,
                .p_origin_token = NULL
            };
            if (flow_alternatives_add(&p_dest_entry0->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        return true;
    }

    /*
        Only p_obj_key is narrowed. Shared origin ancestry is not a correlation
        between variables, so `if (a) b = 1; if (a) static_debug(b);` does not
        narrow b. Other objects get per-branch values from
        flow_branch_merge_arms's origin re-tagging.
    */

    /* Write the narrowed variable itself into p_dest. */
    struct flow_key_alternatives* p_dest_entry = flow_ctx_find_add(ctx, p_dest, p_obj_key);
    if (p_dest_entry == NULL) return true;

    flow_alternatives_clear(&p_dest_entry->alternatives);

    /* p_read: the tested expression is a condition, so its value is read */
    const struct marker read_marker = p_read != NULL ? expression_to_marker(p_read) : (struct marker) { 0 };
    if (p_read != NULL)
        flow_findings_begin(ctx);

    /* an alternative that can take this arm; none: no path takes it */
    bool any_path = false;
    /* a value the REF sees: with none, nothing is known on the path of the REF and the arm is not excluded */
    bool seen_by_ref = false;

    for (int k = 0; k < p_existing->alternatives.size; k++)
    {
        struct flow_alternative* alt = p_existing->alternatives.data[k]; //lint 33

        if (p_ref != NULL && !flow_ref_sees_value(p_ref, alt))
        {
            if (flow_alternatives_add(&p_dest_entry->alternatives, alt) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            continue;
        }

        seen_by_ref = true;

        const bool excludes_arm = true_branch ?
            (alt->value_relation == FLOW_RELATION_EQUAL && flow_value_is_false(alt)) :
            (alt->value_relation == FLOW_RELATION_EQUAL && flow_value_is_true(alt)) ||
            (alt->value_relation == FLOW_RELATION_NOT_EQUAL && flow_value_is_false(alt));
        if ((!excludes_arm || alt->imaginary != FLOW_IMAGINARY_NONE) && !alt->contradicted)
            any_path = true;

        if (alt->value_relation == FLOW_RELATION_ANY)
        {
            if (true_branch)
            {
                /* a pointer tested non-null is a pointer "!= null": `->` can make its pointee */
                const bool is_pointer = type_is_pointer(&p_obj_key->type);
                struct flow_alternative a =
                {
                    .value_kind = is_pointer ? FLOW_VALUE_KIND_PTR : FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = 0},
                    .value_relation = FLOW_RELATION_NOT_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            else
            {
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = 0},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            continue;
        }

        if (alt->value_relation == FLOW_RELATION_NOT_EQUAL && flow_value_is_false(alt))
        {
            if (true_branch)
            {
                /*
                    Keeps the value kind: a pointer "!= null" stays a pointer, so a
                    pointee can still be made for it on demand at `->`.
                */
                struct flow_alternative a =
                {
                    .value_kind = alt->value_kind,
                    .value = alt->value,
                    .value_relation = FLOW_RELATION_NOT_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            else
            {
                /* "!= 0" in the false arm: no path gets here with it */
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = 0},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .contradicted = true,
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            continue;
        }

        bool keep = false;
        if (alt->value_relation == FLOW_RELATION_EQUAL)
        {
            if (flow_value_is_false(alt) && !true_branch)
            {
                keep = true;
            }
            if (flow_value_is_true(alt) && true_branch)
            {
                keep = true;
            }
            if (flow_value_is_true(alt) && !true_branch)
            {
                /*
                    "== X" (X != 0) on the false arm of a test on the object: the object
                    is 0 here. Record 0; an empty entry would fall through to the ancestor's
                    "== X".
                */
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = 0},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .contradicted = true,
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                continue;
            }
        }
        else if (alt->value_relation == FLOW_RELATION_UNINITIALIZED)
        {
            keep = false;
            if (p_read != NULL)
                flow_record_uninitialized_operand_value(ctx, p_read, alt, &read_marker);
        }
        else if (alt->value_relation == FLOW_RELATION_NOT_EQUAL)
        {
            /*
                alt->value is a nonzero X ("!= 0" was handled above). True arm: keep
                "!= X". False arm: the value is exactly 0, recorded as 0 so
                flow_alternative_is_zero sees it.
            */
            if (true_branch)
            {
                struct flow_alternative a =
                {
                    .value_kind = alt->value_kind,
                    .value = alt->value,
                    .value_relation = FLOW_RELATION_NOT_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            else
            {
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = 0},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = alt->imaginary,
                    .p_origin_map = p_dest,
                    .p_narrowed_from = flow_alternative_narrowed_provenance(alt, p_dest),
                    .p_origin_token = p_token
                };
                if (flow_alternatives_add(&p_dest_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            continue;
        }
        else
        {
            if (true_branch)
            {
                keep = true;
            }
        }

        if (keep)
        {
            if (flow_alternatives_add(&p_dest_entry->alternatives, alt) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }

    if (p_read != NULL)
        flow_findings_end(ctx);

    if (!any_path && p_ref == NULL)
    {
        p_dest->is_unreachable = true;
    }

    if (p_dest_entry->alternatives.size == 0)
    {
        for (int k = 0; k < p_existing->alternatives.size; k++)
        {
            if (p_existing->alternatives.data[k]->value_relation == FLOW_RELATION_UNINITIALIZED) //lint 33
            {
                if (flow_alternatives_add(&p_dest_entry->alternatives, p_existing->alternatives.data[k]) != 0)  //lint 33
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
        }
    }
    return any_path || (p_ref != NULL && !seen_by_ref);
}

static struct flow_branch* flow_narrow_map_branch(struct flow_ctx* ctx, const struct expression* _Opt p_read, struct flow_branch_arena* arena, struct flow_branch* _Opt p_before,
                                                    const struct object* p_obj_key, bool true_branch, const struct expression* _Opt p_expr, const struct token* _Opt p_token)
{
    struct flow_branch* p_dest = flow_branch_arena_new_branch(arena, p_before, true_branch, p_expr);
    if (p_dest == NULL)
    {
        flow_stop_out_of_memory(ctx);
        return NULL;
    }

    flow_narrow_map_into(ctx, p_read, p_dest, p_before, p_obj_key, true_branch, p_token, NULL);
    return p_dest;
}

static int flow_interval_relational(long long llo, long long lhi,
                                    long long rlo, long long rhi,
                                    enum expression_type op)
{
    long long worst_l = 0, worst_r = 0, best_l = 0, best_r = 0;
    switch (op)
    {
        case EXPR_RELATIONAL_BIGGER_THAN:
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            /* increasing in l, decreasing in r */
            worst_l = llo;
            worst_r = rhi;
            best_l = lhi;
            best_r = rlo;
        break;
        case EXPR_RELATIONAL_LESS_THAN:
        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            /* decreasing in l, increasing in r */
            worst_l = lhi;
            worst_r = rlo;
            best_l = llo;
            best_r = rhi;
        break;
        default:
            return -1;
    }
    if (flow_scalar_relation_holds(worst_l, op, worst_r)) return 1;
    if (!flow_scalar_relation_holds(best_l, op, best_r)) return 0;
    return -1;
}

/* the comparison of object.c: the operands are converted to the common type first */
static struct object flow_compare_objects(const struct platform* target,
                                          enum expression_type op,
                                          const struct object* a,
                                          const struct object* b)
{
    char message[200] = { 0 };
    switch (op)
    {
        case EXPR_EQUALITY_EQUAL:
            return object_equal(target, a, b, message);
        case EXPR_EQUALITY_NOT_EQUAL:
            return object_not_equal(target, a, b, message);
        case EXPR_RELATIONAL_BIGGER_THAN:
            return object_greater_than(target, a, b, message);
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            return object_greater_than_or_equal(target, a, b, message);
        case EXPR_RELATIONAL_LESS_THAN:
            return object_smaller_than(target, a, b, message);
        default:
            return object_smaller_than_or_equal(target, a, b, message);
    }
}

static int flow_pair_boolean(const struct flow_ctx* ctx,
                             const struct flow_alternative* lval,
                             const struct flow_alternative* rval,
                             enum expression_type op,
                             const struct object* p_left_object,
                             const struct object* p_right_object)
{
    /* two known integers: the comparison of the language, not of two long long */
    {
        const struct platform* const target = &ctx->ctx->options.platform;
        struct object left = flow_integer_alternative_to_object(target, lval, p_left_object);
        struct object right = flow_integer_alternative_to_object(target, rval, p_right_object);
        int known = -1;
        if (left.state == CONSTANT_VALUE_STATE_CONSTANT && right.state == CONSTANT_VALUE_STATE_CONSTANT)
        {
            struct object result = flow_compare_objects(target, op, &left, &right);
            known = object_is_zero(&result) ? 0 : 1;
            object_destroy(&result);
        }
        object_destroy(&left);
        object_destroy(&right);
        if (known != -1)
            return known;
    }

    switch (op)
    {
        case EXPR_EQUALITY_EQUAL:
            return flow_pair_equality(lval, rval, true);
        case EXPR_EQUALITY_NOT_EQUAL:
            return flow_pair_equality(lval, rval, false);
        case EXPR_RELATIONAL_BIGGER_THAN:
        case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
        case EXPR_RELATIONAL_LESS_THAN:
        case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
        {
            long long llo = 0, lhi = 0, rlo = 0, rhi = 0;
            if (!flow_alt_to_interval(lval, &llo, &lhi) ||
            !flow_alt_to_interval(rval, &rlo, &rhi))
                return -1;
            return flow_interval_relational(llo, lhi, rlo, rhi, op);
        }
        default:
            return -1;
    }
}


/*
    The comparison's result on each path: one 0/1 alternative per compatible
    pair of operand values. False (out left empty) when some pair is undecidable.
    The same walk reports an uninitialized operand (warning 30) once, and
    records the constants each operand has (flow_narrow_operand uses them).
*/
static bool flow_comparison_result_alts(struct flow_ctx* ctx,
                                        const struct expression* p_expression,
                                        struct flow_alternatives* out,
                                        struct flow_constant_set* p_left_constants,
                                        struct flow_constant_set* p_right_constants)
{
    assert(p_expression->left != NULL);
    assert(p_expression->right != NULL);

    if (ctx->p_current_flow_branch == NULL)
    {
        return false;
    }

    const struct expression* const p_left = p_expression->left;
    const struct expression* const p_right = p_expression->right;
    const enum expression_type op = p_expression->expression_type;
    const struct token* const p_token = p_expression->first_token;
    const struct marker marker = expression_to_marker(p_expression);

    const struct flow_key_alternatives* left_entry =
        flow_branch_search_up(ctx->p_current_flow_branch, &p_left->object);

    const struct flow_key_alternatives* right_entry =
        flow_branch_search_up(ctx->p_current_flow_branch, &p_right->object);

    if (left_entry == NULL || right_entry == NULL)
    {
        p_left_constants->not_constant = true;
        p_right_constants->not_constant = true;
        return false;
    }

    bool any = false;
    /*
        An undecidable pair makes the result unknown, but the walk goes on so
        every operand value is still checked for warning 30.
    */
    bool unknown = false;

    bool right_values_recorded = false;
    for (int li = 0; li < left_entry->alternatives.size; li++)
    {
        const struct flow_alternative* lalt = left_entry->alternatives.data[li]; //lint 33
        bool l_is_ref = (lalt->value_kind == FLOW_VALUE_KIND_REF && lalt->value.p != NULL);
        const struct flow_key_alternatives* left_resolved = left_entry;
        if (l_is_ref)
        {
            left_resolved = flow_branch_search_up(ctx->p_current_flow_branch, lalt->value.p);
        }
        /*
            A REF to an object with no values yet: the result is unknown, but
            the right operand is still walked for its constants and warning 30.
        */
        const bool l_unresolved = (left_resolved == NULL);
        if (l_unresolved)
        {
            unknown = true;
            p_left_constants->not_constant = true;
        }
        int l_count = (l_is_ref && left_resolved != NULL) ? left_resolved->alternatives.size : 1;

        for (int lvi = 0; lvi < l_count; lvi++)
        {
            const struct flow_alternative* lval = NULL;
            if (!l_unresolved)
            {
                lval = (l_is_ref && left_resolved != NULL) ? left_resolved->alternatives.data[lvi] : lalt; //lint 33
                if (l_is_ref && !flow_ref_sees_value(lalt, lval))
                {
                    continue;
                }
            }
            /*
                facts about the right operand alone are recorded once, with the
                first left value, or the count would repeat per left value
            */
            const bool first_left_value = !right_values_recorded;
            right_values_recorded = true;
            if (lval != NULL)
            {
                flow_record_uninitialized_operand_value(ctx, p_left, lval, &marker);
                flow_constant_set_record(p_left_constants, lval);
            }

            for (int ri = 0; ri < right_entry->alternatives.size; ri++)
            {
                const struct flow_alternative* ralt = right_entry->alternatives.data[ri]; //lint 33
                bool r_is_ref = (ralt->value_kind == FLOW_VALUE_KIND_REF && ralt->value.p != NULL);
                const struct flow_key_alternatives* right_resolved = right_entry;
                if (r_is_ref)
                {
                    right_resolved = flow_branch_search_up(ctx->p_current_flow_branch, ralt->value.p);
                    if (right_resolved == NULL)
                    {
                        /* as an unresolved left REF: unknown, the walk goes on */
                        unknown = true;
                        p_right_constants->not_constant = true;
                        continue;
                    }
                }
                int r_count = r_is_ref ? right_resolved->alternatives.size : 1;

                for (int rvi = 0; rvi < r_count; rvi++)
                {
                    const struct flow_alternative* rval = r_is_ref ? right_resolved->alternatives.data[rvi] : ralt; //lint 33
                    if (r_is_ref && !flow_ref_sees_value(ralt, rval))
                    {
                        continue;
                    }
                    if (first_left_value)
                    {
                        flow_record_uninitialized_operand_value(ctx, p_right, rval, &marker); //lint 35 assert line 5881
                        flow_constant_set_record(p_right_constants, rval);
                    }
                    if (unknown || lval == NULL)
                    {
                        continue;
                    }
                    if (!flow_origins_compatible(lval->p_origin_map, rval->p_origin_map))
                    {
                        continue;
                    }

                    int b = flow_pair_boolean(ctx, lval, rval, op, &p_left->object, &p_right->object);
                    if (b == -1)
                    {
                        unknown = true;
                        continue;
                    }

                    struct flow_alternative a =
                    {
                        .value_kind = FLOW_VALUE_KIND_SIGNED,
                        .value = {.i = b ? 1 : 0},
                        .value_relation = FLOW_RELATION_EQUAL,
                        .imaginary = FLOW_IMAGINARY_NONE,
                        .p_origin_map = flow_origin_more_specific(lval->p_origin_map, rval->p_origin_map),
                        .p_origin_token = p_token
                    };
                    if (flow_alternatives_add(out, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    any = true;
                }
            }
        }
    }

    if (unknown || !any)
    {
        flow_alternatives_clear(out);
        return false;
    }
    return true;
}

/*
    Seed the comparison's per-path result (or ANY) and fold it: 1 when it is
    true on every path, 0 when false on every path, -1 otherwise.
*/
static int flow_seed_comparison_result(struct flow_ctx* ctx,
                                       const struct expression* p_expression,
                                       struct flow_constant_set* p_left_constants,
                                       struct flow_constant_set* p_right_constants)
{
    assert(p_expression->left != NULL);
    assert(p_expression->right != NULL);

    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
    if (e == NULL)
    {
        return -1;
    }

    flow_alternatives_clear(&e->alternatives);

    int fold = -1;
    struct flow_alternatives per_path = { 0 };
    flow_findings_begin(ctx);
    const bool known = flow_comparison_result_alts(ctx, p_expression, &per_path, p_left_constants, p_right_constants);
    flow_findings_end(ctx);
    if (known)
    {
        bool all_true = true, all_false = true;
        for (int i = 0; i < per_path.size; i++)
        {
            if (per_path.data[i]->value.i) //lint 33
            {
                all_false = false;
            }
            else
            {
                all_true = false;
            }
        }
        fold = all_true ? 1 : all_false ? 0 : -1;
        e->alternatives = per_path; /* move */
    }
    else
    {
        /* Not moved into e: release whatever the helper managed to build. */
        flow_alternatives_clear(&per_path);

        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = ANY_VALUE},
            .value_relation = FLOW_RELATION_ANY,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = ctx->p_current_flow_branch,
            .p_origin_token = p_expression->first_token
        };
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }
    return fold;
}

static void flow_evaluate_binary_arithmetic(struct flow_ctx* ctx,
                                            const struct expression* p_left,
                                            const struct expression* p_right,
                                            const struct expression* p_result,
                                            char op,
                                            const struct token* _Opt p_value_token)
{
    if (ctx->p_current_flow_branch == NULL)
        return;

    const struct flow_key_alternatives* left_entry = flow_branch_search_up(ctx->p_current_flow_branch, &p_left->object);
    const struct flow_key_alternatives* right_entry = flow_branch_search_up(ctx->p_current_flow_branch, &p_right->object);

    if (!left_entry || !right_entry)
    {
        struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_result->object);
        if (e == NULL) return;

        flow_alternatives_clear(&e->alternatives);
        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_SIGNED,
            .value = {.i = ANY_VALUE},
            .value_relation = FLOW_RELATION_ANY,
            .imaginary = FLOW_IMAGINARY_NONE,
            .p_origin_map = ctx->p_current_flow_branch,
            .p_origin_token = p_value_token
        };
        if (flow_alternatives_add(&e->alternatives, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
        return;
    }

    struct flow_alternatives result_alts = { 0 };
    struct marker marker = expression_to_marker(p_result);

    flow_findings_begin(ctx);

    /* ---- Outer loop over left top‑level alternatives ---- */
    bool right_values_recorded = false;
    for (int li = 0; li < left_entry->alternatives.size; li++)
    {
        const struct flow_alternative* lalt = left_entry->alternatives.data[li];


        /* Resolve left REF if present; any other alternative is its own value */
        const bool l_is_ref = (lalt->value_kind == FLOW_VALUE_KIND_REF && lalt->value.p != NULL);
        const struct flow_key_alternatives* left_resolved = left_entry;
        if (l_is_ref)
        {
            left_resolved = flow_branch_search_up(ctx->p_current_flow_branch, lalt->value.p);
            if (!left_resolved) continue;
        }
        const int l_count = l_is_ref ? left_resolved->alternatives.size : 1;

        /* ---- Loop over resolved left values ---- */
        for (int lvi = 0; lvi < l_count; lvi++)
        {
            const struct flow_alternative* lval = l_is_ref ? left_resolved->alternatives.data[lvi] : lalt;
            if (l_is_ref && !flow_ref_sees_value(lalt, lval))
            {
                continue;
            }
            /*
                facts about the right operand alone are recorded once, with the
                first left value, or the count would repeat per left value
            */
            const bool first_left_value = !right_values_recorded;
            right_values_recorded = true;

            flow_record_uninitialized_operand_value(ctx, p_left, lval, &marker);


            /* ---- Middle loop over right top‑level alternatives ---- */
            for (int ri = 0; ri < right_entry->alternatives.size; ri++)
            {
                const struct flow_alternative* ralt = right_entry->alternatives.data[ri];


                /* Resolve right REF if present; any other alternative is its own value */
                const bool r_is_ref = (ralt->value_kind == FLOW_VALUE_KIND_REF && ralt->value.p != NULL);
                const struct flow_key_alternatives* right_resolved = right_entry;
                if (r_is_ref)
                {
                    right_resolved = flow_branch_search_up(ctx->p_current_flow_branch, ralt->value.p);
                    if (!right_resolved) continue;
                }
                const int r_count = r_is_ref ? right_resolved->alternatives.size : 1;

                /* ---- Loop over resolved right values ---- */
                for (int rvi = 0; rvi < r_count; rvi++)
                {
                    const struct flow_alternative* rval = r_is_ref ? right_resolved->alternatives.data[rvi] : ralt;
                    if (r_is_ref && !flow_ref_sees_value(ralt, rval))
                    {
                        continue;
                    }

                    if (first_left_value)
                        flow_record_uninitialized_operand_value(ctx, p_right, rval, &marker);


                    enum flow_relation result_rel = FLOW_RELATION_ANY;
                    long long result_val = ANY_VALUE;
                    enum flow_value_kind result_kind = FLOW_VALUE_KIND_SIGNED;

                    /* Warn if any divisor alternative can be zero, not only for constants. */
                    if ((op == '/' || op == '%') &&
                            first_left_value &&
                            !ctx->expression_is_not_evaluated &&
                            rval->value_relation != FLOW_RELATION_UNINITIALIZED &&
                            flow_alternative_can_be_zero(rval))
                    {
                        /*
                            Not in unevaluated contexts. One report per expression
                            (flow_finding_record).
                        */
                        const struct marker divisor_marker = expression_to_marker(p_right);
                        flow_finding_record(ctx, &p_result->object, W_FLOW_DIVISION_BY_ZERO, &divisor_marker,
                                            rval, rval->p_origin_map,
                                            flow_alternative_is_zero(rval) ?
                                                (op == '/' ? "division by zero" : "modulo by zero") :
                                                (op == '/' ? "possible division by zero" : "possible modulo by zero"));
                    }

                    /* a value read through a REF exists on the path of that REF too: `*p + 1` with two targets */
                    const struct flow_branch* p_pair_origin = flow_origin_more_specific(
                        l_is_ref ? flow_origin_more_specific(lval->p_origin_map, lalt->p_origin_map) : lval->p_origin_map,
                        r_is_ref ? flow_origin_more_specific(rval->p_origin_map, ralt->p_origin_map) : rval->p_origin_map);

                    /*
                        Join the computed value only for operands from compatible origins. The
                        divisor check above is independent of this pairing.
                    */
                    if (!flow_origins_compatible(lval->p_origin_map, rval->p_origin_map))
                        continue;

                    /* Only if both are EQUAL and numeric can we compute an exact result */
                    if (lval->value_relation == FLOW_RELATION_EQUAL && rval->value_relation == FLOW_RELATION_EQUAL)
                    {
                        const bool lnum = (lval->value_kind == FLOW_VALUE_KIND_SIGNED || lval->value_kind == FLOW_VALUE_KIND_UNSIGNED);
                        const bool rnum = (rval->value_kind == FLOW_VALUE_KIND_SIGNED || rval->value_kind == FLOW_VALUE_KIND_UNSIGNED);
                        if (lnum && rnum &&
                            type_is_integer(&p_left->object.type) &&
                            type_is_integer(&p_right->object.type) &&
                            type_is_integer(&p_result->object.type))
                        {
                            /*
                                The value of the operation is the one of the language: object.c
                                promotes the operands, takes the common type and wraps an unsigned
                                result, as the compiler does for a constant expression.
                            */
                            const struct platform* const target = &ctx->ctx->options.platform;
                            struct object left_object = flow_integer_alternative_to_object(target, lval, &p_left->object);
                            struct object right_object = flow_integer_alternative_to_object(target, rval, &p_right->object);

                            const bool right_is_zero = integer128_to_ull(right_object.value.host_integer128) == 0;
                            char message[200] = { 0 };
                            struct object computed = { 0 };
                            bool has_operation = true;
                            switch (op)
                            {
                                case '+': computed = object_add(target, &left_object, &right_object, message); break;
                                case '-': computed = object_sub(target, &left_object, &right_object, message); break;
                                case '*': computed = object_mul(target, &left_object, &right_object, message); break;
                                case '/': computed = object_div(target, &left_object, &right_object, message); break;
                                case '%': computed = object_mod(target, &left_object, &right_object, message); break;
                                case '<': computed = object_shift_left(target, &left_object, &right_object, message); break;
                                case '>': computed = object_shift_right(target, &left_object, &right_object, message); break;
                                case '&': computed = object_bitwise_and(target, &left_object, &right_object, message); break;
                                case '|': computed = object_bitwise_or(target, &left_object, &right_object, message); break;
                                case '^': computed = object_bitwise_xor(target, &left_object, &right_object, message); break;
                                default: has_operation = false; break;
                            }

                            /*
                                An operation the language leaves undefined has no value here, the
                                result stays ANY: a division by zero (warned above), a shift out of
                                the width of its type, a signed overflow. An unsigned wrap-around
                                is defined: object.c reports it as a message and gives the value.
                            */
                            const long long shift_count = integer128_to_ll(right_object.value.host_integer128);
                            const bool shift_in_range = (op != '<' && op != '>') ||
                                (shift_count >= 0 && shift_count < (long long)target_get_num_of_bits(target, computed.value_type));
                            const bool defined = has_operation &&
                                (message[0] == '\0' || object_type_is_unsigned_integer(computed.value_type)) &&
                                !((op == '/' || op == '%') && right_is_zero) &&
                                shift_in_range &&
                                computed.state == CONSTANT_VALUE_STATE_CONSTANT;
                            if (defined)
                            {
                                struct object converted = object_cast(target, type_to_object_type(&p_result->object.type, target), &computed);
                                struct flow_alternative value = { 0 };
                                if (flow_object_to_alternative_value(ctx, &converted, &p_result->object, p_value_token, &value))
                                {
                                    result_kind = value.value_kind;
                                    result_val = value.value_kind == FLOW_VALUE_KIND_UNSIGNED ? (long long)value.value.u : value.value.i;
                                    result_rel = FLOW_RELATION_EQUAL;
                                }
                                object_destroy(&converted);
                            }
                            object_destroy(&computed);
                            object_destroy(&left_object);
                            object_destroy(&right_object);
                        }
                    }
                    else if ((op == '+' || op == '-') &&
                             type_is_signed_integer(&p_result->object.type) &&
                             rval->value_relation == FLOW_RELATION_EQUAL &&
                             rval->value_kind == FLOW_VALUE_KIND_SIGNED &&
                             lval->value_kind == FLOW_VALUE_KIND_SIGNED &&
                             lval->imaginary == FLOW_IMAGINARY_NONE &&
                             (lval->value_relation == FLOW_RELATION_NOT_EQUAL ||
                              lval->value_relation == FLOW_RELATION_GREATER ||
                              lval->value_relation == FLOW_RELATION_GREATER_EQUAL ||
                              lval->value_relation == FLOW_RELATION_LESS ||
                              lval->value_relation == FLOW_RELATION_LESS_EQUAL))
                    {
                        /* signed overflow is UB, so `k >= c` gives `k + r >= c + r` */
                        result_rel = lval->value_relation;
                        result_val = op == '+' ? lval->value.i + rval->value.i : lval->value.i - rval->value.i;
                    }

                    /* Pointer +/- integer: keep the pointer operand's own alternative instead of falling through to a degraded ANY, which made flow_alternative_can_be_zero treat an offset non-null pointer as possibly zero -- same class of bug already fixed for ++/--/+=/-=. */
                    {
                        /*
                            A pointer base is PTR or a non-null REF (array decay, `arr + 3`):
                            offsetting it never gives null.
                        */
                        /*
                            Whether the other operand is an offset is decided by its type, not its
                            value (narrow-through-pointer-arithmetic.c).
                        */
                        const bool lnum2 = type_is_integer(&p_left->object.type);
                        const bool rnum2 = type_is_integer(&p_right->object.type);
                        /*
                            A pointer re-seeded as SIGNED ANY (after a call) is still a pointer by
                            its static type; a nonzero SIGNED (string literal) is a base too
                            (conditional-literal-pointer-arithmetic.c).
                        */
                        const bool lbase = (lval->value_kind == FLOW_VALUE_KIND_PTR) ||
                            (lval->value_kind == FLOW_VALUE_KIND_REF && lval->value.p != NULL) ||
                            (type_is_pointer(&p_left->object.type) &&
                             (lval->value_relation == FLOW_RELATION_ANY ||
                              lval->value_relation == FLOW_RELATION_NOT_EQUAL ||
                              (lval->value_relation == FLOW_RELATION_EQUAL &&
                               lval->value_kind == FLOW_VALUE_KIND_SIGNED &&
                               lval->value.i != 0)));
                        const bool rbase = (rval->value_kind == FLOW_VALUE_KIND_PTR) ||
                            (rval->value_kind == FLOW_VALUE_KIND_REF && rval->value.p != NULL) ||
                            (type_is_pointer(&p_right->object.type) &&
                             (rval->value_relation == FLOW_RELATION_ANY ||
                              rval->value_relation == FLOW_RELATION_NOT_EQUAL ||
                              (rval->value_relation == FLOW_RELATION_EQUAL &&
                               rval->value_kind == FLOW_VALUE_KIND_SIGNED &&
                               rval->value.i != 0)));

                        const struct flow_alternative* base = NULL;
                        if (lbase && rnum2 && (op == '+' || op == '-'))
                        {
                            base = lval;
                        }
                        else if (rbase && lnum2 && op == '+')
                        {
                            base = rval;
                        }

                        if (base != NULL)
                        {
                            const enum flow_value_kind base_kind = base->value_kind; /* lint 33 68 BUG in flow */

                            /* the base points into an array: a[j] + k is a[j + k] */
                            const struct object* p_base_array = NULL;
                            size_t base_index = 0;
                            if (base_kind == FLOW_VALUE_KIND_PTR && base->value.p != NULL)
                            {
                                p_base_array = object_get_array_of_element(base->value.p, &base_index);
                            }
                            else if (base_kind == FLOW_VALUE_KIND_REF && base->value.p != NULL &&
                                     type_is_array(&base->value.p->type))
                            {
                                /* array decay: a + k */
                                p_base_array = base->value.p;
                                base_index = 0;
                            }

                            if (p_base_array != NULL)
                            {
                                const struct flow_alternative* p_offset = base == lval ? rval : lval;
                                const bool offset_is_known =
                                    p_offset->value_relation == FLOW_RELATION_EQUAL &&
                                    (p_offset->value_kind == FLOW_VALUE_KIND_SIGNED || p_offset->value_kind == FLOW_VALUE_KIND_UNSIGNED);
                                const long long offset = !offset_is_known ? 0 :
                                    p_offset->value_kind == FLOW_VALUE_KIND_SIGNED ? p_offset->value.i : (long long)p_offset->value.u;
                                const long long new_index = (long long)base_index + (op == '-' ? -offset : offset);

                                /* a pointer outside a[0] .. a + N (one past the end) is undefined behavior */
                                long long offset_lo = 0, offset_hi = 0;
                                if (!ctx->expression_is_not_evaluated &&
                                    flow_alt_to_interval(p_offset, &offset_lo, &offset_hi))
                                {
                                    const long long array_size = (long long)p_base_array->type.array_num_elements;
                                    const long long index_lo = (long long)base_index + (op == '-' ? -offset_hi : offset_lo);
                                    const long long index_hi = (long long)base_index + (op == '-' ? -offset_lo : offset_hi);
                                    if (array_size > 0 && (index_lo > array_size || index_hi < 0))
                                    {
                                        flow_finding_record(ctx, &p_result->object, W_FLOW_OUT_OF_BOUNDS, &marker,
                                                            p_offset, p_offset->p_origin_map,
                                                            index_hi < 0 ? "pointer arithmetic goes before the start of the array" :
                                                                           "pointer arithmetic goes past the end of the array");
                                    }
                                }

                                struct object* p_new_element = NULL;
                                if (offset_is_known &&
                                    new_index >= 0 &&
                                    new_index < (long long)p_base_array->type.array_num_elements)
                                {
                                    p_new_element = flow_array_element(ctx, (struct object*)p_base_array, (size_t)new_index);
                                }

                                /* unknown or one past the end: a non-null pointer of unknown target */
                                struct flow_alternative a =
                                {
                                    .value_kind = FLOW_VALUE_KIND_PTR,
                                    .value = {.p = p_new_element },
                                    .value_relation = p_new_element != NULL ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL,
                                    .imaginary = FLOW_IMAGINARY_NONE,
                                    .p_origin_map = p_pair_origin,
                                    .p_origin_token = p_value_token
                                };
                                if (flow_alternatives_add(&result_alts, &a) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                                continue;
                            }

                            if (base_kind == FLOW_VALUE_KIND_PTR)
                            {
                                /* Keep the pointer alternative, on the path of the pair. */
                                struct flow_alternative kept = *base;
                                kept.p_origin_map = p_pair_origin;
                                if (flow_alternatives_add(&result_alts, &kept) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                            }
                            else
                            {
                                /*
                                    Array-decay / address base: the offset result
                                    is a non-null pointer of unknown exact target.
                                */
                                struct flow_alternative a =
                                {
                                    .value_kind = FLOW_VALUE_KIND_PTR,
                                    .value = {
                                        .p = base_kind == FLOW_VALUE_KIND_REF
                                             ? base->value.p : NULL
                                },
                                    .value_relation = FLOW_RELATION_NOT_EQUAL,
                                    .imaginary = FLOW_IMAGINARY_NONE,
                                    .p_origin_map = p_pair_origin,
                                    .p_origin_token = p_value_token
                                };
                                if (flow_alternatives_add(&result_alts, &a) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                            }
                            continue;
                        }
                    }

                    /* Build the result alternative. Tag it with the branch */
                    /* the operand pair belongs to (the more specific of the */
                    /* two compatible origins) so the value stays correlated. */
                    struct flow_alternative a =
                    {
                        .value_kind = result_kind,
                        .value_relation = result_rel,
                        .imaginary = FLOW_IMAGINARY_NONE,
                        .p_origin_map = p_pair_origin,
                        .p_origin_token = p_value_token
                    }; /* could be refined based on type */
                    if (result_rel != FLOW_RELATION_ANY)
                    {
                        a.value.i = result_val; /* an unsigned result keeps the same bits in .u */
                    }
                    else
                    {
                        a.value.i = ANY_VALUE;
                    }

                    if (flow_alternatives_add(&result_alts, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }
        }
    }

    /* ---- Write the computed alternatives into the result expression ---- */
    struct flow_key_alternatives* dst = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_result->object);
    if (dst)
    {
        flow_alternatives_clear(&dst->alternatives);
        if (result_alts.size > 0)
        {
            dst->alternatives = result_alts; /* move */
        }
        else
        {
            /* Not moved: release the buffer the loop above may have reserved. */
            flow_alternatives_clear(&result_alts);

            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_SIGNED,
                .value = {.i = ANY_VALUE},
                .value_relation = FLOW_RELATION_ANY,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = ctx->p_current_flow_branch,
                .p_origin_token = p_value_token
            };
            if (flow_alternatives_add(&dst->alternatives, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
    }
    else
    {
        flow_alternatives_clear(&result_alts);
    }

    flow_findings_end(ctx);
}

static void flow_seed_constant_result(struct flow_ctx* ctx, const struct expression* p_expression)
{
    if (!object_has_known_value(&p_expression->object))
        return;

    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
    if (e == NULL) return;

    flow_alternatives_clear(&e->alternatives);
    struct flow_alternative a =
    {
        .value_kind = FLOW_VALUE_KIND_UNSIGNED,
        .value = {.u = object_to_unsigned_long_long(&p_expression->object)},
        .value_relation = FLOW_RELATION_EQUAL,
        .imaginary = FLOW_IMAGINARY_NONE,
        .p_origin_map = ctx->p_current_flow_branch,
        .p_origin_token = p_expression->first_token
    };
    if (flow_alternatives_add(&e->alternatives, &a) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }
}

/* p_member_expression, when known, names the member in the labels of its _Opt sides */
static void flow_seed_member_default(struct flow_ctx* ctx, const struct object* _Opt member_obj, const struct expression* _Opt p_member_expression, const struct token* _Opt p_token)
{
    try
    {
        if (member_obj == NULL)
            return;
        if (flow_branch_search_up(ctx->p_current_flow_branch, member_obj) != NULL)
            return; /* already has flow state */

        if (type_is_pointer(&member_obj->type))
        {
            /*
                Seed an unseeded pointer member from its declared nullability:
                _Notnull -> non-null, _Opt or no annotation -> possibly null (never empty).
            */
            const bool is_opt = !type_is_nonnull(&member_obj->type);
            struct flow_key_alternatives* me = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, member_obj);
            if (me == NULL)
                return; /* no entry to seed */

            /*
                Model an _Opt member like an _Opt parameter, p = new_opt(): the non-null
                arm has a concrete pointee, so narrowing on `a->b` has a stable object
                to attach to (codegen.c:533). A non-_Opt member is p = new() with no target.
            */
            struct type pointed_type = type_remove_pointer(&member_obj->type);
            const bool make_pointee = is_opt && !type_is_void(&pointed_type);
            struct object* p_pointed = NULL;
            struct flow_branch* p_nonnull_map = NULL;
            struct osstream member_ss = { 0 };
            if (is_opt && p_member_expression != NULL)
            {
                flow_expression_to_string(p_member_expression, &member_ss);
            }
            const bool seeded = flow_seed_pointer_new(ctx, me, make_pointee ? &pointed_type : NULL, MAKE_STATE_ANY,
                                                      is_opt,
                                                      member_ss.c_str, p_token, &p_pointed, &p_nonnull_map);
            ss_close(&member_ss);
            type_destroy(&pointed_type);
            if (!seeded)
            {
                throw;
            }
        }
    }
    catch
    {
    }
}

static bool flow_cast_one_value(struct flow_ctx* ctx,
                                const struct flow_alternative* alt,
                                const struct type* p_target_type,
                                struct flow_alternatives* out,
                                const struct flow_branch* _Opt origin,
                                const struct token* _Opt p_token)
{


    if (alt->value_kind == FLOW_VALUE_KIND_PTR && type_is_pointer(p_target_type) &&
            (alt->value_relation == FLOW_RELATION_EQUAL || alt->value_relation == FLOW_RELATION_NOT_EQUAL))
    {
        /*
            A cast keeps "non-null, unknown target"
            (cast-preserves-not-equal-pointer.c).
        */
        struct flow_alternative tagged = *alt;

        /*
            A void-typed fabricated pointee is re-fabricated with the cast's target
            pointee type, so `->member` resolves.
        */
        if (tagged.value.p != NULL)
        {
            struct type target_pointee = type_remove_pointer(p_target_type);
            /* also a struct pointee of another type: its members are not the source's (cast-struct-pointer-other-type.c) */
            if (!type_is_void(&target_pointee) &&
                (type_is_void(&tagged.value.p->type) ||
                 (type_is_struct_or_union(&target_pointee) &&
                  !type_is_same(&target_pointee, &tagged.value.p->type, false))))
            {
                struct object* p_new = flow_ctx_object_new(ctx);
                if (p_new != NULL)
                {
                    flow_make_object(ctx, &target_pointee, p_new, MAKE_STATE_ANY);
                    tagged.value.p = p_new;
                }
            }
            type_destroy(&target_pointee);
        }

        tagged.p_origin_map = origin;
        tagged.p_origin_token = p_token;
        if (flow_alternatives_add(out, &tagged) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
        return true;
    }

    /* "!= 0" (a narrowed value with no known target) cast to a pointer: non-null, unknown target */
    if ((alt->value_kind == FLOW_VALUE_KIND_SIGNED || alt->value_kind == FLOW_VALUE_KIND_UNSIGNED) &&
        alt->value_relation == FLOW_RELATION_NOT_EQUAL &&
        (alt->value_kind == FLOW_VALUE_KIND_SIGNED ? alt->value.i == 0 : alt->value.u == 0) &&
        type_is_pointer(p_target_type))
    {
        struct flow_alternative a =
        {
            .value_kind = FLOW_VALUE_KIND_PTR, .value = {.p = NULL},
            .value_relation = FLOW_RELATION_NOT_EQUAL,
            .imaginary = alt->imaginary, .p_origin_map = origin, .p_origin_token = p_token
        };
        if (flow_alternatives_add(out, &a) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
        return true;
    }

    if (alt->value_relation != FLOW_RELATION_EQUAL)
    {
        return false;
    }

    if (alt->value_kind == FLOW_VALUE_KIND_SIGNED || alt->value_kind == FLOW_VALUE_KIND_UNSIGNED)
    {
        long long val = (alt->value_kind == FLOW_VALUE_KIND_SIGNED) ? alt->value.i : (long long)alt->value.u;
        if (type_is_integer(p_target_type))
        {
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_SIGNED,
                .value = {.i = flow_cast_integer_value(ctx, val, p_target_type)},
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = alt->imaginary, .p_origin_map = origin, .p_origin_token = p_token
            };
            if (flow_alternatives_add(out, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            return true;
        }
        if (type_is_pointer(p_target_type) && val == 0)
        {
            /* (T*)0 is the null pointer constant (e.g. NULL == ((void*)0)). */
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_PTR, .value = {.p = NULL},
                .value_relation = FLOW_RELATION_EQUAL,
                .imaginary = alt->imaginary, .p_origin_map = origin, .p_origin_token = p_token
            };
            if (flow_alternatives_add(out, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            return true;
        }
        return false; /* nonzero int->ptr, or int->other */
    }

    if (alt->value_kind == FLOW_VALUE_KIND_PTR && type_is_pointer(p_target_type))
    {
        struct flow_alternative tagged = *alt;
        tagged.p_origin_map = origin;
        tagged.p_origin_token = p_token;
        if (flow_alternatives_add(out, &tagged) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
        return true;
    }

    return false;
}

/*
    "pointed object lifetime has ended" for an access, found by an ended leaf
    of the accessed member (flow_object_leaves_in_state): the leaf's line and
    branch stand for the alternative, and the branch path is the explanation.
*/
static void flow_record_ended_pointee(struct flow_ctx* ctx,
                                      const struct expression* p_expression,
                                      const struct object* p_pointee,
                                      const struct marker* p_marker,
                                      int ended_line,
                                      const struct flow_branch* _Opt ended_origin,
                                      const struct flow_branch* _Opt p_pointer_origin)
{
    const struct flow_alternative ended = { .p_origin_map = ended_origin };
    struct osstream name_ss = { 0 };
    flow_expression_to_string(p_expression, &name_ss);
    struct osstream ss = { 0 };
    ss_fprintf(&ss, "lifetime of the object pointed to by '%s' has ended (see line %d)",
               name_ss.c_str ? name_ss.c_str : "", ended_line);
    /* a pointer that is this object only on a same-object side: the path is that side */
    const struct flow_branch* p_path = flow_same_object_side_of(ctx, p_pointer_origin) != NULL ? p_pointer_origin : ended_origin;
    flow_finding_record(ctx, &p_expression->object, W_FLOW_LIFETIME_ENDED, p_marker,
                        &ended, p_path, ss.c_str ? ss.c_str : "");
    ss_close(&ss);
    ss_close(&name_ss);

    /* as `*p`: an assignment/return/argument source does not report it again */
    ctx->p_pending_ended_report_obj = p_pointee;
    ctx->pending_ended_report_line = ended_line;
}

/* without default_nonnull an unknown (ANY) pointer is not a null to report, only a null the flow has seen; a null whose origin conflicts with this path cannot occur */
static bool flow_value_may_be_null_here(const struct flow_ctx* ctx, const struct flow_alternative* p_value)
{
    return flow_alternative_can_be_zero(p_value) &&
        (ctx->ctx->options.enable_cake_contracts || p_value->value_relation != FLOW_RELATION_ANY) &&
        !ctx->expression_is_not_evaluated &&
        flow_value_on_path(p_value, ctx->p_current_flow_branch);
}

/* Lifetime and null checks for one value of the pointer read by `*p` or `p[i]` (p_expression is the dereference). */
static void flow_check_dereferenced_value(struct flow_ctx* ctx,
                                          const struct expression* p_expression,
                                          const struct flow_alternative* p_value,
                                          const struct flow_branch* _Opt p_ref_origin,
                                          const struct marker* p_marker,
                                          const struct flow_key_alternatives* p_pointer_alternatives)
{
    int ended_line = 0;
    const struct flow_branch* ended_origin = NULL;
    if (p_value->value_kind == FLOW_VALUE_KIND_PTR &&
        p_value->value.p != NULL &&
        flow_object_leaves_in_state(ctx, p_value->value.p, FLOW_LEAF_ENDED,
                                    p_value->p_origin_map, true, false, &ended_line, &ended_origin, p_pointer_alternatives))
    {
        const struct flow_alternative ended = { .p_origin_map = ended_origin };
        struct osstream name_ss = { 0 };
        flow_expression_to_string(p_expression, &name_ss);
        struct osstream ss = { 0 };
        ss_fprintf(&ss, "lifetime of the object pointed to by '%s' has ended (see line %d)",
                   name_ss.c_str ? name_ss.c_str : "", ended_line);
        /* the REF to the pointer, or its value, may be on a same-object side */
        const struct flow_branch* p_path =
            flow_same_object_side_of(ctx, p_value->p_origin_map) != NULL ? p_value->p_origin_map :
            flow_same_object_side_of(ctx, p_ref_origin) != NULL ? p_ref_origin : ended_origin;
        flow_finding_record(ctx, &p_expression->object, W_FLOW_LIFETIME_ENDED, p_marker,
                            &ended, p_path, ss.c_str ? ss.c_str : "");
        ss_close(&ss);
        ss_close(&name_ss);

        /* If this dereference is also an assignment/return/argument source, don't report it twice (see flow3.h). */
        ctx->p_pending_ended_report_obj = p_value->value.p;
        ctx->pending_ended_report_line = ended_line;
    }

    if (ctx->ctx->options.enable_cake_contracts && /* null dereference is reported only with safety */
            flow_value_may_be_null_here(ctx, p_value))
    {
        struct osstream name_ss = { 0 };
        flow_expression_to_string(p_expression, &name_ss);
        struct osstream ss = { 0 };
        ss_fprintf(&ss, "possible null pointer dereference '%s'", name_ss.c_str ? name_ss.c_str : "");
        /* the REF to the pointer, or its value, may be on a same-object side */
        const struct flow_branch* p_path =
            flow_same_object_side_of(ctx, p_value->p_origin_map) != NULL ? p_value->p_origin_map :
            flow_same_object_side_of(ctx, p_ref_origin) != NULL ? p_ref_origin : p_value->p_origin_map;
        flow_finding_record(ctx, &p_expression->object, W_FLOW_NULL_DEREFERENCE, p_marker,
                            p_value, p_path, ss.c_str ? ss.c_str : "");
        ss_close(&ss);
        ss_close(&name_ss);
    }
}

/*
    Per-path value of -x, +x and !x: each value of x is mapped. A relation
    (`b < 0`): + keeps it, - mirrors it; a value not mapped gives ANY.
*/
static bool flow_seed_unary_value(struct flow_ctx* ctx, const struct expression* p_expression)
{
    bool ok = false;
    struct flow_alternatives mapped = { 0 };
    try
    {
        const enum expression_type op = p_expression->expression_type;
        const struct flow_key_alternatives* p_src =
            flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->right->object);

        bool all_mapped = (p_src != NULL && p_src->alternatives.size > 0);
        const struct marker operand_marker = expression_to_marker(p_expression->right); //lint 35 assert
        flow_findings_begin(ctx);

        for (int i = 0; all_mapped && p_src != NULL && i < p_src->alternatives.size; i++)
        {
            const struct flow_alternative* p_operand = p_src->alternatives.data[i]; //lint 33

            /* the operand usually is a REF to the variable object: follow it to its values */
            const struct flow_key_alternatives* p_values = NULL;
            if (p_operand->value_kind == FLOW_VALUE_KIND_REF && p_operand->value.p != NULL)
            {
                p_values = flow_branch_search_up(ctx->p_current_flow_branch, p_operand->value.p);
            }

            const int count = p_values != NULL ? p_values->alternatives.size : 1;
            if (count == 0)
            {
                all_mapped = false;
            }

            for (int j = 0; all_mapped && j < count; j++)
            {
                const struct flow_alternative* p_value = p_values != NULL ? p_values->alternatives.data[j] : p_operand; //lint 33
                if (p_values != NULL && !flow_ref_sees_value(p_operand, p_value))
                {
                    continue;
                }
                if (op != EXPR_UNARY_NOT)
                {
                    /* the operand of ! is read as a condition, already checked there */
                    flow_record_uninitialized_operand_value(ctx, p_expression->right, p_value, &operand_marker); //lint 35 assert
                }

                struct flow_alternative out = { 0 };
                if (op == EXPR_UNARY_NEG)
                {
                    if (!flow_alt_negate(p_value, &out))
                    {
                        all_mapped = false;
                    }
                    /* the value of its path, as in ! below */
                    out.p_origin_map = p_values != NULL ?
                        flow_origin_more_specific(p_value->p_origin_map, p_operand->p_origin_map) :
                        p_value->p_origin_map;
                }
                else if (op == EXPR_UNARY_NOT)
                {
                    const int truth = flow_alternative_truth(ctx->p_current_flow_branch, p_value, 0);
                    if (truth == -1)
                    {
                        all_mapped = false;
                    }
                    out.value_kind = FLOW_VALUE_KIND_SIGNED;
                    out.value.i = truth == 0 ? 1 : 0;
                    out.value_relation = FLOW_RELATION_EQUAL;
                    out.imaginary = FLOW_IMAGINARY_NONE;
                    /* the value of its path: `int b = !a; if (a)` sees one b */
                    out.p_origin_map = p_values != NULL ?
                        flow_origin_more_specific(p_value->p_origin_map, p_operand->p_origin_map) :
                        p_value->p_origin_map;
                }
                else
                {
                    out = *p_value;
                    if (out.value_kind != FLOW_VALUE_KIND_SIGNED)
                    {
                        all_mapped = false;
                    }
                    out.p_origin_map = p_values != NULL ?
                        flow_origin_more_specific(p_value->p_origin_map, p_operand->p_origin_map) :
                        p_value->p_origin_map;
                }
                out.p_origin_token = p_expression->first_token;
                if (all_mapped)
                {
                    if (flow_alternatives_add(&mapped, &out) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }
        }
        flow_findings_end(ctx);

        if (all_mapped && mapped.size > 0)
        {
            struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
            if (e == NULL)
            {
                throw;
            }
            flow_alternatives_clear(&e->alternatives);
            e->alternatives = mapped; /* move */
            mapped = (struct flow_alternatives){ 0 };
        }
        else
        {
            /* operand value unknown: result is also unknown */
            if (!flow_set_object_signed(ctx, &p_expression->object, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token))
            {
                throw;
            }
        }
        ok = true;
    }
    catch
    {
    }
    flow_alternatives_clear(&mapped);
    return ok;
}

/*
    Per-path value of `L || R` (decisive 1) and `L && R` (decisive 0): the decisive
    value where L has it, else R. Only when both are clean per-path booleans;
    otherwise the entry is emptied, not ANY, so a stale value of an earlier
    evaluation is shadowed. False when out of memory.
*/
static bool flow_seed_logical_value(struct flow_ctx* ctx, const struct expression* p_expression, struct flow_branch* p_before, struct flow_branch* _Opt p_right_map, int decisive)
{
    assert(p_expression->left != NULL);
    assert(p_expression->right != NULL);

    const struct flow_key_alternatives* p_left_entry = flow_branch_search_up(p_before, &p_expression->left->object);
    const struct flow_key_alternatives* p_right_entry = flow_branch_search_up(p_right_map, &p_expression->right->object);

    struct flow_alternatives out = { 0 };
    bool ok = p_left_entry != NULL && p_right_entry != NULL;

    for (int i = 0; ok && p_left_entry != NULL && p_right_entry != NULL && i < p_left_entry->alternatives.size; i++)
    {
        const struct flow_alternative* left_alt = p_left_entry->alternatives.data[i]; //lint 33
        if (flow_alternative_is_dead(left_alt))
            continue;

        const int left_truth = flow_alternative_truth(p_before, left_alt, 0);
        if (left_truth == -1)
        {
            ok = false;
        }
        else if (left_truth == decisive)
        {
            struct flow_alternative a =
            {
                .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = decisive},
                .value_relation = FLOW_RELATION_EQUAL, .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = left_alt->p_origin_map, .p_origin_token = p_expression->first_token
            };
            if (flow_alternatives_add(&out, &a) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
        }
        else
        {
            bool matched = false;
            for (int j = 0; ok && j < p_right_entry->alternatives.size; j++)
            {
                const struct flow_alternative* right_alt = p_right_entry->alternatives.data[j]; //lint 33
                if (flow_alternative_is_dead(right_alt) ||
                    !flow_origins_compatible(left_alt->p_origin_map, right_alt->p_origin_map))
                {
                    continue;
                }
                const int right_truth = flow_alternative_truth(p_right_map, right_alt, 0);
                if (right_truth == -1)
                {
                    ok = false;
                    continue;
                }
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = right_truth},
                    .value_relation = FLOW_RELATION_EQUAL, .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = flow_origin_more_specific(left_alt->p_origin_map, right_alt->p_origin_map),
                    .p_origin_token = p_expression->first_token
                };
                if (flow_alternatives_add(&out, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                matched = true;
            }
            if (!matched)
                ok = false;
        }
    }

    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
    if (e == NULL)
    {
        flow_alternatives_clear(&out);
        return false;
    }
    flow_alternatives_clear(&e->alternatives);
    if (ok && out.size > 0)
    {
        e->alternatives = out; /* move */
        flow_check_logical_known_at_compile_time(ctx, p_expression);
    }
    else
    {
        flow_alternatives_clear(&out);
    }
    return true;
}

/* which arm some target of a tested member or element takes (`p->m` with p pointing to several objects) */
struct flow_arms_reached
{
    bool any_target;
    bool true_reached;
    bool false_reached;
};

/*
    Narrows one target of a tested member or element on both arms, read through
    its REF. A target that no value takes into an arm leaves that arm with the
    values it had: the arm is then only for the other targets.
*/
static void flow_narrow_target_into_arms(struct flow_ctx* ctx,
                                         const struct expression* _Opt p_read,
                                         struct flow_branch* p_true,
                                         struct flow_branch* p_false,
                                         const struct object* p_target,
                                         const struct token* _Opt p_token,
                                         const struct flow_alternative* p_ref,
                                         struct flow_arms_reached* p_reached)
{
    p_reached->any_target = true;
    if (flow_narrow_map_into(ctx, p_read, p_true, ctx->p_current_flow_branch, p_target, true, p_token, p_ref))
        p_reached->true_reached = true;
    else
        flow_branch_remove(p_true, p_target);

    if (flow_narrow_map_into(ctx, NULL, p_false, ctx->p_current_flow_branch, p_target, false, p_token, p_ref))
        p_reached->false_reached = true;
    else
        flow_branch_remove(p_false, p_target);
}

/* an arm no target takes is unreachable */
static void flow_close_arms_not_reached(const struct flow_arms_reached* p_reached, struct flow_branch* p_true, struct flow_branch* p_false)
{
    if (p_reached->any_target && !p_reached->true_reached)
        p_true->is_unreachable = true;
    if (p_reached->any_target && !p_reached->false_reached)
        p_false->is_unreachable = true;
}

/*
    `->` for one value of the pointer, read through p_ref when not NULL. True when
    the value has a member object: it is added to p_result, and narrowed on both arms.
*/
static bool flow_arrow_member_of_value(struct flow_ctx* ctx,
                                       const struct expression* p_expression,
                                       const struct marker* p_marker,
                                       const struct marker* p_access_marker,
                                       const struct flow_alternative* p_value,
                                       const struct flow_alternative* _Opt p_ref,
                                       bool has_object,
                                       struct flow_branch* p_true,
                                       struct flow_branch* p_false,
                                       struct flow_key_alternatives* p_result,
                                       struct flow_arms_reached* p_reached,
                                       const struct flow_key_alternatives* _Opt p_pointer_alternatives)
{
    assert(p_expression->left != NULL);

    /* a member with no object behind it: each read is a new temporary, so a test cannot hold for the next read and is not required */
    if (ctx->ctx->options.enable_cake_contracts && /* null dereference is reported only with safety */
            flow_value_may_be_null_here(ctx, p_value) && (has_object || p_value->value_relation != FLOW_RELATION_ANY))
    {
        struct osstream name_ss = { 0 };
        flow_expression_to_string(p_expression->left, &name_ss);
        struct osstream ss = { 0 };
        ss_fprintf(&ss, "possible null pointer dereference '%s'", name_ss.c_str ? name_ss.c_str : "");
        /* the REF to the pointer, or its value, may be on a same-object side */
        const struct flow_branch* p_ref_origin = p_ref != NULL ? p_ref->p_origin_map : NULL;
        const struct flow_branch* p_path =
            flow_same_object_side_of(ctx, p_ref_origin) != NULL && flow_same_object_side_of(ctx, p_value->p_origin_map) == NULL ?
            p_ref_origin : p_value->p_origin_map;
        flow_finding_record(ctx, &p_expression->object, W_FLOW_NULL_DEREFERENCE, p_marker,
                            p_value, p_path, ss.c_str ? ss.c_str : "");
        ss_close(&ss);
        ss_close(&name_ss);
    }

    if (p_value->value_kind != FLOW_VALUE_KIND_PTR || p_value->value.p == NULL)
        return false;

    struct object* p_member = object_get_member(p_value->value.p, p_expression->member_index);
    if (p_member == NULL)
        return false;

    /*
        Ended-lifetime check on the member's own leaves, filtered by the current
        branch, not the pointer's origin: an alias can reach an ENDED leaf
        unrelated to that origin (aliased-owner-lifetime-not-tracked).
    */
    int ended_line = 0;
    const struct flow_branch* ended_origin = NULL;
    if (flow_object_leaves_in_state(ctx, p_member, FLOW_LEAF_ENDED, p_value->p_origin_map, true, false, &ended_line, &ended_origin, p_pointer_alternatives))
    {
        flow_record_ended_pointee(ctx, p_expression, p_member, p_access_marker, ended_line, ended_origin, p_value->p_origin_map);
    }

    flow_seed_member_default(ctx, p_member, p_expression, p_expression->first_token);

    struct flow_alternative a =
    {
        .value_kind = FLOW_VALUE_KIND_REF,
        .value = {.p = p_member},
        .value_relation = FLOW_RELATION_EQUAL,
        .imaginary = FLOW_IMAGINARY_NONE,
        .p_origin_map = flow_origin_more_specific_keep_sides(ctx, ctx->p_current_flow_branch, p_value->p_origin_map),
        .p_origin_token = p_expression->first_token
    };
    if (flow_alternatives_add(&p_result->alternatives, &a) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }

    flow_narrow_target_into_arms(ctx, ctx->p_condition == p_expression ? p_expression : NULL, p_true, p_false, p_member, p_expression->first_token, &a, p_reached);
    return true;
}

static struct flow_true_false_branches flow_visit_expression(struct flow_ctx* ctx, struct expression* _Opt p_expression)
{
    /*
        left/right are _Owner _Opt in the AST, and callers hand them straight
        in; an absent operand is nothing to visit.
    */
    if (p_expression == NULL || ctx->p_current_flow_branch == NULL)
    {
        struct flow_true_false_branches empty = { 0 };
        return empty;
    }

    struct flow_branch* p_before = ctx->p_current_flow_branch;
    (void)p_before; /* used in some cases below */

    /* findings scopes opened below are closed by their case; a throw skips that */
    const int findings_depth = ctx->findings_depth;

    try
    {
        switch (p_expression->expression_type)
        {
            case EXPR_INVALID:
                assert(false);
            break;

            case EXPR_PRIMARY__FUNC__:
            break;

            case EXPR_PRIMARY_ENUMERATOR:
                if (object_has_known_value(&p_expression->object))
                if (!flow_set_object_signed(ctx, &p_expression->object, object_to_signed_long_long(&p_expression->object), FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
            break;

            case EXPR_PRIMARY_DECLARATOR:
            {
                assert(p_expression->declarator != NULL);
                const struct object* p_obj = &p_expression->declarator->object;
                /* an array's state is the state of a missing element, its value is an address */
                if (!type_is_function(&p_expression->object.type) &&
                (p_obj->state != CONSTANT_VALUE_STATE_CONSTANT || type_is_array(&p_obj->type)) &&
                flow_branch_search_up(ctx->p_current_flow_branch, p_obj) == NULL)
                {
                    /*file scope*/
                    /* TODO create flow_set_object_any */
                    {
                        struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_obj);
                        if (e == NULL) throw;
                        flow_alternatives_clear(&e->alternatives);

                        struct flow_alternative a =
                        {
                            .value_kind = FLOW_VALUE_KIND_SIGNED,
                            .value = {.i = ANY_VALUE},
                            .value_relation = FLOW_RELATION_ANY,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = ctx->p_current_flow_branch,
                            .p_origin_token = p_expression->first_token
                        };

                        /* A pointer global follows its declared nullability: nullable unless _Notnull (the parser applies the default). */
                        if (type_is_pointer(&p_expression->object.type))
                        {
                            a.value_kind = FLOW_VALUE_KIND_PTR;
                            a.value.p = NULL;
                            a.value_relation = !type_is_nonnull(&p_expression->object.type)
                            ? FLOW_RELATION_ANY
                            : FLOW_RELATION_NOT_EQUAL;
                        }

                        if (flow_alternatives_add(&e->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }

                }
                else if (!type_is_function(&p_expression->object.type) &&
                 p_obj->state == CONSTANT_VALUE_STATE_CONSTANT &&
                 flow_branch_search_up(ctx->p_current_flow_branch, p_obj) == NULL)
                {
                    /*
                        Compile-time constant not carried from its declaration (each top-level
                        declaration has a fresh map): seed its value.
                    */
                    struct flow_alternative value = { 0 };
                    enum flow_relation relation = FLOW_RELATION_EQUAL;
                    if (type_is_pointer(&p_obj->type))
                    {
                        /* .p is NULL or a real object: a nonzero constant (T*)10 is non-null with unknown target */
                        value.value_kind = FLOW_VALUE_KIND_PTR;
                        value.value.p = NULL;
                        if (integer128_to_ull(p_obj->value.host_integer128) != 0)
                        {
                            relation = FLOW_RELATION_NOT_EQUAL;
                        }
                    }
                    else if (type_is_signed(&p_obj->type))
                    {
                        value.value_kind = FLOW_VALUE_KIND_SIGNED;
                        value.value.i = integer128_to_ll(p_obj->value.host_integer128);
                    }
                    else
                    {
                        value.value_kind = FLOW_VALUE_KIND_UNSIGNED;
                        value.value.u = integer128_to_ull(p_obj->value.host_integer128);
                    }

                    struct flow_key_alternatives* e1 = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_obj);
                    if (e1 == NULL) throw;
                    flow_alternatives_clear(&e1->alternatives);
                    struct flow_alternative a =
                    {
                        .value_kind = value.value_kind,
                        .value = value.value,
                        .value_relation = relation,
                        .imaginary = FLOW_IMAGINARY_NONE,
                        .p_origin_map = ctx->p_current_flow_branch,
                        .p_origin_token = p_expression->first_token
                    };
                    if (flow_alternatives_add(&e1->alternatives, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                assert(p_expression->declarator != NULL);

                
                struct flow_key_alternatives* e2 = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (e2 == NULL) throw;
                flow_alternatives_clear(&e2->alternatives);
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_REF,
                    .value = {.p = p_obj},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                };
                if (flow_alternatives_add(&e2->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                

                /* Build true/false branch maps narrowed on this variable. */
                const struct object* p_obj2 = &p_expression->declarator->object;
                struct flow_branch* p_true = flow_narrow_map_branch(ctx, ctx->p_condition == p_expression ? p_expression : NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, p_obj2, true, p_expression, p_expression->first_token);
                struct flow_branch* p_false = flow_narrow_map_branch(ctx, NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, p_obj2, false, p_expression, p_expression->first_token);
                if (p_true == NULL || p_false == NULL)
                    throw;

                flow_tag_branch_pair(ctx, p_true, p_false);
                return (struct flow_true_false_branches) { p_true, p_false };
            }

            case EXPR_PRIMARY_PARENTHESIS:
            {
                assert(p_expression->right != NULL);
                struct expression* p_inner = (struct expression*)skip_parenthesis(p_expression->right);
                struct flow_true_false_branches paren_pair = flow_visit_expression(ctx, p_inner);

                /*
                    Copy the inner value to this node too: a temporary is looked up by its
                    own object, and `(b?1:2)` is a different node from `b?1:2`.
                */
                const struct flow_key_alternatives* p_inner_entry =
                flow_branch_search_up(ctx->p_current_flow_branch, &p_inner->object);
                if (p_inner_entry)
                {
                    struct flow_key_alternatives* p_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (p_entry == NULL) throw;
                    flow_alternatives_clear(&p_entry->alternatives);
                    if (flow_alternatives_append(&p_entry->alternatives, &p_inner_entry->alternatives) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                return paren_pair;
            }

            case EXPR_PRIMARY_STATEMENT_EXPRESSION:
                assert(p_expression->compound_statement != NULL);
                flow_visit_compound_statement(ctx, p_expression->compound_statement); //lint 35 assert line 6835
            break;

            case EXPR_PRIMARY_STRING_LITERAL:
            {
                /* the literal is a static const array made on demand: decay points into it */
                struct object* p_literal = flow_ctx_object_new(ctx);
                if (p_literal == NULL) throw;
                flow_make_object(ctx, &p_expression->object.type, p_literal, MAKE_STATE_ANY);

                struct flow_key_alternatives* p_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (p_entry == NULL) throw;
                flow_alternatives_clear(&p_entry->alternatives);
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_REF,
                    .value = {.p = p_literal},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                };
                if (flow_alternatives_add(&p_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            break;

            case EXPR_PRIMARY_CHAR_LITERAL:
            case EXPR_PRIMARY_NUMBER:
            case EXPR_PRIMARY_PREDEFINED_CONSTANT:
            if (!flow_set_object_signed(ctx, &p_expression->object, object_to_signed_long_long(&p_expression->object), FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
            break;

            case EXPR_PRIMARY_GENERIC:
                assert(p_expression->generic_selection != NULL);
                flow_visit_generic_selection(ctx, p_expression->generic_selection); //lint 35 assert line 6853
            break;

            case EXPR_POSTFIX_DOT:
            {
                assert(p_expression->left != NULL);
                const int member_index = p_expression->member_index;
                flow_visit_expression(ctx, p_expression->left);

                struct flow_key_alternatives* result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (result_entry == NULL) throw;
                flow_alternatives_clear(&result_entry->alternatives);

                const struct flow_key_alternatives* p_left_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, &skip_parenthesis(p_expression->left)->object); //lint 35 assert line 6859

                struct flow_branch* p_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                struct flow_branch* p_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                if (p_true == NULL || p_false == NULL)
                    throw;

                flow_tag_branch_pair(ctx, p_true, p_false);
                struct flow_arms_reached arms_reached = { 0 };

                for (int i = 0; p_left_alternatives != NULL && i < p_left_alternatives->alternatives.size; i++)
                {
                    const struct flow_alternative* p_left_alternative = p_left_alternatives->alternatives.data[i]; //lint 33

                    if (p_left_alternative->value_relation == FLOW_RELATION_EQUAL &&
                    p_left_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                    p_left_alternative->value.p != NULL)
                    {
                        struct object* p_member = object_get_member(p_left_alternative->value.p, member_index);

                        /* Seed an unseeded member on `.` access, like `->` does. */
                        flow_seed_member_default(ctx, p_member, p_expression, p_expression->first_token);

                        /* the member is on the paths of the object it belongs to: `(*p).m` with p to a or b */
                        struct flow_alternative a =
                        {
                            .value_kind = FLOW_VALUE_KIND_REF,
                            .value = {.p = p_member},
                            .value_relation = FLOW_RELATION_EQUAL,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = flow_origin_more_specific_keep_sides(ctx, ctx->p_current_flow_branch, p_left_alternative->p_origin_map),
                            .p_narrowed_from = p_left_alternative->p_narrowed_from,
                            .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }

                        if (p_member != NULL)
                        {
                            flow_narrow_target_into_arms(ctx, ctx->p_condition == p_expression ? p_expression : NULL, p_true, p_false, p_member, p_expression->first_token, &a, &arms_reached);
                        }
                    }
                }
                flow_close_arms_not_reached(&arms_reached, p_true, p_false);

                /* Narrow on the member field used as bool. */
                return (struct flow_true_false_branches)
                {
                p_true, p_false
                };
            }

            case EXPR_POSTFIX_ARROW:
            {
                assert(p_expression->left != NULL);

                flow_visit_expression(ctx, p_expression->left);

                struct marker marker = expression_to_marker(p_expression->left); //lint 35 assert line 6919
                const struct marker access_marker = expression_to_marker(p_expression);

                const struct flow_key_alternatives* p_left_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->left->object);

                struct flow_key_alternatives* result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (result_entry == NULL) throw;
                flow_alternatives_clear(&result_entry->alternatives);

                struct flow_branch* p_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                struct flow_branch* p_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                if (p_true == NULL || p_false == NULL)
                    throw;

                flow_tag_branch_pair(ctx, p_true, p_false);

                bool any_member_resolved = false;
                struct flow_arms_reached arms_reached = { 0 };

                /*
                    One report per access, with the count: a merge can leave several null
                    alternatives, or many aiming at one ended pointee. Keyed by the access
                    expression.
                */
                flow_findings_begin(ctx);

                /* a non-null pointer with no target gets its pointee here, at the access, one per entry */
                const bool can_make_pointee = type_is_pointer(&p_expression->left->object.type);
                struct object* p_left_pointee = NULL;

                for (int i = 0; p_left_alternatives != NULL && i < p_left_alternatives->alternatives.size; i++)
                {
                    if (can_make_pointee)
                    {
                        /* from here on the walk reads the owned copy: same order, so i stays */
                        p_left_alternatives = flow_pointee_resolve_at(ctx, &p_expression->left->object.type, p_left_alternatives, i, &p_left_pointee);
                        if (p_left_alternatives == NULL)
                            throw;
                    }

                    const struct flow_alternative* ptr_alt = p_left_alternatives->alternatives.data[i]; //lint 33

                    flow_record_uninitialized_operand_value(ctx, p_expression->left, ptr_alt, &marker); //lint 35 assert line 6919

                    /* Resolve LHS to concrete pointer alternatives */
                    const struct flow_key_alternatives* p_pointer_alts = NULL;
                    if (ptr_alt->value_relation == FLOW_RELATION_EQUAL &&
                    ptr_alt->value_kind == FLOW_VALUE_KIND_REF &&
                    ptr_alt->value.p != NULL)
                    {
                        p_pointer_alts = flow_branch_search_up(ctx->p_current_flow_branch, ptr_alt->value.p);
                    }
                    else if (ptr_alt->value_kind == FLOW_VALUE_KIND_PTR)
                    {
                        /* Direct pointer – treat as single-alternative */
                        p_pointer_alts = NULL;
                    }
                    else
                    {
                        continue;
                    }

                    if (p_pointer_alts != NULL)
                    {
                        /* the REF target gets one pointee for its whole entry: resolve before the sees filter, so another REF to it finds it made */
                        struct object* p_target_pointee = NULL;
                        for (int k = 0; k < p_pointer_alts->alternatives.size; k++)
                        {
                            if (can_make_pointee)
                            {
                                p_pointer_alts = flow_pointee_resolve_at(ctx, &p_expression->left->object.type, p_pointer_alts, k, &p_target_pointee);
                                if (p_pointer_alts == NULL)
                                    throw;
                            }
                            const struct flow_alternative* p_pointer_alt = p_pointer_alts->alternatives.data[k]; //lint 33
                            if (!flow_ref_sees_value(ptr_alt, p_pointer_alt))
                                continue;
                            flow_record_uninitialized_operand_value(ctx, p_expression->left, p_pointer_alt, &marker); //lint 35 assert line 6919
                            /* an unknown value (after a call) is not a pointer value: no null report */
                            if (p_pointer_alt->value_kind != FLOW_VALUE_KIND_PTR)
                            {
                                continue;
                            }
                            if (flow_arrow_member_of_value(ctx, p_expression, &marker, &access_marker, p_pointer_alt, ptr_alt, true, p_true, p_false, result_entry, &arms_reached, p_pointer_alts))
                                any_member_resolved = true;
                        }
                    }
                    else if (ptr_alt->value_kind == FLOW_VALUE_KIND_PTR &&
                             flow_arrow_member_of_value(ctx, p_expression, &marker, &access_marker, ptr_alt, NULL, p_left_alternatives->p_obj_key != &p_expression->left->object, p_true, p_false, result_entry, &arms_reached, NULL))
                    {
                        any_member_resolved = true;
                    }
                }

                flow_close_arms_not_reached(&arms_reached, p_true, p_false);

                /* a pointer member's pointee too: `q = p->next` and `p->next` share it */
                if (any_member_resolved && type_is_pointer(&p_expression->object.type))
                {
                    if (!flow_pointer_pointee_on_demand(ctx, p_expression,
                                                        flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->object)))
                    {
                        throw;
                    }
                }

                if (!any_member_resolved)
                {
                    /*
                        No object behind the member: seed from its declared type, never empty
                        (non-_Opt pointer non-null, _Opt possibly null, integer ANY).
                    */
                    struct flow_key_alternatives* e_unres = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (e_unres == NULL) throw;
                    if (e_unres != NULL && e_unres->alternatives.size == 0)
                    {
                        struct flow_alternative a =
                        {
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                        };
                        if (type_is_pointer(&p_expression->object.type))
                        {
                            a.value_kind = FLOW_VALUE_KIND_PTR;
                            a.value.p = NULL;
                            a.value_relation = !type_is_nonnull(&p_expression->object.type)
                            ? FLOW_RELATION_ANY : FLOW_RELATION_NOT_EQUAL;
                            if (flow_alternatives_add(&e_unres->alternatives, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else if (type_is_integer(&p_expression->object.type))
                        {
                            a.value_kind = type_is_signed(&p_expression->object.type)
                            ? FLOW_VALUE_KIND_SIGNED : FLOW_VALUE_KIND_UNSIGNED;
                            a.value_relation = FLOW_RELATION_ANY;
                            if (flow_alternatives_add(&e_unres->alternatives, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                    }

                    p_true = flow_narrow_map_branch(ctx, ctx->p_condition == p_expression ? p_expression : NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, &p_expression->object, true, p_expression, p_expression->first_token);
                    p_false = flow_narrow_map_branch(ctx, NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, &p_expression->object, false, p_expression, p_expression->first_token);
                    if (p_true == NULL || p_false == NULL)
                        throw;

                }

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object);
                flow_findings_end(ctx);
                return (struct flow_true_false_branches)
                {
                p_true, p_false
                };
            }

            case EXPR_POSTFIX_ARRAY:
            {
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);
                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);

                /*
                    p[k] with a known k is the object p points to, moved k elements: the
                    same object `*p` (k == 0) and `a[j + k]` (p points to a[j]) give, so a
                    write through one is read through the other.
                */
                struct flow_branch* p_pointer_true = NULL;
                struct flow_branch* p_pointer_false = NULL;
                bool pointer_element_resolved = false;
                struct flow_arms_reached pointer_arms_reached = { 0 };

                /* an array parameter is a pointer: `int a[]` is `int* a` */
                const struct expression* p_subscripted = skip_parenthesis(p_expression->left); //lint 35 assert line 7201
                const bool left_is_array_parameter =
                    type_is_array(&p_subscripted->object.type) &&
                    p_subscripted->expression_type == EXPR_PRIMARY_DECLARATOR &&
                    p_subscripted->declarator != NULL &&
                    (p_subscripted->declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER);

                /* p[i] dereferences p: the same per-value checks as *p */
                if (type_is_pointer(&p_subscripted->object.type) || left_is_array_parameter)
                {
                    /*
                        Only a constant index: a flow-derived one (`p[i]` in a loop, i == 0 on
                        the first pass) is another element on every iteration.
                    */
                    const bool index_is_known = object_has_constant_value(&p_expression->right->object); //lint 33 assert line 7200
                    const signed long long known_index = index_is_known ? object_to_signed_long_long(&p_expression->right->object) : 0;

                    /* added before the operand's entry is taken: adding can move the entries */
                    struct flow_key_alternatives* p_pointer_result_entry = NULL;
                    if (index_is_known)
                    {
                        p_pointer_result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                        if (p_pointer_result_entry == NULL) throw;
                        flow_alternatives_clear(&p_pointer_result_entry->alternatives);
                    }

                    struct marker marker = expression_to_marker(p_expression);
                    const struct flow_key_alternatives* p_left_alternatives =
                        flow_branch_search_up(ctx->p_current_flow_branch, &skip_parenthesis(p_expression->left)->object); //lint 35 assert line 7201

                    flow_findings_begin(ctx);
                    for (int i = 0; p_left_alternatives != NULL && i < p_left_alternatives->alternatives.size; i++)
                    {
                        const struct flow_alternative* p_left_alt = p_left_alternatives->alternatives.data[i]; //lint 33
                        if (p_left_alt->value_kind != FLOW_VALUE_KIND_REF || p_left_alt->value.p == NULL)
                            continue;

                        const struct flow_key_alternatives* p_values =
                            flow_branch_search_up(ctx->p_current_flow_branch, p_left_alt->value.p);
                        for (int j = 0; p_values != NULL && j < p_values->alternatives.size; j++)
                        {
                            const struct flow_alternative* p_value = p_values->alternatives.data[j]; //lint 33
                            if (!flow_ref_sees_value(p_left_alt, p_value))
                            {
                                continue;
                            }
                            /* an array parameter is here only to find its element: it has no null check */
                            if (!left_is_array_parameter)
                            {
                                flow_check_dereferenced_value(ctx, p_expression, p_value, p_left_alt->p_origin_map, &marker, p_values);
                            }

                            if (p_pointer_result_entry != NULL &&
                                p_value->value_kind == FLOW_VALUE_KIND_PTR &&
                                p_value->value.p != NULL)
                            {
                                size_t base_index = 0;
                                const struct object* p_base_array = object_get_array_of_element(p_value->value.p, &base_index);
                                const struct object* p_element = NULL;
                                if (p_base_array != NULL)
                                {
                                    const long long position = (long long)base_index + known_index;
                                    if (position >= 0)
                                    {
                                        p_element = flow_array_element(ctx, (struct object*)p_base_array, (size_t)position);
                                    }
                                }
                                else if (known_index == 0)
                                {
                                    /* not an element of a known array: only p[0] is the pointee */
                                    p_element = p_value->value.p;
                                }

                                if (p_element != NULL)
                                {
                                    if (p_pointer_true == NULL || p_pointer_false == NULL)
                                    {
                                        p_pointer_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                                        p_pointer_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                                        if (p_pointer_true == NULL || p_pointer_false == NULL)
                                            throw;
                                        flow_tag_branch_pair(ctx, p_pointer_true, p_pointer_false);
                                    }

                                    /* the origin of the pointer value keeps the element on its path, as in `*p` */
                                    struct flow_alternative a =
                                    {
                                        .value_kind = FLOW_VALUE_KIND_REF,
                                        .value = {.p = p_element},
                                        .value_relation = FLOW_RELATION_EQUAL,
                                        .imaginary = FLOW_IMAGINARY_NONE,
                                        .p_origin_map = p_value->p_origin_map,
                                        .p_origin_token = p_expression->first_token
                                    };
                                    if (flow_alternatives_add(&p_pointer_result_entry->alternatives, &a) != 0)
                                    {
                                        flow_stop_out_of_memory(ctx);
                                    }

                                    flow_narrow_target_into_arms(ctx, ctx->p_condition == p_expression ? p_expression : NULL, p_pointer_true, p_pointer_false, p_element, p_expression->first_token, &a, &pointer_arms_reached);
                                    pointer_element_resolved = true;
                                }
                            }

                            if (left_is_array_parameter)
                            {
                                continue;
                            }

                            /* p points to a[k]: p[i] is a[k + i] */
                            size_t element_index = 0;
                            const struct object* p_array =
                                !ctx->expression_is_not_evaluated &&
                                p_value->value_kind == FLOW_VALUE_KIND_PTR &&
                                p_value->value.p != NULL ?
                                object_get_array_of_element(p_value->value.p, &element_index) : NULL;
                            if (p_array == NULL || p_array->type.array_num_elements == 0)
                            {
                                continue;
                            }
                            const long long array_size = (long long)p_array->type.array_num_elements;

                            if (object_has_constant_value(&p_expression->right->object)) //lint 33 assert line 7200
                            {
                                const long long index = object_to_signed_long_long(&p_expression->right->object);
                                const long long position = (long long)element_index + index;
                                if (position >= array_size || position < 0)
                                {
                                    flow_finding_record(ctx, &p_expression->object, W_FLOW_OUT_OF_BOUNDS, &marker,
                                                        p_value, p_value->p_origin_map,
                                                        position < 0 ? "pointer index is before the start of the array" :
                                                                       "pointer index is past the end of the array");
                                }
                                continue;
                            }

                            /* each index value on its own path */
                            const struct flow_key_alternatives* p_index_alternatives =
                                flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 7200
                            for (int k = 0; p_index_alternatives != NULL && k < p_index_alternatives->alternatives.size; k++)
                            {
                                const struct flow_alternative* p_index_alt = p_index_alternatives->alternatives.data[k]; //lint 33
                                const bool index_is_ref = p_index_alt->value_kind == FLOW_VALUE_KIND_REF && p_index_alt->value.p != NULL;
                                const struct flow_key_alternatives* p_index_values = index_is_ref ?
                                    flow_branch_search_up(ctx->p_current_flow_branch, p_index_alt->value.p) : NULL;
                                const int index_values_size = index_is_ref ? (p_index_values ? p_index_values->alternatives.size : 0) : 1;

                                for (int m = 0; m < index_values_size; m++)
                                {
                                    const struct flow_alternative* p_index_value = index_is_ref ? p_index_values->alternatives.data[m] : p_index_alt; //lint 33
                                    if (index_is_ref && !flow_ref_sees_value(p_index_alt, p_index_value))
                                    {
                                        continue;
                                    }
                                    long long index_lo = 0, index_hi = 0;
                                    if (!flow_alt_to_interval(p_index_value, &index_lo, &index_hi))
                                    {
                                        continue;
                                    }
                                    if ((long long)element_index + index_lo >= array_size)
                                    {
                                        flow_finding_record(ctx, &p_expression->object, W_FLOW_OUT_OF_BOUNDS, &marker,
                                                            p_index_value, p_index_value->p_origin_map,
                                                            "pointer index is past the end of the array");
                                    }
                                    else if ((long long)element_index + index_hi < 0)
                                    {
                                        flow_finding_record(ctx, &p_expression->object, W_FLOW_OUT_OF_BOUNDS, &marker,
                                                            p_index_value, p_index_value->p_origin_map,
                                                            "pointer index is before the start of the array");
                                    }
                                }
                            }
                        }
                    }
                    flow_findings_end(ctx);
                }

                /*
                    Bounds check for a flow-derived index (constants are checked by the
                    parser). Warn only when the whole interval is out of bounds.
                */
                {
                    const struct type* p_arr_type = &skip_parenthesis(p_expression->left)->object.type; //lint 35 assert line 7201
                    if (!ctx->expression_is_not_evaluated &&
                    type_is_array(p_arr_type) &&
                    p_arr_type->array_num_elements > 0 &&
                    !object_has_constant_value(&p_expression->right->object)) //lint 33 assert line 7200
                    {
                        const long long array_num_elements = (long long)p_arr_type->array_num_elements;
                        const struct flow_key_alternatives* idx_alts =
                        flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->right->object);
                        struct marker idx_marker = expression_to_marker(p_expression);
                        bool warned = false;
                        for (int i = 0; !warned && idx_alts != NULL && i < idx_alts->alternatives.size; i++)
                        {
                            const struct flow_alternative* idx = idx_alts->alternatives.data[i]; //lint 33

                            /*
                                The index expression usually resolves to a REF to the
                                variable object; follow it to the value alternatives.
                            */
                            const struct flow_key_alternatives* value_alts = NULL;
                            if (idx->value_kind == FLOW_VALUE_KIND_REF && idx->value.p != NULL)
                                value_alts = flow_branch_search_up(ctx->p_current_flow_branch, idx->value.p);

                            const struct flow_alternative* vlist_one = idx;
                            int vcount = 1;
                            /*
                                data is now an array of OWNED POINTERS, not an inline
                                array of structs -- this is itself already the
                                element pointer type, so vlist_many[j] below needs
                                no '&'.
                            */
                            struct flow_alternative* _Owner const* vlist_many = NULL;
                            if (value_alts != NULL)
                            {
                                vlist_many = value_alts->alternatives.data;
                                vcount = value_alts->alternatives.size;
                            }

                            for (int j = 0; !warned && j < vcount; j++)
                            {
                                const struct flow_alternative* v = vlist_many ? vlist_many[j] : vlist_one;
                                if (vlist_many != NULL && !flow_ref_sees_value(idx, v))
                                {
                                    continue;
                                }
                                long long lo = 0, hi = 0;
                                if (!flow_alt_to_interval(v, &lo, &hi))
                                    continue;
                                if (lo >= array_num_elements)
                                {
                                    diagnostic(W_FLOW_OUT_OF_BOUNDS, ctx->ctx, NULL, &idx_marker,
                                           "array index is past the end of the array (size %lld)", array_num_elements);
                                    warned = true;
                                }
                                else if (hi < 0)
                                {
                                    diagnostic(W_FLOW_OUT_OF_BOUNDS, ctx->ctx, NULL, &idx_marker,
                                           "array index is negative");
                                    warned = true;
                                }
                            }
                        }
                    }
                }

                if (pointer_element_resolved && p_pointer_true != NULL && p_pointer_false != NULL)
                {
                    flow_close_arms_not_reached(&pointer_arms_reached, p_pointer_true, p_pointer_false);
                    /* the destination of a write keeps its operand for flow_invalidate_unknown_index_write */
                    if (ctx->p_subscript_being_written != p_expression)
                    {
                        flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 7201
                    }
                    flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 7200
                    return (struct flow_true_false_branches)
                    {
                        p_pointer_true, p_pointer_false
                    };
                }

                /*
                    Constant index: REF to the element object, so element values are
                    tracked (as EXPR_POSTFIX_DOT). Otherwise narrow this expression's own
                    object.
                */
                if (object_has_known_value(&p_expression->right->object)) //lint 33 assert line 7200
                {
                    const signed long long index = object_to_signed_long_long(&p_expression->right->object);

                    struct flow_key_alternatives* result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (result_entry == NULL) throw;
                    flow_alternatives_clear(&result_entry->alternatives);

                    const struct flow_key_alternatives* p_left_alternatives =
                    flow_branch_search_up(ctx->p_current_flow_branch, &skip_parenthesis(p_expression->left)->object); //lint 35 assert line 7201

                    struct flow_branch* p_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                    struct flow_branch* p_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                    if (p_true == NULL || p_false == NULL)
                        throw;

                    flow_tag_branch_pair(ctx, p_true, p_false);

                    bool any_resolved = false;
                    struct flow_arms_reached arms_reached = { 0 };
                    for (int i = 0; index >= 0 && p_left_alternatives != NULL && i < p_left_alternatives->alternatives.size; i++)
                    {
                        const struct flow_alternative* p_left_alternative = p_left_alternatives->alternatives.data[i]; //lint 33

                        if (p_left_alternative->value_relation == FLOW_RELATION_EQUAL &&
                        p_left_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                        p_left_alternative->value.p != NULL)
                        {
                            flow_make_lazy_array(ctx, (struct object*)p_left_alternative->value.p, p_expression->first_token);

                            struct object* p_element = flow_array_element(ctx, (struct object*)p_left_alternative->value.p, (size_t)index);
                            if (p_element == NULL)
                                continue;

                            struct flow_alternative a =
                            {
                                .value_kind = FLOW_VALUE_KIND_REF,
                                .value = {.p = p_element},
                                .value_relation = FLOW_RELATION_EQUAL,
                                .imaginary = FLOW_IMAGINARY_NONE,
                                .p_origin_map = flow_origin_more_specific_keep_sides(ctx, ctx->p_current_flow_branch, p_left_alternative->p_origin_map),
                                .p_origin_token = p_expression->first_token
                            };
                            if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }

                            flow_narrow_target_into_arms(ctx, ctx->p_condition == p_expression ? p_expression : NULL, p_true, p_false, p_element, p_expression->first_token, &a, &arms_reached);
                            any_resolved = true;
                        }
                    }

                    /* the destination of a write keeps its operand for flow_invalidate_unknown_index_write */
                    if (ctx->p_subscript_being_written != p_expression)
                    {
                        flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 7201
                    }
                    flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 7200

                    if (any_resolved)
                    {
                        flow_close_arms_not_reached(&arms_reached, p_true, p_false);
                        return (struct flow_true_false_branches)
                        {
                    p_true, p_false
                        };
                    }

                    /*
                        Nothing resolved (unknown array, out-of-range, etc.): fall through
                        to plain narrowing on this expression's object.
                    */
                }

                /*
                    Seed an unresolved subscript as ANY, never empty: an empty operand folds
                    `v[i] == c` to always true.
                */
                if (type_is_integer(&p_expression->object.type))
                {
                    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (e == NULL) throw;
                    if (e->alternatives.size == 0)
                    {
                        struct flow_alternative a =
                        {
                            .value_kind = type_is_signed(&p_expression->object.type)
                                          ? FLOW_VALUE_KIND_SIGNED : FLOW_VALUE_KIND_UNSIGNED,
                            .value_relation = FLOW_RELATION_ANY,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = ctx->p_current_flow_branch,
                            .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&e->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }
                else if (type_is_pointer(&p_expression->object.type) &&
                 type_is_nonnull(&p_expression->object.type))
                {
                    /*
                        An unresolved element of a non-_Opt pointer array is non-null
                        (`argv[i]`).
                    */
                    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (e == NULL) throw;
                    if (e->alternatives.size == 0)
                    {
                        struct flow_alternative a =
                        {
                            .value_kind = FLOW_VALUE_KIND_PTR,
                            .value = {.p = NULL},
                            .value_relation = FLOW_RELATION_NOT_EQUAL,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = ctx->p_current_flow_branch,
                            .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&e->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }

                /* Array element used as bool (unknown index or unresolved). */
                const struct object* p_obj = &p_expression->object;
                struct flow_branch* p_true = flow_narrow_map_branch(ctx, ctx->p_condition == p_expression ? p_expression : NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, p_obj, true, p_expression, p_expression->first_token);
                struct flow_branch* p_false = flow_narrow_map_branch(ctx, NULL, &ctx->flow_branch_arena, ctx->p_current_flow_branch, p_obj, false, p_expression, p_expression->first_token);
                if (p_true == NULL || p_false == NULL)
                    throw;

                flow_tag_branch_pair(ctx, p_true, p_false);
                if (ctx->p_subscript_being_written != p_expression)
                {
                    flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object);
                }
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
                return (struct flow_true_false_branches)
                {
                p_true, p_false
                };
            }

            case EXPR_POSTFIX_FUNCTION_CALL:
            {
                assert(p_expression->left != NULL);

                flow_visit_expression(ctx, p_expression->left);

                /* fp() with a nullable function pointer */
                if (type_is_pointer(&p_expression->left->object.type) && !ctx->expression_is_not_evaluated)
                {
                    struct marker marker = expression_to_marker(p_expression->left); //lint 35 assert line 7437
                    const struct flow_key_alternatives* p_callee = flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->left->object);
                    flow_findings_begin(ctx);
                    for (int i = 0; p_callee != NULL && i < p_callee->alternatives.size; i++)
                    {
                        const struct flow_alternative* p_ref = p_callee->alternatives.data[i]; //lint 33
                        const struct flow_key_alternatives* p_values = p_ref->value_kind == FLOW_VALUE_KIND_REF && p_ref->value.p != NULL ?
                            flow_branch_search_up(ctx->p_current_flow_branch, p_ref->value.p) : NULL;
                        for (int j = 0; p_values != NULL && j < p_values->alternatives.size; j++)
                        {
                            const struct flow_alternative* p_alt = p_values->alternatives.data[j]; //lint 33
                            if (!flow_ref_sees_value(p_ref, p_alt))
                            {
                                continue;
                            }
                            if (ctx->ctx->options.enable_cake_contracts && /* null dereference is reported only with safety */
                                flow_alternative_can_be_zero(p_alt) &&
                                (p_alt->value_relation != FLOW_RELATION_ANY ||
                                 !type_is_nonnull(&p_expression->left->object.type)) &&
                                flow_value_on_path(p_alt, ctx->p_current_flow_branch))
                            {
                                struct osstream name_ss = { 0 };
                                flow_expression_to_string(p_expression->left, &name_ss); //lint 35 assert line 7437
                                struct osstream ss = { 0 };
                                ss_fprintf(&ss, "possible null pointer dereference '%s'", name_ss.c_str ? name_ss.c_str : "");
                                /* the REF to the callee, or its value, may be on a same-object side */
                                const struct flow_branch* p_path =
                                    flow_same_object_side_of(ctx, p_alt->p_origin_map) != NULL ? p_alt->p_origin_map :
                                    flow_same_object_side_of(ctx, p_ref->p_origin_map) != NULL ? p_ref->p_origin_map : p_alt->p_origin_map;
                                flow_finding_record(ctx, &p_expression->left->object, W_FLOW_NULL_DEREFERENCE, &marker,
                                                    p_alt, p_path, ss.c_str ? ss.c_str : "");
                                ss_close(&ss);
                                ss_close(&name_ss);
                            }
                        }
                    }
                    flow_findings_end(ctx);
                }

                const int first_argument_record = ctx->restrict_arguments_count;
                struct flow_branch* p_assert_scratch =
                    flow_visit_function_arguments(ctx, &p_expression->left->object.type, &p_expression->argument_expression_list); //lint 33 assert line 7437

                const struct type* p_ret_type = &p_expression->object.type;
                const struct token* p_call_token = p_expression->first_token;
                /*
                    `_Clear` in RETURN position means the returned pointee is all-zero
                    (calloc) -- the return-side reading of the same qualifier that, on a
                    parameter, means "the callee zeroes the pointee".
                */
                const bool ret_zero = type_is_pointer(p_ret_type) &&
                type_is_pointed_clear(p_ret_type);
                const bool ret_uninit = type_is_pointer(p_ret_type) &&
                type_is_pointed_uninit(p_ret_type);

                if (ctx->ctx->options.enable_cake_contracts && type_is_pointer(p_ret_type)) /* without contracts the code has no annotations: assume nothing */
                {
                    /* p = new_opt() for a result that can be null (_Opt or no annotation), else (_Notnull) p = new(): non-null, with a concrete pointee so free/use-after-free can track it */
                    const bool is_opt = !type_is_nonnull(p_ret_type);
                    struct flow_key_alternatives* p_result_alternatives = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (p_result_alternatives == NULL) throw;

                    struct object* p_pointed = NULL;
                    struct flow_branch* p_nonnull_map = NULL;
                    struct type pointed_type = type_remove_pointer(p_ret_type);
                    struct osstream call_ss = { 0 };
                    if (is_opt)
                    {
                        flow_expression_to_string(p_expression, &call_ss);
                    }
                    const bool seeded = flow_seed_pointer_new(ctx, p_result_alternatives, &pointed_type, MAKE_STATE_ANY,
                                                              is_opt,
                                                              call_ss.c_str, p_call_token, &p_pointed, &p_nonnull_map);
                    ss_close(&call_ss);
                    type_destroy(&pointed_type);
                    if (!seeded) throw;

                    if (p_pointed != NULL)
                    {
                        /* the pointee is seeded on the live path: `*f()` of a `T**` result is nullable unless _Notnull */
                        struct osstream call_name_ss = { 0 };
                        flow_expression_to_string(p_expression, &call_name_ss);
                        struct osstream pointee_ss = { 0 };
                        ss_fprintf(&pointee_ss, "*%s", call_name_ss.c_str ? call_name_ss.c_str : "");
                        ss_close(&call_name_ss);
                        flow_parameter_object_init_r(ctx, p_pointed, &p_pointed->type, pointee_ss.c_str, p_call_token, 1, false);
                        ss_close(&pointee_ss);
                        /*
                            Return-type contract on the pointee: _Clear (calloc) seeds members 0,
                            _Uninitialized (malloc) indeterminate. The qualifier may be on the
                            pointer or the pointee.
                        */
                        if (ret_zero)
                        {
                            if (flow_branch_set_object_zero(ctx->p_current_flow_branch, p_pointed, p_call_token) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else if (ret_uninit)
                        {
                            if (flow_branch_set_object_uninitialized(ctx->p_current_flow_branch, p_pointed, p_call_token) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                    }

                    flow_call_result_same_objects(ctx, p_result_alternatives, p_expression, first_argument_record);
                }
                else if (!type_is_void(p_ret_type))
                {
                    /*
                        A call's return value is fully initialized: seed it like a parameter
                        (ANY / non-null, recursively).
                    */
                    /*
                        flow_parameter_object_init takes non-const but only reads .members and
                        writes the flow map; cast away const here.
                    */
                    struct osstream call_ss = { 0 };
                    flow_expression_to_string(p_expression, &call_ss);
                    flow_parameter_object_init(ctx, &p_expression->object, p_ret_type, call_ss.c_str, p_call_token);
                    ss_close(&call_ss);
                }
                if (p_assert_scratch)
                {
                    const struct param_list* p_called_params = type_get_func_or_func_ptr_params(&p_expression->left->object.type);
                    flow_check_function_compile_asserts(ctx, p_assert_scratch, p_called_params->p_function_declarator, p_expression, false); //lint 120
                    flow_assume_result_compile_asserts(ctx, p_assert_scratch, p_called_params->p_function_declarator, p_expression); //lint 120
                }
                ctx->restrict_arguments_count = first_argument_record;
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 7437

                /* a call to a noreturn function ends the path */
                if ((p_expression->object.type.attributes_flags & STD_ATTRIBUTE_NORETURN) &&
                    ctx->p_current_flow_branch != NULL)
                {
                    ctx->p_current_flow_branch->is_unreachable = true;
                }
            }
            break;

            case EXPR_POSTFIX_FUNCTION_LITERAL:
            {
                assert(p_expression->compound_statement != NULL);

                /* same analysis as a function definition: see flow_visit_function_body */
                const struct direct_declarator* p_innermost_direct_declarator =
                    p_expression->type_name && p_expression->type_name->abstract_declarator ?
                    get_innermost_direct_declarator(p_expression->type_name->abstract_declarator->direct_declarator) :
                    NULL;

                flow_visit_function_body(ctx,
                                         p_innermost_direct_declarator ? p_innermost_direct_declarator->function_declarator : NULL,
                                         p_expression->compound_statement,
                                         &p_expression->object.type,
                                         p_expression->type_name ? p_expression->type_name->abstract_declarator : NULL,
                                         NULL);
                break;
            }

            case EXPR_POSTFIX_COMPOUND_LITERAL:
            {
                assert(p_expression->left == NULL);
                assert(p_expression->right == NULL);
                assert(p_expression->type_name != NULL);
                assert(p_expression->braced_initializer != NULL);

                /* const struct object* p_agg = &p_expression->object; */
                const struct token* p_token = p_expression->first_token;

                /* 1. Evaluate all RHS expressions. */
                flow_visit_bracket_initializer_list(ctx, p_expression->braced_initializer); //lint 35 assert line 7695

                /*
                    A compound literal's own object is seeded like a declarator
                    (flow_object_init + flow_seed_aggregate_from_init_exprs), so
                    `x = (struct X){0};` keeps per-member zero/constant info.
                */
                flow_object_init(ctx, &p_expression->object, p_token);
                flow_seed_aggregate_from_init_exprs(ctx, &p_expression->object);
                break;
            }

            case EXPR_UNARY_STATIC_ASSERTION:
                assert(p_expression->static_assertion);
                flow_visit_static_assertion(ctx, p_expression->static_assertion); //lint 35 assert line 7714
            break;

            case EXPR_UNARY_ALIGNOF_EXPRESSION:
            {
                assert(p_expression->right);
                const bool t2 = ctx->expression_is_not_evaluated;
                ctx->expression_is_not_evaluated = true;
                flow_visit_expression(ctx, p_expression->right);
                ctx->expression_is_not_evaluated = t2;
                flow_seed_constant_result(ctx, p_expression);
                break;
            }

            case EXPR_UNARY_ALIGNOF_TYPE:
                flow_seed_constant_result(ctx, p_expression);
            break;

            case EXPR_UNARY_ASSERT:
                /* _Assert(expr) assumes nothing: both arms continue. */
                if (p_expression->right)
                {
                    flow_visit_expression(ctx, p_expression->right);
                }
            break;

            case EXPR_UNARY_SIZEOF_EXPRESSION:
            {
                assert(p_expression->right);

                const bool t2 = ctx->expression_is_not_evaluated;
                ctx->expression_is_not_evaluated = true;
                flow_visit_expression(ctx, p_expression->right);
                ctx->expression_is_not_evaluated = t2;
                flow_seed_constant_result(ctx, p_expression);
                break;
            }

            case EXPR_UNARY_NEG:
            case EXPR_UNARY_PLUS:
                assert(p_expression->right != NULL);
                /*
                * Visit the child first so that any sub-expression (e.g. -(a + b))
                * is fully evaluated and its constant value — if any — is propagated
                * into p_expression->right->object before we inspect it.
                */
                flow_visit_expression(ctx, p_expression->right);
                if (object_has_constant_value(&p_expression->right->object))
                {
                    const long long rv = object_to_signed_long_long(&p_expression->right->object);
                    const long long result = (p_expression->expression_type == EXPR_UNARY_NEG) ? -rv : rv;
                    if (!flow_set_object_signed(ctx, &p_expression->object, result, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                }
                else
                {
                    if (!flow_seed_unary_value(ctx, p_expression)) throw;
                }
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 7755
            break;

            case EXPR_UNARY_NOT:
            {
                assert(p_expression->right != NULL);

                /*
                * Visit the child first so that any sub-expression is fully evaluated
                * and its constant value — if any — is propagated into
                * p_expression->right->object before we inspect it.
                */
                struct flow_true_false_branches child = flow_visit_condition(ctx, p_expression->right); //lint 35 assert line 7864

                if (object_has_constant_value(&p_expression->right->object)) //lint 33 assert line 7864
                {
                    /* Both sub-expression and its value are now known: fold directly. */
                    const long long rv = object_to_signed_long_long(&p_expression->right->object); //lint 33 assert line 7864
                    const long long result = rv ? 0 : 1;
                    if (!flow_set_object_signed(ctx, &p_expression->object, result, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 7864
                    if (result != 0)
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_NOT_DEAD_FALSE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        ctx->p_current_flow_branch, p_dead
                        };
                    }
                    else
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_NOT_DEAD_TRUE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        p_dead, ctx->p_current_flow_branch
                        };
                    }
                }

                /*
                    Seed the NOT result's OWN value: `!x` yields a boolean (0 or 1) and is
                    always INITIALIZED. Without this, `bool c = !x;` (non-constant x) left
                    c with no value and c was wrongly reported "possibly uninitialized".
                */
                if (!flow_seed_unary_value(ctx, p_expression)) throw;

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
                /* NOT swaps the two branches. */
                return (struct flow_true_false_branches)
                {
                child.p_false, child.p_true
                };
            }

            case EXPR_CHECKED:
            {
                assert(p_expression->left != NULL);
                struct flow_true_false_branches checked_pair = flow_visit_expression(ctx, p_expression->left);
                flow_exit_block_visit_defer_list(ctx, &p_expression->defer_list, p_expression->first_token);
                flow_defer_list_set_end_of_lifetime(ctx, &p_expression->defer_list, p_expression->first_token);
                return checked_pair;
            }

            case EXPR_UNARY_SIZEOF_TYPE:
            case EXPR_UNARY_COUNTOF:
                /*
                    Constant when the parser folded it. For a VLA `sizeof` the parser
                    has no constant value, so this seeds nothing and it stays unknown.
                */
                flow_seed_constant_result(ctx, p_expression);
            break;

            case EXPR_UNARY_INCREMENT:
            case EXPR_UNARY_DECREMENT:
            case EXPR_POSTFIX_INCREMENT:
            case EXPR_POSTFIX_DECREMENT:
            {
                struct expression* p_operand = NULL;

                if (p_expression->expression_type == EXPR_UNARY_INCREMENT ||
                p_expression->expression_type == EXPR_UNARY_DECREMENT)
                {
                    assert(p_expression->right != NULL);
                    p_operand = p_expression->right;
                }
                else /* postfix */
                {
                    assert(p_expression->left != NULL);
                    p_operand = p_expression->left;
                }

                /* Evaluate the operand first. */
                /* keep the destination subscript's operand for flow_invalidate_unknown_index_write */
                const struct expression* p_previous_subscript_being_written = ctx->p_subscript_being_written;
                ctx->p_subscript_being_written = skip_parenthesis(p_operand); //lint 35 assert line 7947, 7952
                flow_visit_expression(ctx, p_operand);
                ctx->p_subscript_being_written = p_previous_subscript_being_written;

                /* ++v[i] / v[i]-- with an unknown i: no element of v keeps its value. */
                flow_invalidate_unknown_index_write(ctx, p_operand);

                bool is_postfix = (p_expression->expression_type == EXPR_POSTFIX_INCREMENT ||
                           p_expression->expression_type == EXPR_POSTFIX_DECREMENT);
                bool is_increment = (p_expression->expression_type == EXPR_UNARY_INCREMENT ||
                             p_expression->expression_type == EXPR_POSTFIX_INCREMENT);

                /*
                    ++/-- on an _Owner pointer loses the address to free: an error.
                    All four forms land here.
                */
                if (type_is_owner(&p_operand->object.type))
                {
                    diagnostic(is_increment
                       ? C_ERROR_FLOW_OPERATOR_INCREMENT_CANNOT_BE_USED_IN_OWNER
                       : C_ERROR_FLOW_OPERATOR_DECREMENT_CANNOT_BE_USED_IN_OWNER,
                       ctx->ctx,
                       p_operand->first_token, NULL,
                       is_increment
                       ? "operator '++' cannot be used on _Owner pointers"
                       : "operator '--' cannot be used on _Owner pointers");
                }

                /* Resolve the operand's object to its actual alternatives. */
                const struct object* p_obj = &p_operand->object;
                const struct flow_key_alternatives* p_entry =
                flow_branch_search_up(ctx->p_current_flow_branch, p_obj);
                if (p_entry == NULL)
                {
                    if (!flow_set_object_signed(ctx, p_obj, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token)) throw;
                    if (!flow_set_object_signed(ctx, &p_expression->object, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token)) throw;
                    break;
                }

                /*
                    Advance every object the operand may name (REF alternatives, e.g.
                    `(*p)++`), each tagged with its reference's branch.
                */
                struct flow_alternatives new_result_alts = { 0 };
                bool advanced_any = false;
                const struct marker operand_marker = expression_to_marker(p_operand); //lint 35 assert line 7947, 7952
                flow_findings_begin(ctx);

                for (int ri = 0; ri < p_entry->alternatives.size; ri++)
                {
                    const struct flow_alternative* ref = p_entry->alternatives.data[ri]; //lint 33
                    if (ref->value_kind != FLOW_VALUE_KIND_REF || ref->value.p == NULL)
                        continue;
                    advanced_any = true;

                    const struct object* p_actual_obj = ref->value.p;
                    const struct flow_key_alternatives* p_resolved =
                    flow_branch_search_up(ctx->p_current_flow_branch, p_actual_obj);
                    struct flow_alternatives new_var_alts = { 0 };
                    int n = p_resolved ? p_resolved->alternatives.size : 0;

                    if (n == 0)
                    {
                        struct flow_alternative a = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = ANY_VALUE}, .value_relation = FLOW_RELATION_ANY, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = ref->p_origin_map, .p_origin_token = p_expression->first_token };
                        if (flow_alternatives_add(&new_var_alts, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                        if (flow_alternatives_add(&new_result_alts, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }

                    for (int i = 0; p_resolved != NULL && i < n; i++)
                    {
                        const struct flow_alternative* alt = p_resolved->alternatives.data[i]; //lint 33
                        if (!flow_ref_sees_value(ref, alt))
                        {
                            /* a value on another path of the REF keeps its value */
                            if (flow_alternatives_add(&new_var_alts, alt) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            continue;
                        }
                        flow_record_uninitialized_operand_value(ctx, p_operand, alt, &operand_marker); //lint 35 assert line 7947, 7952
                        const struct flow_branch* org = flow_origin_more_specific(alt->p_origin_map, ref->p_origin_map);

                        if (alt->value_relation == FLOW_RELATION_EQUAL &&
                         (alt->value_kind == FLOW_VALUE_KIND_SIGNED || alt->value_kind == FLOW_VALUE_KIND_UNSIGNED))
                        {
                            long long old = (alt->value_kind == FLOW_VALUE_KIND_SIGNED) ? alt->value.i : (long long)alt->value.u;
                            long long new_val = is_increment ? old + 1 : old - 1;
                            if (type_is_unsigned_integer(&p_operand->object.type))
                            {
                                new_val = flow_cast_integer_value(ctx, new_val, &p_operand->object.type); /* UINT_MAX + 1 is 0 */
                            }
                            struct flow_alternative av = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = new_val}, .value_relation = FLOW_RELATION_EQUAL, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = org, .p_origin_token = p_expression->first_token };
                            if (flow_alternatives_add(&new_var_alts, &av) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            long long result_val = is_postfix ? old : new_val;
                            struct flow_alternative ar = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = result_val}, .value_relation = FLOW_RELATION_EQUAL, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = org, .p_origin_token = p_expression->first_token };
                            if (flow_alternatives_add(&new_result_alts, &ar) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else if (alt->value_kind == FLOW_VALUE_KIND_PTR)
                        {
                            /*
                                Advancing a pointer keeps it non-null but moves it to another element:
                                repoint to a fresh ANY pointee, so facts about the old element (`*p == c`)
                                are dropped. A copy taken before the increment keeps the old pointee.
                            */
                            struct flow_alternative a = *alt;
                            size_t element_index = 0;
                            const struct object* p_array = alt->value.p != NULL ?
                                object_get_array_of_element(alt->value.p, &element_index) : NULL;
                            if (p_array != NULL)
                            {
                                /* a[j]++ is a[j + 1]; outside the array the target is unknown */
                                const long long new_index = (long long)element_index + (is_increment ? 1 : -1);
                                if (!ctx->expression_is_not_evaluated &&
                                    (new_index < 0 || new_index > (long long)p_array->type.array_num_elements))
                                {
                                    /* a + N (one past the end) is valid; beyond it, undefined behavior */
                                    flow_finding_record(ctx, &p_expression->object, W_FLOW_OUT_OF_BOUNDS, &operand_marker,
                                                        alt, alt->p_origin_map,
                                                        new_index < 0 ? "pointer arithmetic goes before the start of the array" :
                                                                        "pointer arithmetic goes past the end of the array");
                                }
                                struct object* p_new_element =
                                    new_index >= 0 && new_index < (long long)p_array->type.array_num_elements ?
                                    flow_array_element(ctx, (struct object*)p_array, (size_t)new_index) : NULL;
                                a.value.p = p_new_element;
                                a.value_relation = p_new_element != NULL ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL;
                                a.p_origin_token = p_expression->first_token;
                            }
                            else if (alt->value_relation == FLOW_RELATION_EQUAL &&
                            alt->value.p != NULL &&
                            type_is_pointer(&p_operand->object.type)) //lint 33 assert line 7947, 7952
                            {
                                struct object* p_fresh = flow_ctx_object_new(ctx);
                                if (p_fresh != NULL)
                                {
                                    struct type pointed_type = type_remove_pointer(&p_operand->object.type); //lint 33 assert line 7947, 7952
                                    flow_make_object(ctx, &pointed_type, p_fresh, MAKE_STATE_ANY);
                                    type_destroy(&pointed_type);
                                    a.value.p = p_fresh;
                                }
                                else
                                {
                                    /*
                                        Can't allocate a fresh pointee: fall back to a
                                        generic non-null pointer (drops the stale value
                                        without inventing a bogus one).
                                    */
                                    a.value.p = NULL;
                                    a.value_relation = FLOW_RELATION_NOT_EQUAL;
                                }
                            }
                            if (flow_alternatives_add(&new_var_alts, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            /* p++ yields the old pointer */
                            if (flow_alternatives_add(&new_result_alts, is_postfix ? alt : &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else if (type_is_pointer(&p_operand->object.type)) //lint 33 assert line 7947, 7952
                        {
                            /*
                                ANY pointer (not PTR-kind): decided by static type, like `p + n`.
                                null + 1 is UB, so the result is non-null, unknown target.
                            */
                            struct flow_alternative a =
                            {
                                .value_kind = FLOW_VALUE_KIND_PTR,
                                .value = {.p = NULL},
                                .value_relation = FLOW_RELATION_NOT_EQUAL,
                                .imaginary = FLOW_IMAGINARY_NONE,
                                .p_origin_map = org,
                                .p_origin_token = p_expression->first_token
                            };
                            if (flow_alternatives_add(&new_var_alts, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            if (flow_alternatives_add(&new_result_alts, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else if (alt->value_kind == FLOW_VALUE_KIND_SIGNED &&
                                 alt->imaginary == FLOW_IMAGINARY_NONE &&
                                 (alt->value_relation == FLOW_RELATION_NOT_EQUAL ||
                                  alt->value_relation == FLOW_RELATION_GREATER ||
                                  alt->value_relation == FLOW_RELATION_GREATER_EQUAL ||
                                  alt->value_relation == FLOW_RELATION_LESS ||
                                  alt->value_relation == FLOW_RELATION_LESS_EQUAL) &&
                                 type_is_signed_integer(&p_operand->object.type)) //lint 33 assert line 7947, 7952
                        {
                            /* signed overflow is UB, so `k >= c` becomes `k >= c+1` after ++ */
                            struct flow_alternative av = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = is_increment ? alt->value.i + 1 : alt->value.i - 1}, .value_relation = alt->value_relation, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = org, .p_origin_token = p_expression->first_token };
                            if (flow_alternatives_add(&new_var_alts, &av) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            struct flow_alternative ar = is_postfix ? *alt : av;
                            ar.p_origin_map = org;
                            ar.p_origin_token = p_expression->first_token;
                            if (flow_alternatives_add(&new_result_alts, &ar) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                        else
                        {
                            struct flow_alternative a = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = ANY_VALUE}, .value_relation = FLOW_RELATION_ANY, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = org, .p_origin_token = p_expression->first_token };
                            if (flow_alternatives_add(&new_var_alts, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            if (flow_alternatives_add(&new_result_alts, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                    }

                    struct flow_key_alternatives* p_var_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_actual_obj);
                    if (p_var_entry == NULL)
                    {
                        flow_alternatives_clear(&new_var_alts);
                        flow_alternatives_clear(&new_result_alts);
                        throw;
                    }

                    flow_alternatives_clear(&p_var_entry->alternatives);
                    p_var_entry->alternatives = new_var_alts;
                }
                flow_findings_end(ctx);

                if (!advanced_any)
                {
                    struct flow_alternative a = { .value_kind = FLOW_VALUE_KIND_SIGNED, .value = {.i = ANY_VALUE}, .value_relation = FLOW_RELATION_ANY, .imaginary = FLOW_IMAGINARY_NONE, .p_origin_map = ctx->p_current_flow_branch, .p_origin_token = p_expression->first_token };
                    if (flow_alternatives_add(&new_result_alts, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                {
                    struct flow_key_alternatives* p_result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (p_result_entry == NULL)
                    {
                        flow_alternatives_clear(&new_result_alts);
                        throw;
                    }

                    flow_alternatives_clear(&p_result_entry->alternatives);
                    p_result_entry->alternatives = new_result_alts;
                }

                /* Remove the temporary operand object entry. */
                flow_branch_remove(ctx->p_current_flow_branch, &p_operand->object); //lint 33 assert line 7947, 7952
            }
            break;

            case EXPR_UNARY_BITNOT:
                assert(p_expression->right != NULL);
                /*
        * Visit the child first so that any sub-expression is fully evaluated
        * and its constant value — if any — is propagated into
        * p_expression->right->object before we inspect it.
        */
                flow_visit_expression(ctx, p_expression->right);
                if (object_has_constant_value(&p_expression->right->object)) //lint 33 assert line 8158
                {
                    const long long rv = object_to_signed_long_long(&p_expression->right->object);
                    if (!flow_set_object_signed(ctx, &p_expression->object, ~rv, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                }
                else
                {
                    /* Operand value unknown — result is also unknown. */
                    if (!flow_set_object_signed(ctx, &p_expression->object, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token)) throw;
                }
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
            break;

            case EXPR_UNARY_ADDRESSOF:
            {
                assert(p_expression->right != NULL);
                flow_visit_expression(ctx, p_expression->right);

                struct flow_key_alternatives* result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (result_entry == NULL) throw;
                flow_alternatives_clear(&result_entry->alternatives);

                const struct flow_key_alternatives* p_right_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->right->object);
                if (p_right_alternatives)
                {

                    for (int i = 0; i < p_right_alternatives->alternatives.size; i++)
                    {
                        const struct flow_alternative* p_right_alternative = p_right_alternatives->alternatives.data[i]; //lint 33
                        if (p_right_alternative->value_relation == FLOW_RELATION_EQUAL &&
                        p_right_alternative->value_kind == FLOW_VALUE_KIND_REF &&
                        p_right_alternative->value.p != NULL)
                        {
                            {
                                struct flow_alternative a =
                                {
                                    .value_kind = FLOW_VALUE_KIND_PTR,
                                    .value = {.p = p_right_alternative->value.p},
                                    .value_relation = FLOW_RELATION_EQUAL,
                                    .imaginary = FLOW_IMAGINARY_NONE,
                                    .p_origin_map = ctx->p_current_flow_branch,
                                    .p_origin_token = p_expression->first_token
                                };
                                if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                            }
                        }
                    }
                    flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
                }
            }

            break;

            case EXPR_UNARY_CONTENT:
            {
                assert(p_expression->right != NULL);

                flow_visit_expression(ctx, p_expression->right);

                struct flow_key_alternatives* result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (result_entry == NULL) throw;
                flow_alternatives_clear(&result_entry->alternatives);
                struct marker marker = expression_to_marker(p_expression);

                const struct flow_key_alternatives* p_right_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->right->object);

                /* as a condition, `*p` narrows the value of each target on its path */
                struct flow_branch* p_content_true = NULL;
                struct flow_branch* p_content_false = NULL;
                if (ctx->p_condition == p_expression)
                {
                    p_content_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                    p_content_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                    if (p_content_true == NULL || p_content_false == NULL)
                        throw;
                    flow_tag_branch_pair(ctx, p_content_true, p_content_false);
                }
                bool any_target_narrowed = false;
                bool true_reachable = false;
                bool false_reachable = false;

                /* one report per dereference, with the count (see flow_finding_record) */
                flow_findings_begin(ctx);

                for (int i = 0; p_right_alternatives != NULL && i < p_right_alternatives->alternatives.size; i++)
                {
                    const struct flow_alternative* p_right_alt = p_right_alternatives->alternatives.data[i]; //lint 33

                    /* direct pointer value, like *(int*)0 */
                    if (ctx->ctx->options.enable_cake_contracts && /* null dereference is reported only with safety */
                        p_right_alt->value_kind != FLOW_VALUE_KIND_REF &&
                        p_right_alt->value_relation != FLOW_RELATION_ANY &&
                        flow_alternative_can_be_zero(p_right_alt) &&
                        !ctx->expression_is_not_evaluated &&
                        flow_value_on_path(p_right_alt, ctx->p_current_flow_branch))
                    {
                        struct osstream name_ss = { 0 };
                        flow_expression_to_string(p_expression, &name_ss);
                        struct osstream ss = { 0 };
                        ss_fprintf(&ss, "possible null pointer dereference '%s'", name_ss.c_str ? name_ss.c_str : "");
                        flow_finding_record(ctx, &p_expression->object, W_FLOW_NULL_DEREFERENCE, &marker,
                                            p_right_alt, p_right_alt->p_origin_map,
                                            ss.c_str ? ss.c_str : "");
                        ss_close(&ss);
                        ss_close(&name_ss);
                    }

                    /* `*a` of an array with elements (a local, or a parameter `int a[5]`) is a[0] */
                    if (p_right_alt->value_kind == FLOW_VALUE_KIND_REF &&
                        p_right_alt->value.p != NULL &&
                        type_is_array(&p_right_alt->value.p->type))
                    {
                        flow_make_lazy_array(ctx, (struct object*)p_right_alt->value.p, p_expression->first_token);
                        const struct object* p_first_element = flow_array_element(ctx, (struct object*)p_right_alt->value.p, 0);
                        if (p_first_element != NULL)
                        {
                            struct flow_alternative a =
                            {
                                .value_kind = FLOW_VALUE_KIND_REF,
                                .value = {.p = p_first_element},
                                .value_relation = FLOW_RELATION_EQUAL,
                                .imaginary = FLOW_IMAGINARY_NONE,
                                .p_origin_map = p_right_alt->p_origin_map,
                                .p_origin_token = p_expression->first_token
                            };
                            if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }

                            if (p_content_true != NULL && p_content_false != NULL)
                            {
                                if (flow_narrow_map_into(ctx, NULL, p_content_true, ctx->p_current_flow_branch, p_first_element, true, p_expression->first_token, &a))
                                {
                                    true_reachable = true;
                                }
                                if (flow_narrow_map_into(ctx, NULL, p_content_false, ctx->p_current_flow_branch, p_first_element, false, p_expression->first_token, &a))
                                {
                                    false_reachable = true;
                                }
                                any_target_narrowed = true;
                            }
                            continue;
                        }
                    }

                    if (p_right_alt->value_kind == FLOW_VALUE_KIND_REF)
                    {
                        const struct flow_key_alternatives* p_right_alternatives2 = flow_branch_search_up(ctx->p_current_flow_branch,
                                                                                                        p_right_alt->value.p);

                        if (p_right_alternatives2 == NULL)
                            continue;

                        /* the pointer in each arm: only the values whose target takes that arm */
                        struct flow_alternatives pointer_true = { 0 };
                        struct flow_alternatives pointer_false = { 0 };

                        for (int j = 0; j < p_right_alternatives2->alternatives.size; j++)
                        {
                            const struct flow_alternative* p_right_alt2 = p_right_alternatives2->alternatives.data[j]; //lint 33
                            if (!flow_ref_sees_value(p_right_alt, p_right_alt2))
                            {
                                if (flow_alternatives_add(&pointer_true, p_right_alt2) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                                if (flow_alternatives_add(&pointer_false, p_right_alt2) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                                continue;
                            }
                            bool target_narrowed = false;

                            flow_record_uninitialized_operand_value(ctx, p_expression->right, p_right_alt2, &marker); //lint 35 assert line 8220

                            flow_check_dereferenced_value(ctx, p_expression, p_right_alt2, p_right_alt->p_origin_map, &marker, p_right_alternatives2);

                            /*
                                Only a PTR alternative with a known target gives a REF; otherwise the
                                result is seeded ANY below.
                            */
                            if (p_right_alt2->value_kind == FLOW_VALUE_KIND_PTR &&
                            p_right_alt2->value.p != NULL)
                            {
                                struct flow_alternative a =
                                {
                            .value_kind = FLOW_VALUE_KIND_REF,
                            .value = {.p = p_right_alt2->value.p},
                            .value_relation = FLOW_RELATION_EQUAL,
                            .imaginary = FLOW_IMAGINARY_NONE,
                                /*
                                    Carry the pointer value's branch origin so a deref
                                    stays correlated: `p = &a@then / &b@else` gives
                                    `*p = ref a@then / ref b@else`.
                                */
                            .p_origin_map = p_right_alt2->p_origin_map,
                                /* and the map it was narrowed from: two targets merged in the same arm come from different ones */
                            .p_narrowed_from = p_right_alt2->p_narrowed_from,
                            .p_origin_token = p_expression->first_token
                                };
                                if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }

                                if (p_content_true != NULL && p_content_false != NULL)
                                {
                                    if (flow_narrow_map_into(ctx, NULL, p_content_true, ctx->p_current_flow_branch, p_right_alt2->value.p, true, p_expression->first_token, &a))
                                    {
                                        true_reachable = true;
                                        if (flow_alternatives_add(&pointer_true, p_right_alt2) != 0)
                                        {
                                            flow_stop_out_of_memory(ctx);
                                        }
                                    }
                                    if (flow_narrow_map_into(ctx, NULL, p_content_false, ctx->p_current_flow_branch, p_right_alt2->value.p, false, p_expression->first_token, &a))
                                    {
                                        false_reachable = true;
                                        if (flow_alternatives_add(&pointer_false, p_right_alt2) != 0)
                                        {
                                            flow_stop_out_of_memory(ctx);
                                        }
                                    }
                                    any_target_narrowed = true;
                                    target_narrowed = true;
                                }
                            }
                            if (!target_narrowed)
                            {
                                if (flow_alternatives_add(&pointer_true, p_right_alt2) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                                if (flow_alternatives_add(&pointer_false, p_right_alt2) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                            }
                        }

                        if (p_content_true != NULL && p_content_false != NULL && p_right_alt->value.p != NULL)
                        {
                            struct flow_branch* arms[2] = { p_content_true, p_content_false };
                            struct flow_alternatives* lists[2] = { &pointer_true, &pointer_false };
                            for (int arm_index = 0; arm_index < 2; arm_index++)
                            {
                                if (lists[arm_index]->size > 0)
                                {
                                    struct flow_key_alternatives* p_pointer_entry = flow_ctx_find_add(ctx, arms[arm_index], p_right_alt->value.p);
                                    if (p_pointer_entry != NULL)
                                    {
                                        flow_alternatives_clear(&p_pointer_entry->alternatives);
                                        p_pointer_entry->alternatives = *lists[arm_index]; /* move */
                                        *lists[arm_index] = (struct flow_alternatives){ 0 };
                                    }
                                }
                            }
                        }
                        flow_alternatives_clear(&pointer_true);
                        flow_alternatives_clear(&pointer_false);
                    }
                    else
                    {
                        /* *0 ? */
                        /* *(p ++) */
                    }
                }

                flow_findings_end(ctx);

                /*
                    Nothing resolved (`*get()`, `**pp`): seed ANY, as for an unresolved
                    subscript. No alternatives would leave the destination at its old value.
                */
                if (result_entry->alternatives.size == 0)
                {
                    if (type_is_integer(&p_expression->object.type))
                    {
                        struct flow_alternative a =
                        {
                    .value_kind = type_is_signed(&p_expression->object.type)
                                  ? FLOW_VALUE_KIND_SIGNED : FLOW_VALUE_KIND_UNSIGNED,
                    .value_relation = FLOW_RELATION_ANY,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                    else if (type_is_pointer(&p_expression->object.type) &&
                     type_is_nonnull(&p_expression->object.type))
                    {
                        struct flow_alternative a =
                        {
                            .value_kind = FLOW_VALUE_KIND_PTR,
                            .value = {.p = NULL},
                            .value_relation = FLOW_RELATION_NOT_EQUAL,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = ctx->p_current_flow_branch,
                            .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&result_entry->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 8220

                if (any_target_narrowed && p_content_true != NULL && p_content_false != NULL)
                {
                    p_content_true->is_unreachable = !true_reachable;
                    p_content_false->is_unreachable = !false_reachable;
                    return (struct flow_true_false_branches)
                    {
                        p_content_true, p_content_false
                    };
                }
            }
            break;

            case EXPR_ASSIGNMENT_ASSIGN:
            {
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);

                /* Evaluate both sides (side effects, constant folding) */
                /* keep the destination subscript's operand for flow_invalidate_unknown_index_write */
                const struct expression* p_previous_subscript_being_written = ctx->p_subscript_being_written;
                ctx->p_subscript_being_written = skip_parenthesis(p_expression->left); //lint 35 assert line 8349
                flow_visit_expression(ctx, p_expression->left);
                ctx->p_subscript_being_written = p_previous_subscript_being_written;
                const struct expression* p_saved_owner_sink = ctx->p_owner_sink;
                ctx->p_owner_sink = flow_owner_sink_of(&p_expression->left->object.type, p_expression->right); //lint 33 35 assert line 8348, 8349
                flow_visit_expression(ctx, p_expression->right);
                ctx->p_owner_sink = p_saved_owner_sink;

                flow_check_assigment(ctx, p_expression->left, p_expression->right); //lint 35 35 assert line 8348, 8349

                /* v[i] = x with an unknown i: no element of v keeps its value. */
                flow_invalidate_unknown_index_write(ctx, p_expression->left);

                /* the assignment as a condition: `if ((p = f()))` narrows p, the object it wrote, on each arm */
                struct flow_branch* p_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                struct flow_branch* p_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                if (p_true == NULL || p_false == NULL)
                    throw;
                flow_tag_branch_pair(ctx, p_true, p_false);
                struct flow_arms_reached arms_reached = { 0 };

                /* Seed an assignment EXPRESSION's own object (not just its ->left) as a REF to the resolved destination, so a later lookup on the assignment's own node -- e.g. `while ((dp = readdir(dir)) != NULL)` -- finds the narrowed value. */
                {
                    /* each destination target on its own path (`*pp = v` with pp to a or b) */
                    struct flow_alternatives dest_refs = { 0 };
                    const struct flow_key_alternatives* p_dest_alts =
                    flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8349
                    for (int i = 0; p_dest_alts != NULL && i < p_dest_alts->alternatives.size; i++)
                    {
                        const struct flow_alternative* p_dest_alt = p_dest_alts->alternatives.data[i]; //lint 33
                        if (p_dest_alt->value_relation == FLOW_RELATION_EQUAL &&
                            p_dest_alt->value_kind == FLOW_VALUE_KIND_REF &&
                            p_dest_alt->value.p != NULL)
                        {
                            if (flow_alternatives_add(&dest_refs, p_dest_alt) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                            flow_narrow_target_into_arms(ctx, NULL, p_true, p_false, p_dest_alt->value.p, p_expression->first_token, p_dest_alt, &arms_reached);
                        }
                    }

                    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (e == NULL)
                    {
                        flow_alternatives_clear(&dest_refs);
                        throw;
                    }
                    flow_alternatives_clear(&e->alternatives);
                    if (flow_alternatives_append(&e->alternatives, &dest_refs) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    flow_alternatives_clear(&dest_refs);
                    if (e->alternatives.size == 0)
                    {
                        struct flow_alternative a =
                        {
                            .value_kind = FLOW_VALUE_KIND_REF,
                            .value = {.p = &p_expression->left->object},
                            .value_relation = FLOW_RELATION_EQUAL,
                            .imaginary = FLOW_IMAGINARY_NONE,
                            .p_origin_map = ctx->p_current_flow_branch,
                            .p_origin_token = p_expression->first_token
                        };
                        if (flow_alternatives_add(&e->alternatives, &a) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }

                /* ---- Branch maps for boolean context ---- */
                if (arms_reached.any_target)
                {
                    flow_close_arms_not_reached(&arms_reached, p_true, p_false);
                }
                else
                {
                    /* no object behind the destination: narrow the expression's own object */
                    p_true = flow_narrow_map_branch(ctx, NULL, &ctx->flow_branch_arena,
                                                    ctx->p_current_flow_branch,
                                                    &p_expression->left->object,
                                                    true,
                                                    p_expression,
                                                    p_expression->first_token); //lint 33 assert line 8349
                    if (p_true == NULL)
                        throw;

                    p_false = flow_narrow_map_branch(ctx, NULL, &ctx->flow_branch_arena,
                                                     ctx->p_current_flow_branch,
                                                     &p_expression->left->object,
                                                     false,
                                                     p_expression,
                                                     p_expression->first_token); //lint 33 assert line 8349
                    if (p_false == NULL)
                        throw;

                    flow_tag_branch_pair(ctx, p_true, p_false);
                }

                /* Remove temporary entries for left and right sub‑expressions */
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8349
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);

                return (struct flow_true_false_branches)
                {
                p_true, p_false
                };
            }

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
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);

                /* keep the destination subscript's operand for flow_invalidate_unknown_index_write */
                const struct expression* p_previous_subscript_being_written = ctx->p_subscript_being_written;
                ctx->p_subscript_being_written = skip_parenthesis(p_expression->left); //lint 35 assert line 8439
                struct flow_true_false_branches lhs_pair2 = flow_visit_expression(ctx, p_expression->left);
                ctx->p_subscript_being_written = p_previous_subscript_being_written;
                flow_visit_expression(ctx, p_expression->right);

                /* v[i] op= x with an unknown i: no element of v keeps its value. */
                flow_invalidate_unknown_index_write(ctx, p_expression->left);

                /* a op= b computes a op b: the walk of the binary operators checks both operands and maps every pair */
                char op = 0;
                switch (p_expression->expression_type)
                {
                    case EXPR_ASSIGNMENT_PLUS_ASSIGN: op = '+'; break;
                    case EXPR_ASSIGNMENT_MINUS_ASSIGN: op = '-'; break;
                    case EXPR_ASSIGNMENT_MULTI_ASSIGN: op = '*'; break;
                    case EXPR_ASSIGNMENT_DIV_ASSIGN: op = '/'; break;
                    case EXPR_ASSIGNMENT_MOD_ASSIGN: op = '%'; break;
                    case EXPR_ASSIGNMENT_SHIFT_LEFT_ASSIGN: op = '<'; break;
                    case EXPR_ASSIGNMENT_SHIFT_RIGHT_ASSIGN: op = '>'; break;
                    case EXPR_ASSIGNMENT_AND_ASSIGN: op = '&'; break;
                    case EXPR_ASSIGNMENT_OR_ASSIGN: op = '|'; break;
                    case EXPR_ASSIGNMENT_NOT_ASSIGN: op = '^'; break;
                    default: break;
                }
                /* the value is recorded at the right operand: flow_alternative_is_step looks behind it for the operator */
                flow_evaluate_binary_arithmetic(ctx, p_expression->left, p_expression->right, p_expression, op, p_expression->right->first_token);

                struct flow_alternatives computed = { 0 };
                {
                    const struct flow_key_alternatives* p_computed = flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->object);
                    if (p_computed != NULL)
                    {
                        if (flow_alternatives_append(&computed, &p_computed->alternatives) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }

                /*
                    The destination is reached through the left side's REF alternatives,
                    like `=` (`p->x += 10`). Each target folds its own alternatives.
                */
                const struct flow_key_alternatives* p_left_expression_entry =
                    flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->left->object);
                const int left_alternatives_count =
                    p_left_expression_entry != NULL ? p_left_expression_entry->alternatives.size : 0;

                /*
                    several possible targets: each is folded and written in its own
                    arm, see flow_branch_new_pointer_target_arm
                */
                const struct flow_branch* target_origins[16] = { 0 };
                int target_count = 0;
                for (int left_index = 0; p_left_expression_entry != NULL && left_index < left_alternatives_count; left_index++)
                {
                    if (p_left_expression_entry->alternatives.data[left_index]->value_kind == FLOW_VALUE_KIND_REF &&
                            p_left_expression_entry->alternatives.data[left_index]->value.p != NULL) //lint 33
                    {
                        if (target_count < (int)(sizeof target_origins / sizeof target_origins[0]))
                        {
                            target_origins[target_count] = p_left_expression_entry->alternatives.data[left_index]->p_origin_map; //lint 33
                        }
                        target_count++;
                    }
                }

                struct flow_branch* p_before_write = ctx->p_current_flow_branch;
                const struct flow_branch* target_arms[16] = { 0 };
                const bool write_in_arms = p_before_write != NULL &&
                    target_count > 1 &&
                    target_count <= (int)(sizeof target_arms / sizeof target_arms[0]) &&
                    flow_target_origins_exclusive(target_origins, NULL, NULL, target_count);
                int target_arm_count = 0;
                /* the value of `p += n`: every destination's new value, each on its own path */
                struct flow_alternatives result_alts = { 0 };

                for (int left_index = 0; left_index < left_alternatives_count; left_index++)
                {
                    /* search again: flow_branch_find_add below may move the entries */
                    p_left_expression_entry =
                        flow_branch_search_up(ctx->p_current_flow_branch, &p_expression->left->object);
                    if (p_left_expression_entry == NULL ||
                            left_index >= p_left_expression_entry->alternatives.size)
                    {
                        break;
                    }

                    const struct flow_alternative* p_left_alternative =
                        p_left_expression_entry->alternatives.data[left_index]; //lint 33
                    if (p_left_alternative->value_kind != FLOW_VALUE_KIND_REF ||
                            p_left_alternative->value.p == NULL)
                    {
                        continue;
                    }

                    const struct object* p_dest_obj = p_left_alternative->value.p;

                    struct flow_branch* p_target_arm = NULL;
                    if (write_in_arms && p_before_write != NULL)
                    {
                        p_target_arm = flow_branch_new_pointer_target_arm(ctx, p_before_write, p_left_alternative->p_origin_map, NULL);
                        if (p_target_arm == NULL)
                        {
                            /* never this object on this path */
                            continue;
                        }
                        ctx->p_current_flow_branch = p_target_arm;
                    }

                    struct flow_alternative result_ref = *p_left_alternative;
                    result_ref.p_origin_token = p_expression->first_token;
                    if (flow_alternatives_add(&result_alts, &result_ref) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }

                    {
                        struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, p_dest_obj);
                        if (e == NULL)
                        {
                            flow_alternatives_clear(&computed);
                            flow_alternatives_clear(&result_alts);
                            throw;
                        }

                        flow_alternatives_clear(&e->alternatives);
                        for (int i = 0; i < computed.size; i++)
                        {
                            if (flow_ref_sees_value(&result_ref, computed.data[i])) //lint 33
                                if (flow_alternatives_add(&e->alternatives, computed.data[i]) != 0)  //lint 33
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                        }
                        if (e->alternatives.size == 0)
                        {
                            struct flow_alternative a =
                            {
                                .value_kind = FLOW_VALUE_KIND_SIGNED,
                                .value = {.i = ANY_VALUE},
                                .value_relation = FLOW_RELATION_ANY,
                                .imaginary = FLOW_IMAGINARY_NONE,
                                .p_origin_map = ctx->p_current_flow_branch,
                                .p_origin_token = p_expression->right->first_token
                            }; //lint 33 assert
                            if (flow_alternatives_add(&e->alternatives, &a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                    }

                    if (p_target_arm != NULL && p_before_write != NULL)
                    {
                        flow_branch_tag_pointer_target_arm(p_target_arm);
                        ctx->p_current_flow_branch = p_before_write;
                        target_arms[target_arm_count] = p_target_arm;
                        target_arm_count++;
                    }
                }

                if (p_before_write != NULL && target_arm_count > 0)
                {
                    if (flow_branch_merge_arms(p_before_write, target_arms, target_arm_count) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                flow_alternatives_clear(&computed);

                if (result_alts.size > 0)
                {
                    struct flow_key_alternatives* p_result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (p_result_entry == NULL)
                    {
                        flow_alternatives_clear(&result_alts);
                        throw;
                    }
                    flow_alternatives_clear(&p_result_entry->alternatives);
                    p_result_entry->alternatives = result_alts; /* move */
                }
                else
                {
                    /* Not moved: release the buffer the loop above may have reserved. */
                    flow_alternatives_clear(&result_alts);
                }

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8439
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 8438
                return lhs_pair2;
            }
            case EXPR_MULTIPLICATIVE_MULT:
            case EXPR_MULTIPLICATIVE_DIV:
            case EXPR_MULTIPLICATIVE_MOD:
            {
                char op = 0;
                switch (p_expression->expression_type)
                {
                    case EXPR_MULTIPLICATIVE_MULT:
                        op = '*';
                    break;
                    case EXPR_MULTIPLICATIVE_DIV:
                        op = '/';
                    break;
                    case EXPR_MULTIPLICATIVE_MOD:
                        op = '%';
                    break;
                    default:
                    break;
                }

                assert(p_expression->left != NULL);
                assert(p_expression->right != NULL);

                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);

                flow_evaluate_binary_arithmetic(ctx,
                                            p_expression->left,
                                            p_expression->right,
                                            p_expression,
                                            op, p_expression->first_token); //lint 35 35 assert line 8713, 8714

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8713
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 8714
                break;
            }

            case EXPR_ADDITIVE_PLUS:
            case EXPR_ADDITIVE_MINUS:
            {
                char op = 0;
                switch (p_expression->expression_type)
                {
                    case EXPR_ADDITIVE_PLUS:
                        op = '+';
                    break;
                    case EXPR_ADDITIVE_MINUS:
                        op = '-';
                    break;
                    default:
                    break;
                }

                assert(p_expression->left != NULL);
                assert(p_expression->right != NULL);

                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);

                flow_evaluate_binary_arithmetic(ctx,
                                            p_expression->left,
                                            p_expression->right,
                                            p_expression,
                                            op, p_expression->first_token); //lint 35 35 assert line 8746, 8747

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8746
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 8747
                break;
            }

            case EXPR_CAST:
            {
                assert(p_expression->left != NULL);

                flow_visit_expression(ctx, p_expression->left);

                const struct type* p_target_type = &p_expression->object.type;

                /*
                    Casting a temporary owner to a non-owner (`(int*) malloc(1)`) loses
                    the ownership: an error.
                */
                if ((p_expression->left->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN) &&
                type_is_owner(&p_expression->left->object.type) &&
                !type_is_owner(p_target_type)) //lint 33 33 assert line 8765
                {
                    diagnostic(W_FLOW_DISCARDING_OWNER,
                           ctx->ctx,
                           p_expression->first_token, NULL,
                           type_is_pointer(&p_expression->left->object.type)
                       ? "discarding _Owner pointer"
                       : "discarding _Owner");
                }

                if (type_is_owner(&p_expression->left->object.type) && type_is_owner(p_target_type))
                {
                    /*
                        Owner-to-owner cast keeps identity: REF to the operand's object, so a
                        later move marks the original (owner-cast-move-through-member.c).
                    */
                    struct flow_key_alternatives* e = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (e == NULL) throw;
                    flow_alternatives_clear(&e->alternatives);
                    struct flow_alternative a =
                    {
                        .value_kind = FLOW_VALUE_KIND_REF,
                        .value = {.p = &p_expression->left->object},
                        .value_relation = FLOW_RELATION_EQUAL,
                        .imaginary = FLOW_IMAGINARY_NONE,
                        .p_origin_map = ctx->p_current_flow_branch,
                        .p_origin_token = p_expression->first_token
                    };
                    if (flow_alternatives_add(&e->alternatives, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    break;
                }

                const struct object* p_src_obj = &p_expression->left->object;
                const struct flow_key_alternatives* p_src_entry =
                flow_branch_search_up(ctx->p_current_flow_branch, p_src_obj);

                if (p_src_entry == NULL)
                {
                    if (!flow_set_object_signed(ctx, &p_expression->object, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token)) throw;
                    break;
                }

                struct flow_alternatives new_alts = { 0 };
                bool all_handled = true;

                /*
                    Cast every source value. Iterate REF alternatives per-alternative
                    (an operand can alias several objects) instead of a size==1 /
                    data[0] shortcut, and keep each value's branch origin so the cast
                    stays correlated.
                */
                for (int i = 0; all_handled && i < p_src_entry->alternatives.size; i++)
                {
                    const struct flow_alternative* src_alt = p_src_entry->alternatives.data[i]; //lint 33
                    if (src_alt->value_kind == FLOW_VALUE_KIND_REF && src_alt->value.p != NULL)
                    {
                        const struct flow_key_alternatives* resolved =
                        flow_branch_search_up(ctx->p_current_flow_branch, src_alt->value.p);
                        if (resolved == NULL)
                        {
                            all_handled = false;
                            break;
                        }

                        for (int j = 0; j < resolved->alternatives.size; j++)
                        {
                            const struct flow_alternative* v = resolved->alternatives.data[j]; //lint 33

                            /*
                                a value the followed REF cannot see (other target of a split
                                write), or that this path excludes (the null side of a call
                                result's member after `if (c->head)`): copying it would lose
                                the side it is on
                            */
                            if (!flow_ref_sees_value(src_alt, v) ||
                                !flow_value_on_path(v, ctx->p_current_flow_branch))
                                continue;

                            if (!flow_cast_one_value(ctx, v, p_target_type, &new_alts,
                                                 flow_origin_more_specific(v->p_origin_map, src_alt->p_origin_map),
                                                 p_expression->first_token))
                            {
                                all_handled = false;
                                break;
                            }
                        }
                    }
                    else
                    {
                        if (!flow_cast_one_value(ctx, src_alt, p_target_type, &new_alts,
                                             src_alt->p_origin_map, p_expression->first_token))
                        {
                            all_handled = false;
                            break;
                        }
                    }
                }

                if (all_handled && new_alts.size > 0)
                {
                    struct flow_key_alternatives* dst = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (dst == NULL)
                    {
                        flow_alternatives_clear(&new_alts);
                        throw;
                    }

                    flow_alternatives_clear(&dst->alternatives);
                    dst->alternatives = new_alts; /* move */
                }
                else
                {
                    flow_alternatives_clear(&new_alts);
                    if (!flow_set_object_signed(ctx, &p_expression->object, ANY_VALUE, FLOW_RELATION_ANY, p_expression->first_token)) throw;
                }

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8765
                break;
            }

            case EXPR_SHIFT_RIGHT:
            case EXPR_SHIFT_LEFT:
            {
                assert(p_expression->left != NULL);
                assert(p_expression->right != NULL);

                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);

                /*
                    Fold across all alternatives (per-alternative REF resolution and
                    join correlation), like the other binary arithmetic operators --
                    no size==1 / data[0] shortcut.
                */
                flow_evaluate_binary_arithmetic(ctx, p_expression->left, p_expression->right,
                                            p_expression,
                                            (p_expression->expression_type == EXPR_SHIFT_LEFT) ? '<' : '>', p_expression->first_token); //lint 35 35 assert line 8889, 8890

                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33 assert line 8889
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object); //lint 33 assert line 8890
                break;
            }


            case EXPR_EQUALITY_NOT_EQUAL:
            case EXPR_EQUALITY_EQUAL:
            case EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN:
            case EXPR_RELATIONAL_LESS_OR_EQUAL_THAN:
            case EXPR_RELATIONAL_BIGGER_THAN:
            case EXPR_RELATIONAL_LESS_THAN:
            {
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);

                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);

                /*
                    Seed the per-path boolean result (or ANY) so an enclosing
                    ||/&& / compile_assert can reason per path, and fold it across
                    ALL alternatives of both operands.
                */
                struct flow_constant_set left_constants = { 0 };
                struct flow_constant_set right_constants = { 0 };
                int fold_result = flow_seed_comparison_result(ctx, p_expression, &left_constants, &right_constants);

                if (fold_result != -1)
                {
                    flow_check_condition_known_at_compile_time(ctx, p_expression);

                    /* Expression always true or always false */
                    if (!flow_set_object_signed(ctx, &p_expression->object, fold_result ? 1 : 0, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    if (ctx->p_current_flow_branch == NULL)
                    {
                        throw;
                    }

                    struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx,
                                                                       ctx->p_current_flow_branch,
                                                                       FLOW_BRANCH_REL_DEAD);
                    if (p_dead == NULL)
                        throw;

                    return (struct flow_true_false_branches)
                    {
                    fold_result ? ctx->p_current_flow_branch : p_dead,
                        fold_result ? p_dead : ctx->p_current_flow_branch
                    };
                }

                /*
                    Scalar variable vs constant: narrow it on each branch (true: var OP c,
                    false: var !OP c), also for _Assert.
                */
                {
                    const struct flow_constant_set* p_constants = NULL;
                    const struct expression* p_var_expr = NULL;
                    enum expression_type narrow_op = p_expression->expression_type;

                    if (flow_constant_set_is_known(&right_constants))
                    {
                        /* var OP const */
                        p_constants = &right_constants;
                        p_var_expr = p_expression->left;
                    }
                    else if (flow_constant_set_is_known(&left_constants))
                    {
                        p_constants = &left_constants;
                        /* const OP var  ==  var swapped(OP) const */
                        p_var_expr = p_expression->right;
                        narrow_op = flow_swap_relational(p_expression->expression_type);
                    }

                    if (p_var_expr != NULL && p_constants != NULL)
                    {
                        struct flow_branch* p_true = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, true, p_expression);
                        struct flow_branch* p_false = flow_ctx_arena_new_branch(ctx, ctx->p_current_flow_branch, false, p_expression);
                        if (p_true == NULL || p_false == NULL)
                        {
                            throw;
                        }

                        flow_tag_branch_pair(ctx, p_true, p_false);
                        flow_narrow_operand(ctx, p_var_expr, p_constants, narrow_op,
                                            p_true, p_false, p_expression->first_token);
                        
                        return (struct flow_true_false_branches) { p_true, p_false };
                    }
                }
                return (struct flow_true_false_branches)
                {
                ctx->p_current_flow_branch, ctx->p_current_flow_branch
                };
            }

            case EXPR_LOGICAL_OR:
            {
                /*
                    L || R
                    true  = merge(left_true, right_true_from_left_false)
                    false = right_false_from_left_false
                */
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);

                if (object_has_constant_value(&p_expression->left->object) &&
                object_has_constant_value(&p_expression->right->object)) //lint 33 33 assert line 9073, 9074
                {
                    const long long result = (object_to_signed_long_long(&p_expression->left->object) ||
                                      object_to_signed_long_long(&p_expression->right->object)) ? 1 : 0;
                    if (!flow_set_object_signed(ctx, &p_expression->object, result, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    if (result != 0)
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_OR_DEAD_FALSE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        ctx->p_current_flow_branch, p_dead
                        };
                    }
                    else
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_OR_DEAD_TRUE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        p_dead, ctx->p_current_flow_branch
                        };
                    }
                }

                struct flow_true_false_branches left_pair = flow_visit_condition(ctx, p_expression->left); //lint 35 assert line 9074

                /* Visit right on the false map of left (right only runs when left is false). */
                /*
                    as for an `if`: in `p == 0 || p->x`, the right side is on the
                    side of earlier branches that p's non-null values come from
                */
                if (left_pair.p_true != NULL && left_pair.p_false != NULL &&
                    left_pair.p_true != left_pair.p_false)
                {
                    flow_branch_derive_implied_facts(left_pair.p_false, p_before);
                }
                ctx->p_current_flow_branch = left_pair.p_false;
                struct flow_true_false_branches right_pair = flow_visit_condition(ctx, p_expression->right); //lint 35 assert line 9073
                ctx->p_current_flow_branch = p_before;

                /*
                * true  = merge(left_true, right_true)
                * false = right_false
                */
                struct flow_branch* p_or_true = flow_ctx_arena_new_branch(ctx, p_before, true, p_expression);
                if (p_or_true == NULL)
                    throw;

                if (left_pair.p_true != NULL && right_pair.p_true != NULL)
                {
                    if (flow_branch_merge_a_b(p_or_true, left_pair.p_true, right_pair.p_true) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                if (!flow_seed_logical_value(ctx, p_expression, p_before, left_pair.p_false, 1)) throw;

                /* used as a value, as ?: does: the right operand's writes join the path */
                if (ctx->p_condition != p_expression && p_or_true != right_pair.p_false && right_pair.p_false != NULL)
                {
                    if (flow_branch_merge_a_b(p_before, p_or_true, right_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    return (struct flow_true_false_branches) { p_before, p_before };
                }

                /* an unknown right operand has one map for both sides: it is on both */
                if (right_pair.p_true != right_pair.p_false)
                    flow_tag_exclusive_sides(ctx, p_or_true, right_pair.p_false);
                return (struct flow_true_false_branches)
                {
                p_or_true, right_pair.p_false
                };
            }

            case EXPR_LOGICAL_AND:
            {
                /*
                    L && R
                    true  = right_true_from_left_true
                    false = merge(left_false, right_false_from_left_true)
                */
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);

                if (object_has_constant_value(&p_expression->left->object) &&
                object_has_constant_value(&p_expression->right->object)) //lint 33 33 33 assert line 9243, 9244
                {
                    const long long result = (object_to_signed_long_long(&p_expression->left->object) &&
                                      object_to_signed_long_long(&p_expression->right->object)) ? 1 : 0; //lint 33 assert line 9243, 9244
                    if (!flow_set_object_signed(ctx, &p_expression->object, result, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    if (result != 0)
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_AND_DEAD_FALSE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        ctx->p_current_flow_branch, p_dead
                        };
                    }
                    else
                    {
                        struct flow_branch* p_dead = flow_ctx_arena_new_dead(ctx, p_before, FLOW_BRANCH_AND_DEAD_TRUE);
                        if (p_dead == NULL)
                            throw;

                        return (struct flow_true_false_branches)
                        {
                        p_dead, ctx->p_current_flow_branch
                        };
                    }
                }

                struct flow_true_false_branches left_pair = flow_visit_condition(ctx, p_expression->left); //lint 35 assert line 9244

                if (object_has_constant_value(&p_expression->left->object) &&
                object_is_true(&p_expression->left->object) == false)
                {
                    /* Left is always false: short-circuit, right never evaluated. */
                    return left_pair;
                }

                /* Visit right on the true map of left (right only runs when left is true). */
                /* as for an `if`: in `p && p->x`, see the `||` case */
                if (left_pair.p_true != NULL && left_pair.p_false != NULL &&
                    left_pair.p_true != left_pair.p_false)
                {
                    flow_branch_derive_implied_facts(left_pair.p_true, p_before);
                }
                ctx->p_current_flow_branch = left_pair.p_true;
                struct flow_true_false_branches right_pair = flow_visit_condition(ctx, p_expression->right); //lint 35 assert line 9243
                ctx->p_current_flow_branch = p_before;

                /*
                * false = merge(left_false, right_false)
                */
                struct flow_branch* p_and_false = flow_ctx_arena_new_branch(ctx, p_before, false, p_expression);
                if (p_and_false == NULL)
                    throw;

                if (left_pair.p_false != NULL && right_pair.p_false != NULL)
                {
                    if (flow_branch_merge_a_b(p_and_false, left_pair.p_false, right_pair.p_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }

                if (!flow_seed_logical_value(ctx, p_expression, p_before, left_pair.p_true, 0)) throw;

                /* used as a value, as ?: does: the right operand's writes join the path */
                if (ctx->p_condition != p_expression && right_pair.p_true != p_and_false && right_pair.p_true != NULL)
                {
                    if (flow_branch_merge_a_b(p_before, right_pair.p_true, p_and_false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    return (struct flow_true_false_branches) { p_before, p_before };
                }

                /* an unknown right operand has one map for both sides: it is on both */
                if (right_pair.p_true != right_pair.p_false)
                    flow_tag_exclusive_sides(ctx, right_pair.p_true, p_and_false);
                return (struct flow_true_false_branches) { right_pair.p_true, p_and_false };
            }

            case EXPR_INCLUSIVE_OR:
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);
                if (object_has_constant_value(&p_expression->left->object) &&
                object_has_constant_value(&p_expression->right->object)) //lint 33 33 assert line 9408, 9409
                {
                    const long long lv = object_to_signed_long_long(&p_expression->left->object); //lint 33 assert line 9409
                    const long long rv = object_to_signed_long_long(&p_expression->right->object); //lint 33 assert line 9408
                    if (!flow_set_object_signed(ctx, &p_expression->object, lv | rv, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    break;
                }
                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);
                flow_evaluate_binary_arithmetic(ctx, p_expression->left, p_expression->right, p_expression, '|', p_expression->first_token); //lint 35 35
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
            break;

            case EXPR_AND:
            case EXPR_EXCLUSIVE_OR:
                assert(p_expression->right != NULL);
                assert(p_expression->left != NULL);
                if (object_has_constant_value(&p_expression->left->object) &&
                object_has_constant_value(&p_expression->right->object)) //lint 33 33 assert line 9425, 9426
                {
                    const long long lv = object_to_signed_long_long(&p_expression->left->object); //lint 33 assert line 9426
                    const long long rv = object_to_signed_long_long(&p_expression->right->object); //lint 33 assert line 9425
                    const long long result = (p_expression->expression_type == EXPR_AND)
                    ? (lv & rv)
                    : (lv ^ rv);
                    if (!flow_set_object_signed(ctx, &p_expression->object, result, FLOW_RELATION_EQUAL, p_expression->first_token)) throw;
                    break;
                }
                flow_visit_expression(ctx, p_expression->left);
                flow_visit_expression(ctx, p_expression->right);
                flow_evaluate_binary_arithmetic(ctx, p_expression->left, p_expression->right, p_expression,
                                                p_expression->expression_type == EXPR_AND ? '&' : '^', p_expression->first_token); //lint 35 35
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->left->object); //lint 33
                flow_branch_remove(ctx->p_current_flow_branch, &p_expression->right->object);
            break;

            case EXPR_UNARY_TRAITS:
            break;

            case EXPR_UNARY_IS_SAME:
            break;

            case EXPR_UNARY_DECLARATOR_ATTRIBUTE:
            break;

            case EXPR_EXPRESSION:
            {
                assert(p_expression->left != NULL);
                assert(p_expression->right != NULL);
                flow_visit_expression(ctx, p_expression->left);

                /* The left operand's value is discarded: `(malloc(1), 0)` loses the owner. */
                if ((p_expression->left->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN) &&
                    type_is_owner(&p_expression->left->object.type)) //lint 33 assert line 9454
                {
                    diagnostic(W_FLOW_DISCARDING_OWNER,
                           ctx->ctx,
                           p_expression->left->first_token, NULL,
                           type_is_pointer(&p_expression->left->object.type) //lint 33 assert line 9454
                       ? "discarding _Owner pointer"
                       : "discarding _Owner");
                }

                /* Comma: the value (and branch state) of the right operand is what matters. */
                struct flow_true_false_branches pair = flow_visit_expression(ctx, p_expression->right);

                /*
                    Forward the right operand's value to the comma's own object
                    (`f((p = 0, p))`), as for parentheses.
                */
                const struct expression* p_inner = skip_parenthesis(p_expression->right); //lint 35 assert line 9455
                const struct flow_key_alternatives* p_inner_entry =
                flow_branch_search_up(ctx->p_current_flow_branch, &p_inner->object);
                if (p_inner_entry)
                {
                    struct flow_key_alternatives* p_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                    if (p_entry == NULL) throw;
                    flow_alternatives_clear(&p_entry->alternatives);
                    if (flow_alternatives_append(&p_entry->alternatives, &p_inner_entry->alternatives) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                return pair;
            }

            case EXPR_CONDITIONAL:
            {
                assert(p_expression->condition_expr != NULL);
                assert(p_expression->right != NULL);

                const struct expression* p_saved_owner_sink = ctx->p_owner_sink;
                const bool is_owner_sink = p_saved_owner_sink == p_expression;

                struct flow_true_false_branches cond_pair = flow_visit_condition(ctx, p_expression->condition_expr); //lint 35 assert line 9492
                cond_pair = flow_ensure_branch_pair(ctx, ctx->p_current_flow_branch, cond_pair,
                                                p_expression->condition_expr);

                /* as in the if statement: the same condition tested twice */
                if (cond_pair.p_true != NULL && cond_pair.p_false != NULL &&
                        cond_pair.p_true != cond_pair.p_false)
                {
                    flow_branch_derive_implied_facts(cond_pair.p_true, p_before);
                    flow_branch_derive_implied_facts(cond_pair.p_false, p_before);
                }

                /* true branch */
                ctx->p_current_flow_branch = cond_pair.p_true;
                /* Elvis: left==NULL means use condition_expr value on true branch */
                struct expression* p_true_expr = p_expression->left
                    ? p_expression->left
                    : p_expression->condition_expr;
                /* a nested ?: arm is the sink too: `q = a ? (b ? p : r) : 0` */
                ctx->p_owner_sink = is_owner_sink ? skip_parenthesis(p_true_expr) : NULL; //lint 35 assert line 9492
                flow_visit_expression(ctx, p_true_expr);

                /* false branch */
                ctx->p_current_flow_branch = cond_pair.p_false;
                ctx->p_owner_sink = is_owner_sink ? skip_parenthesis(p_expression->right) : NULL; //lint 35 assert line 9493
                flow_visit_expression(ctx, p_expression->right);
                ctx->p_owner_sink = p_saved_owner_sink;

                /*
                    Collect the result: true arm from left (or condition), false arm from
                    right. Done BEFORE the merge, which adds "unknown on the other path"
                    for objects only one arm wrote. A REF is resolved inside its own arm
                    (conditional-operator-null-guard.c).
                */
                /* a constant condition (`1 ? a : b`, static const K) leaves one arm dead */
                int dead_arm = -1;
                if (object_has_constant_value(&p_expression->condition_expr->object)) //lint 33 assert line 9492
                    dead_arm = object_is_true(&p_expression->condition_expr->object) ? 1 : 0;

                struct flow_alternatives result = { 0 };
                {
                    struct
                    {
                        const struct flow_key_alternatives* entry;
                        struct flow_branch* map;
                    } arms[2] =
                    {
                    { flow_branch_search_up(cond_pair.p_true, &p_true_expr->object), cond_pair.p_true },
                    { flow_branch_search_up(cond_pair.p_false, &p_expression->right->object), cond_pair.p_false }
                    };

                    for (int ai = 0; ai < 2; ai++)
                    {
                        /*
                            A condition folded at compile time (`(c == 1) ? a : b`
                            with c known) leaves one arm dead, exactly as an `if`
                            does; the value of the dead arm is not a possible
                            result. Same test flow_branch_merge_arms applies.
                        */
                        if (ai == dead_arm || arms[ai].map == NULL || arms[ai].map->is_unreachable)
                            continue;

                        const struct flow_key_alternatives* e = arms[ai].entry;
                        if (e == NULL || e->alternatives.size == 0)
                            continue;

                        for (int i = 0; i < e->alternatives.size; i++)
                        {
                            const struct flow_alternative* a = e->alternatives.data[i]; //lint 33

                            if (a->value_kind == FLOW_VALUE_KIND_REF &&
                                a->value.p != NULL &&
                                type_is_array(&a->value.p->type))
                            {
                                /* an array arm decays to its own element 0 */
                                struct flow_alternative decayed = *a;
                                decayed.value_kind = FLOW_VALUE_KIND_PTR;
                                decayed.value.p = flow_array_element(ctx, (struct object*)a->value.p, 0);
                                decayed.value_relation = decayed.value.p != NULL ? FLOW_RELATION_EQUAL : FLOW_RELATION_NOT_EQUAL;
                                if (flow_alternatives_add(&result, &decayed) != 0)
                                {
                                    flow_stop_out_of_memory(ctx);
                                }
                                continue;
                            }

                            if (a->value_kind == FLOW_VALUE_KIND_REF &&
                            a->value.p != NULL)
                            {
                                const struct flow_key_alternatives* p_target =
                                flow_branch_search_up(arms[ai].map, a->value.p);

                                if (p_target != NULL && p_target->alternatives.size > 0)
                                {
                                    for (int j = 0; j < p_target->alternatives.size; j++)
                                    {
                                        const struct flow_alternative* p_value = p_target->alternatives.data[j]; //lint 33
                                        if (flow_ref_sees_value(a, p_value))
                                        {
                                            /* the value is the result only on the arm it was read in: `c ? pa : pb` points to a or to b, never both */
                                            struct flow_alternative on_arm = *p_value;
                                            /* a same-object side holds in the whole function: the value keeps it */
                                            if (!flow_branch_is_under_same_object(p_value->p_origin_map))
                                            {
                                                on_arm.p_narrowed_from = flow_alternative_narrowed_provenance(p_value, arms[ai].map);
                                                on_arm.p_origin_map = arms[ai].map;
                                            }
                                            if (flow_alternatives_add(&result, &on_arm) != 0)
                                            {
                                                flow_stop_out_of_memory(ctx);
                                            }
                                        }
                                    }

                                    /*
                                        An _Owner result takes the owner in its own arm:
                                        `q = p ? p : 0` moves p only where p was chosen
                                        (issue 491). Only when an _Owner destination takes
                                        the result; otherwise it is a borrow.
                                    */
                                    if (is_owner_sink &&
                                        type_is_owner(&a->value.p->type) &&
                                        a->value.p->members.head == NULL)
                                    {
                                        if (flow_branch_set_object_moved(arms[ai].map, a->value.p,
                                                                         (ai == 0 ? p_true_expr : p_expression->right)->first_token) != 0)  //lint 33 assert line 9492, 9493
                                        {
                                            flow_stop_out_of_memory(ctx);
                                        }
                                    }
                                    continue;
                                }
                            }

                            if (flow_alternatives_add(&result, a) != 0)
                            {
                                flow_stop_out_of_memory(ctx);
                            }
                        }
                    }
                }

                /* merge both arms back into p_before */
                if (cond_pair.p_true != NULL && cond_pair.p_false != NULL)
                {
                    if (dead_arm == 0)
                    {
                        if (flow_branch_merge_a_b(p_before, cond_pair.p_false, cond_pair.p_false) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                    else if (dead_arm == 1)
                    {
                        if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_true) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                    else
                    {
                        if (flow_branch_merge_a_b(p_before, cond_pair.p_true, cond_pair.p_false) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }
                }
                ctx->p_current_flow_branch = p_before;

                struct flow_key_alternatives* p_result_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_expression->object);
                if (p_result_entry == NULL)
                {
                    flow_alternatives_clear(&result);
                    throw;
                }
                flow_alternatives_clear(&p_result_entry->alternatives);
                if (flow_alternatives_append(&p_result_entry->alternatives, &result) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                flow_alternatives_clear(&result);

                if (p_result_entry->alternatives.size == 0)
                {
                    /* neither arm has a known value: record ANY */
                    struct flow_alternative a =
                    {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = ANY_VALUE},
                    .value_relation = FLOW_RELATION_ANY,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_expression->first_token
                    };
                    if (flow_alternatives_add(&p_result_entry->alternatives, &a) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
            }
            break;

            case EXPR_UNARY_GCC__BUILTIN_VA_START:
            case EXPR_UNARY_GCC__BUILTIN_VA_END:
            case EXPR_UNARY_GCC__BUILTIN_VA_COPY:
            case EXPR_UNARY_GCC__BUILTIN_VA_ARG:
            break;
            case EXPR_UNARY_GCC__BUILTIN_OFFSETOF:
            break;

        }
    }
    catch
    {
        while (ctx->findings_depth > findings_depth)
            flow_findings_end(ctx);
    }

    struct flow_true_false_branches identity_pair = { ctx->p_current_flow_branch, ctx->p_current_flow_branch };

    /* Non-boolean or unhandled expression: both branches are identical (no narrowing). */
    return identity_pair;
}

static void flow_visit_expression_statement(struct flow_ctx* ctx, struct expression_statement* p_expression_statement)
{
    /*
        Only meant to bridge a report from THIS statement's own expression
        visit into a check running right after it (see the field comment in
        flow3.h) -- must not leak into an unrelated later statement.
    */
    ctx->p_pending_ended_report_obj = NULL;

    if (p_expression_statement->expression_opt)
    {
        flow_visit_expression(ctx, p_expression_statement->expression_opt);

        /* before the lint check, so //lint 97 on this statement sees the report */
        flow_check_limits(ctx, p_expression_statement->expression_opt->first_token);
    }

    if (p_expression_statement->p_lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_expression_statement->p_lint_token);
    }
}

static void flow_visit_block_item_list(struct flow_ctx* ctx, struct block_item_list* p_block_item_list);

static void flow_visit_compound_statement_core(struct flow_ctx* ctx, struct compound_statement* p_compound_statement)
{
    flow_visit_block_item_list(ctx, &p_compound_statement->block_item_list);
    flow_exit_block_visit_defer_list(ctx, &p_compound_statement->defer_list, p_compound_statement->last_token);
    flow_defer_list_set_end_of_lifetime(ctx, &p_compound_statement->defer_list, p_compound_statement->last_token);
}

static void flow_visit_compound_statement(struct flow_ctx* ctx, struct compound_statement* p_compound_statement)
{
    flow_visit_compound_statement_core(ctx, p_compound_statement);

    if (p_compound_statement->lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_compound_statement->lint_token);
    }
}

/*
    Merge a loop's exit paths back into p_before: every condition-false arm plus
    break. Loop-variant values are widened on them first; NULL arms (a condition
    that was never evaluated) are skipped.
*/
static void flow_merge_loop_exits(struct flow_ctx* ctx,
                                  struct flow_branch* p_before,
                                  struct flow_branch* _Opt p_pass1_exit,
                                  struct flow_branch* p_break_join,
                                  struct flow_branch* const false_arms[],
                                  int num_false_arms,
                                  const struct token* p_token)
{
    struct flow_branch* exit_arms[4] = { 0 };
    const struct flow_branch* arms[4] = { p_before, p_before, p_before, p_before };
    int num_arms = 0;

    assert(num_false_arms < 4);
    for (int i = 0; i < num_false_arms; i++)
    {
        exit_arms[i] = false_arms[i];
        if (false_arms[i] != NULL && !false_arms[i]->is_unreachable)
            arms[num_arms++] = false_arms[i];
    }
    exit_arms[num_false_arms] = p_break_join;

    if (flow_widen_loop_variant_objects(p_pass1_exit, ctx->p_current_flow_branch,
                                        exit_arms, num_false_arms + 1, p_token,
                                        false) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }

    if (ctx->break_join_reached)
    {
        arms[num_arms++] = p_break_join;
    }
    if (num_arms > 0)
    {
        if (flow_branch_merge_arms(p_before, arms, num_arms) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }
    }
    else
    {
        /* for (;;) / while (1) without break: nothing reaches past the loop */
        p_before->is_unreachable = true;
    }
}


/* true when ++, --, += or -= produced the value (++/-- record it at the variable, +=/-= at the operand) */
static bool flow_alternative_is_step(const struct flow_alternative* alt)
{
    bool is_step = false;
    const struct token* p_token = alt->p_origin_token;
    if (p_token != NULL)
    {
        if (p_token->type == TK_PLUSPLUS || p_token->type == TK_MINUSMINUS)
        {
            is_step = true; /* ++k, --k */
        }
        else
        {
            const struct token* p_next = p_token->next;
            while (p_next != NULL && token_is_blank(p_next))
            {
                p_next = p_next->next;
            }
            is_step = p_next != NULL &&
                (p_next->type == TK_PLUSPLUS || p_next->type == TK_MINUSMINUS);

            /* k += c records the value at c: look behind it for the operator */
            const struct token* p_prev = p_token->prev;
            while (p_prev != NULL && token_is_blank(p_prev))
            {
                p_prev = p_prev->prev;
            }
            if (p_prev != NULL &&
                (p_prev->type == TK_PLUS_ASSIGN || p_prev->type == TK_MINUS_ASSIGN))
            {
                is_step = true;
            }
        }
    }
    return is_step;
}

/*
    The numeric values of e as [*p_min, *p_max]. One value, or (repeated
    values allowed) several: `if (c) n++;` in a loop body leaves n {0, 1} after
    one pass and {0, 1, 2} after two, a range still moving like a single value
    (loop-counter-in-branch-widened.c).
*/
static bool flow_entry_numeric_value(const struct flow_key_alternatives* _Opt e,
                                     long long* p_min,
                                     long long* p_max,
                                     bool allow_repeated_value,
                                     bool* _Opt p_is_step)
{
    if (e == NULL || e->alternatives.size == 0)
    {
        return false;
    }

    bool found = false;
    long long min = 0;
    long long max = 0;

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* alt = e->alternatives.data[i]; //lint 33

        if (flow_alternative_is_dead(alt))
        {
            continue;
        }

        if (alt->imaginary != FLOW_IMAGINARY_NONE ||
                alt->value_relation != FLOW_RELATION_EQUAL)
        {
            return false;
        }

        long long this_value = 0;
        if (alt->value_kind == FLOW_VALUE_KIND_SIGNED)
        {
            this_value = alt->value.i;
        }
        else if (alt->value_kind == FLOW_VALUE_KIND_UNSIGNED)
        {
            this_value = (long long)alt->value.u;
        }
        else
        {
            return false;
        }

        if (found && !allow_repeated_value)
        {
            return false;
        }

        if (p_is_step != NULL && !flow_alternative_is_step(alt))
        {
            *p_is_step = false;
        }

        if (!found || this_value < min)
            min = this_value;
        if (!found || this_value > max)
            max = this_value;
        found = true;
    }

    if (!found)
    {
        return false;
    }

    *p_min = min;
    *p_max = max;
    return true;
}


static int flow_widen_loop_variant_objects(
        struct flow_branch* _Opt p_pass1_exit,
        struct flow_branch* _Opt p_pass2_exit,
        struct flow_branch** arms,
        int num_arms,
        const struct token* _Opt p_token,
        bool allow_repeated_value)
{
    int error = 0;
    if (p_pass1_exit == NULL || p_pass2_exit == NULL || num_arms <= 0)
    {
        return error;
    }

    struct object_set variants = { 0 };

    /* the widened value of variants.items[i], decided in the walk below */
    struct flow_widen_fact
    {
        enum flow_relation relation;
        long long value;
    };
    struct flow_widen_fact* _Owner facts = NULL;
    int facts_capacity = 0;

    /* Every key the second pass's body touched. */
    struct flow_branch_entries it = flow_branch_entries_begin(p_pass2_exit, p_pass1_exit);
    for (const struct flow_key_alternatives* e; (e = flow_branch_entries_next(&it)) != NULL;)
    {
        long long pass1_min = 0, pass1_max = 0;
        long long pass2_min = 0, pass2_max = 0;
        bool is_step = true;

        if (!flow_entry_numeric_value(
            flow_branch_search_up(p_pass1_exit, e->p_obj_key), &pass1_min, &pass1_max,
            allow_repeated_value, NULL))
        {
            continue;
        }

        if (!flow_entry_numeric_value(
            flow_branch_search_up(p_pass2_exit, e->p_obj_key), &pass2_min, &pass2_max,
            allow_repeated_value, &is_step))
        {
            continue;
        }

        if (pass1_min == pass2_min && pass1_max == pass2_max)
        {
            continue;
        }

        const int size_before = variants.size;
        if (object_set_add(&variants, e->p_obj_key) != 0)
        {
            error = ENOMEM;
        }
        if (variants.size == size_before)
        {
            continue; /* already decided from a map nearer the exit */
        }

        if (variants.size > facts_capacity)
        {
            const int new_capacity = grow_int(facts_capacity, 8, sizeof(struct flow_widen_fact));
            struct flow_widen_fact* _Owner p_new = NULL;
            if (new_capacity != facts_capacity)
                p_new = realloc(facts, new_capacity * sizeof(struct flow_widen_fact));
            if (p_new == NULL)
            {
                continue; /* past facts_capacity the key widens to ANY */
            }
            facts = p_new; //lint 26  (realloc semantics)
            facts_capacity = new_capacity;
        }

        /* only ++, --, +=, -= keep a direction (signed overflow is UB); anything else widens to ANY */
        struct flow_widen_fact fact = { .relation = FLOW_RELATION_ANY, .value = ANY_VALUE };
        if (is_step && type_is_signed_integer(&e->p_obj_key->type))
        {
            if (pass2_min >= pass1_min && pass2_max > pass1_max)
            {
                fact.relation = FLOW_RELATION_GREATER_EQUAL;
                fact.value = pass1_min;
            }
            else if (pass2_max <= pass1_max && pass2_min < pass1_min)
            {
                fact.relation = FLOW_RELATION_LESS_EQUAL;
                fact.value = pass1_max;
            }
        }
        facts[variants.size - 1] = fact; //lint 33
    }

    for (int i = 0; i < variants.size; i++)
    {
        const struct object* p_key = variants.items[i]; //lint 33

        long long widen_value = ANY_VALUE;
        enum flow_relation widen_relation = FLOW_RELATION_ANY;
        if (facts != NULL && i < facts_capacity)
        {
            widen_value = facts[i].value;
            widen_relation = facts[i].relation;
        }

        for (int a = 0; a < num_arms; a++)
        {
            if (arms[a] == NULL)
            {
                continue;
            }

            struct flow_key_alternatives* e = flow_branch_find_add(arms[a], p_key);
            if (e == NULL)
            {
                error = ENOMEM;
                continue;
            }

            flow_alternatives_clear(&e->alternatives);

            struct flow_alternative any =
            {
                .value_kind = FLOW_VALUE_KIND_SIGNED,
                .value = {.i = widen_value},
                .value_relation = widen_relation,
                .imaginary = FLOW_IMAGINARY_NONE,
                .p_origin_map = arms[a],
                .p_origin_token = p_token
            };
            if (flow_alternatives_add(&e->alternatives, &any) != 0)
            {
                error = ENOMEM;
            }
        }
    }

    object_set_destroy(&variants);
    free(facts);
    return error;
}

/* Merge the pre-loop value back in only for keys with no ownership/lifetime facts (those stay exactly as pass 1 computed): a naive union broke the free-and-advance idiom (item->next reading possibly-moved, ~56 false warnings). for-loops use an older, broader join instead. */
static bool flow_alternatives_are_plain_values(const struct flow_alternatives* alts)
{
    for (int i = 0; i < alts->size; i++)
    {
        const struct flow_alternative* alt = alts->data[i]; //lint 33

        if (alt->imaginary != FLOW_IMAGINARY_NONE)
        {
            return false;
        }
    }
    return alts->size > 0;
}

static int flow_join_first_iteration_values(const struct flow_allocated_object_arena* p_arena,
                                             struct flow_branch* _Opt p_body_entry,
                                             struct flow_branch* _Opt p_pass1_exit,
                                             const struct token* _Opt p_token)
{
    int error = 0;
    if (p_body_entry == NULL || p_pass1_exit == NULL || p_pass1_exit->is_unreachable)
    {
        return error;
    }

    struct object_set assigned = { 0 };

    /*
        Every key the body wrote: the maps between the body's exit and its
        entry, exactly the walk flow_widen_loop_variant_objects does.
    */
    struct flow_branch_entries it = flow_branch_entries_begin(p_pass1_exit, p_body_entry);
    for (const struct flow_key_alternatives* e; (e = flow_branch_entries_next(&it)) != NULL;)
    {
        if (object_set_add(&assigned, e->p_obj_key) != 0)
        {
            error = ENOMEM;
        }
    }

    for (int i = 0; i < assigned.size; i++)
    {
        const struct object* p_key = assigned.items[i]; //lint 33

        const struct flow_key_alternatives* p_pre = flow_branch_search_up(p_body_entry, p_key);
        const struct flow_key_alternatives* p_post = flow_branch_search_up(p_pass1_exit, p_key);

        if (p_pre == NULL || p_post == NULL)
        {
            continue;
        }

        bool post_moved_only = false;
        if (flow_alternatives_are_plain_values(&p_pre->alternatives) &&
                !flow_alternatives_are_plain_values(&p_post->alternatives))
        {
            post_moved_only = true;
            for (int k = 0; k < p_post->alternatives.size; k++)
            {
                if (p_post->alternatives.data[k]->imaginary == FLOW_IMAGINARY_ENDED) //lint 33
                {
                    post_moved_only = false;
                }
            }
        }

        if (post_moved_only)
        {
            /* a pointee may be a different object on the next iteration: only variables keep the move */
            const struct object* p_root = p_key;
            while (p_root->parent != NULL)
            {
                p_root = p_root->parent;
            }
            for (int k = 0; k < p_arena->size; k++)
            {
                if (p_arena->data[k] == p_root) //lint 33
                {
                    post_moved_only = false;
                    break;
                }
            }
        }

        if (!post_moved_only &&
                (!flow_alternatives_are_plain_values(&p_pre->alternatives) ||
                 !flow_alternatives_are_plain_values(&p_post->alternatives)))
        {
            /*
                moved/ended/absent on either side: an ownership fact, not a
                value. Leave it to pass 1.
            */
            continue;
        }

        struct flow_alternatives merged = { 0 };
        if (flow_alternatives_append(&merged, &p_post->alternatives) != 0)
        {
            error = ENOMEM;
        }

        for (int k = 0; k < p_pre->alternatives.size; k++)
        {
            const struct flow_alternative* a = p_pre->alternatives.data[k]; //lint 33

            bool already_there = false;
            for (int m = 0; m < merged.size; m++)
            {
                if (merged.data[m]->value_relation == a->value_relation &&
                        flow_value_is_same(merged.data[m], a)) //lint 33 33
                {
                    already_there = true;
                    break;
                }
            }

            if (already_there)
            {
                continue;
            }

            struct flow_alternative tagged = *a;
            tagged.p_origin_map = p_body_entry; /* the "first iteration" path */
            tagged.p_origin_token = p_token;
            if (flow_alternatives_add(&merged, &tagged) != 0)
            {
                error = ENOMEM;
            }
        }

        struct flow_key_alternatives* e = flow_branch_find_add(p_body_entry, p_key);
        if (e == NULL)
        {
            error = ENOMEM;
            flow_alternatives_clear(&merged);
            continue;
        }

        flow_alternatives_clear(&e->alternatives);
        e->alternatives = merged; /* move */
    }

    object_set_destroy(&assigned);
    return error;
}

/* joins falling off the body end with every `continue`; returns the map after the body */
static struct flow_branch* flow_loop_body_end(struct flow_ctx* ctx,
                                                   struct flow_branch* _Opt p_body_entry,
                                                   const struct flow_branch* _Opt p_continue_join)
{
    struct flow_branch* p_end = ctx->p_current_flow_branch;

    if (p_end != NULL &&
        p_body_entry != NULL &&
        p_continue_join != NULL &&
        ctx->continue_join_reached)
    {
        /* an unreachable end must not be the parent: everything under it reads as dead */
        struct flow_branch* p_joined =
            flow_ctx_arena_new(ctx, p_end->is_unreachable ? p_body_entry : p_end, FLOW_BRANCH_FOR_BODY_PASS1);
        if (p_joined != NULL)
        {
            const struct flow_branch* const arms[2] = { p_end, p_continue_join };
            if (flow_branch_merge_arms(p_joined, arms, 2) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            p_end = p_joined;
        }
    }

    return p_end;
}

/*
    Shared by while, for and do-while; the caller ran the for-init.
    p_condition is NULL for `for (;;)`. condition_first is false for
    do-while. join_zero_iterations: for joins a zero-iterations arm with
    pass 1's exit; while joins only first-iteration values
    (flow_join_first_iteration_values) -- the full join is opt-in via
    warning 85.
*/
static void flow_visit_loop(struct flow_ctx* ctx,
                            struct iteration_statement* p_iteration_statement,
                            struct expression* _Opt p_condition,
                            struct expression* _Opt p_next,
                            bool join_zero_iterations,
                            bool condition_first)
{
    struct flow_branch* old_p_initial_map = ctx->p_initial_map;
    struct flow_branch* old_p_break_join_map = ctx->p_break_join_map;
    struct flow_branch* old_p_continue_join_map = ctx->p_continue_join_map;
    const bool old_break_join_reached = ctx->break_join_reached;
    const bool old_continue_join_reached = ctx->continue_join_reached;
    const bool old_switch_case_dead = ctx->switch_case_dead;

    if (ctx->p_current_flow_branch == NULL)
        return;

    struct flow_branch* p_before = ctx->p_current_flow_branch;
    struct flow_branch* p_break_join = flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_BREAK_JOIN);
    if (p_break_join == NULL)
        return; /* no map to work with */

    ctx->p_initial_map = p_before;
    ctx->p_break_join_map = p_break_join;
    ctx->break_join_reached = false;
    ctx->switch_case_dead = false; /* a break here leaves the loop, not the switch */

    /* First pass — suppress warnings */
    diagnostic_stack_push_empty(&ctx->ctx->options.diagnostic_stack);

    struct flow_true_false_branches pair1 = { 0 };
    if (p_condition && condition_first)
    {
        pair1 = flow_visit_condition(ctx, p_condition);
        pair1 = flow_ensure_branch_pair(ctx, p_before, pair1, p_condition);
        ctx->p_current_flow_branch = pair1.p_true;
    }
    else
    {
        /* do-while and `for (;;)`: body entry is a child of p_before, so joins never write the pre-loop map */
        ctx->p_current_flow_branch =
            flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_FOR_BODY_PASS1);
    }

    /*
        Pass 1 body in its own child map, so flow_widen_loop_variant_objects can
        find what the body assigned (child) and the values before it (parent).
    */
    struct flow_branch* p_pass1_body_entry = ctx->p_current_flow_branch;
    if (p_pass1_body_entry != NULL)
    {
        struct flow_branch* p_pass1_body = flow_ctx_arena_new(ctx,
                                                                p_pass1_body_entry, FLOW_BRANCH_FOR_BODY_PASS1);
        if (p_pass1_body != NULL)
        {
            /* a condition that never holds: the body never runs, and its assignments must not reach pass 2 */
            p_pass1_body->is_unreachable = p_pass1_body_entry->is_unreachable;
            ctx->p_current_flow_branch = p_pass1_body;
        }
    }

    ctx->p_continue_join_map = p_pass1_body_entry == NULL ? NULL :
        flow_ctx_arena_new(ctx, p_pass1_body_entry, FLOW_BRANCH_CONTINUE_JOIN);
    ctx->continue_join_reached = false;

    flow_visit_secondary_block(ctx, p_iteration_statement->secondary_block);

    ctx->p_current_flow_branch = flow_loop_body_end(ctx, p_pass1_body_entry, ctx->p_continue_join_map);

    /*
        State after one iteration; compared with the second pass's to spot
        values that are still moving (see flow_widen_loop_variant_objects).
    */
    struct flow_branch* p_pass1_exit = ctx->p_current_flow_branch;

    /*
        Every path through the body jumps away (map is_unreachable): skip the
        increment and pass 2, as merge_arms skips unreachable arms.
    */
    const bool body_falls_through =
        !(ctx->p_current_flow_branch != NULL && ctx->p_current_flow_branch->is_unreachable);

    if (body_falls_through && p_next)
    {
        flow_visit_expression(ctx, p_next);
    }

    /* Second pass — warnings on */
    diagnostic_stack_pop(&ctx->ctx->options.diagnostic_stack);

    struct flow_true_false_branches pair2 = { 0 };
    struct flow_true_false_branches pair3 = { 0 };

    /*
        Widen body-assigned numeric values before the diagnostic pass, so pass 2
        does not fold on one iteration's concrete value.
    */
    if (body_falls_through && p_pass1_body_entry != NULL && p_pass1_exit != NULL)
    {
        /*
            Widen first (MOVED values like `n++` become ANY), then join (SET values
            like `flag = 1` get the zero-iterations case back). The join destroys
            what widening keys off, so order matters.
        */
        /*
            do-while: condition visited on pass 1's exit before widening; its false arm keeps one iteration's values.
            Diagnostics off: it is reported after the second pass, whose state has the first iteration's values too.
        */
        if (!condition_first && p_condition)
        {
            ctx->p_current_flow_branch = p_pass1_exit;
            diagnostic_stack_push_empty(&ctx->ctx->options.diagnostic_stack);
            pair2 = flow_visit_condition(ctx, p_condition);
            pair2 = flow_ensure_branch_pair(ctx, p_pass1_exit, pair2, p_condition);
            diagnostic_stack_pop(&ctx->ctx->options.diagnostic_stack);
        }

        /* do-while widens only the arm that iterates again; the false arm must stay unwidened */
        struct flow_branch* widen_arms[1] = { p_pass1_exit };
        if (!condition_first && pair2.p_true != NULL)
        {
            widen_arms[0] = pair2.p_true;
        }
        if (flow_widen_loop_variant_objects(p_pass1_body_entry, p_pass1_exit,
                                            widen_arms, 1, p_iteration_statement->first_token,
                                            true) != 0)
        {
            flow_stop_out_of_memory(ctx);
        }

        if (!condition_first)
        {
            /*
                first iteration (unnarrowed) joined with "condition held after an iteration".
                Values only, as while: ownership facts (moved/ended) of pass 1 would mix
                paths, e.g. an object ended where f(ptk) ran with ptk reaching it from
                the path where f did not run.
            */
            struct flow_branch* p_again = p_condition ? pair2.p_true : p_pass1_exit;

            /* do { } while (0): the body never runs again */
            const bool condition_never_holds = p_condition != NULL &&
                object_has_constant_value(&p_condition->object) &&
                !object_is_true(&p_condition->object);

            if (!condition_never_holds)
            {
                if (flow_join_first_iteration_values(&ctx->allocated_object_arena, p_pass1_body_entry, p_again,
                                                     p_iteration_statement->first_token) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }
            ctx->p_current_flow_branch = p_pass1_body_entry;
        }
        /* zero iterations only when the first check can fail: `h = 0; h < 1` runs at least once */
        else if (join_zero_iterations &&
                 !(pair1.p_false != NULL && pair1.p_false->is_unreachable))
        {
            /*
                "Zero iterations" arm: an empty child of the body-entry state, so it
                contributes the pre-loop value of every key by inheritance.
            */
            struct flow_branch* p_zero_iterations = flow_ctx_arena_new(ctx,
                                                                         p_pass1_body_entry, FLOW_BRANCH_FOR_BODY_PASS1);
            if (p_zero_iterations != NULL)
            {
                const struct flow_branch* const join_arms[2] = { p_zero_iterations, p_pass1_exit };
                if (flow_branch_merge_arms(p_pass1_body_entry, join_arms, 2) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                ctx->p_current_flow_branch = p_pass1_body_entry;
            }
        }
        else
        {
            if (flow_join_first_iteration_values(&ctx->allocated_object_arena, p_pass1_body_entry, p_pass1_exit,
                                                 p_iteration_statement->first_token) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            ctx->p_current_flow_branch = p_pass1_body_entry;
        }
    }

    if (body_falls_through)
    {
        if (p_condition && condition_first)
        {
            pair2 = flow_visit_condition(ctx, p_condition);
            pair2 = flow_ensure_branch_pair(ctx, ctx->p_current_flow_branch, pair2, p_condition);
            ctx->p_current_flow_branch = pair2.p_true;
        }

        struct flow_branch* p_pass2_body_entry = ctx->p_current_flow_branch;
        ctx->p_continue_join_map = p_pass2_body_entry == NULL ? NULL :
            flow_ctx_arena_new(ctx, p_pass2_body_entry, FLOW_BRANCH_CONTINUE_JOIN);
        ctx->continue_join_reached = false;

        ctx->iteration_pass = 2; /*second pass -- see flow_visit_iteration_statement*/
        flow_visit_secondary_block(ctx, p_iteration_statement->secondary_block);
        ctx->iteration_pass = 1;

        ctx->p_current_flow_branch = flow_loop_body_end(ctx, p_pass2_body_entry, ctx->p_continue_join_map);

        if (p_next)
        {
            flow_visit_expression(ctx, p_next);
        }

        /*
            Third look at the condition: the exit after two or more iterations, for
            values the body assigns only from the second iteration on. Diagnostics
            off for while and for (the condition was reported before the body);
            on for do-while, whose condition is reported here.
        */
        if (p_condition)
        {
            if (condition_first)
                diagnostic_stack_push_empty(&ctx->ctx->options.diagnostic_stack);
            pair3 = flow_visit_condition(ctx, p_condition);
            pair3 = flow_ensure_branch_pair(ctx, ctx->p_current_flow_branch, pair3, p_condition);
            if (condition_first)
                diagnostic_stack_pop(&ctx->ctx->options.diagnostic_stack);
        }
    }
    else
    {
        /*
            Every path diverges: re-visit the body once with diagnostics on (pass 1
            had them off); the map is discarded. Start from the pre-loop state, not
            the body's own unreachable map.
        */
        if (p_condition && condition_first)
        {
            ctx->p_current_flow_branch = p_before;
            struct flow_true_false_branches diag_pair = flow_visit_condition(ctx, p_condition);
            diag_pair = flow_ensure_branch_pair(ctx, p_before, diag_pair, p_condition);
            ctx->p_current_flow_branch = diag_pair.p_true;
        }
        else
        {
            ctx->p_current_flow_branch =
                flow_ctx_arena_new(ctx, p_before, FLOW_BRANCH_FOR_BODY_DIAG);
        }
        ctx->p_continue_join_map = NULL; /* this visit only reports */
        ctx->iteration_pass = 2; /*reporting pass -- see flow_visit_iteration_statement*/
        flow_visit_secondary_block(ctx, p_iteration_statement->secondary_block);
        ctx->iteration_pass = 1;
    }

    /*
        Loop exit paths: condition false before the first iteration, after one
        iteration, after two or more, or break.
    */
    struct flow_branch* false_arms[3] = { pair1.p_false, pair2.p_false, pair3.p_false };
    flow_merge_loop_exits(ctx, p_before, p_pass1_exit, p_break_join, false_arms, 3,
                          p_iteration_statement->first_token);

    ctx->p_current_flow_branch = p_before;

    if (p_iteration_statement->secondary_block != NULL)
    {
        /* the objects of the for-init leave with the state after the loop: every exit joined */
        flow_exit_block_visit_defer_list(ctx, &p_iteration_statement->defer_list,
                                         p_iteration_statement->secondary_block->last_token);

        flow_defer_list_set_end_of_lifetime(ctx, &p_iteration_statement->defer_list,
                                            p_iteration_statement->secondary_block->last_token);
    }

    ctx->p_initial_map = old_p_initial_map;
    ctx->p_break_join_map = old_p_break_join_map;
    ctx->p_continue_join_map = old_p_continue_join_map;
    ctx->break_join_reached = old_break_join_reached;
    ctx->continue_join_reached = old_continue_join_reached;
    ctx->switch_case_dead = old_switch_case_dead;
}

static void flow_visit_while_statement(struct flow_ctx* ctx, struct iteration_statement* p_iteration_statement)
{
    assert(p_iteration_statement->first_token->type == TK_KEYWORD_WHILE);

    if (p_iteration_statement->expression1 == NULL)
    {
        return;
    }

    flow_visit_loop(ctx, p_iteration_statement, p_iteration_statement->expression1, NULL, false, true);
}

static void flow_visit_do_while_statement(struct flow_ctx* ctx, struct iteration_statement* p_iteration_statement)
{
    assert(p_iteration_statement->first_token->type == TK_KEYWORD_DO);

    flow_visit_loop(ctx, p_iteration_statement, p_iteration_statement->expression1, NULL, false, false);
}

static void flow_visit_for_statement(struct flow_ctx* ctx, struct iteration_statement* p_iteration_statement)
{
    assert(p_iteration_statement->first_token->type == TK_KEYWORD_FOR);

    if (p_iteration_statement->declaration &&
            p_iteration_statement->declaration->init_declarator_list.head)
    {
        flow_visit_init_declarator_list(ctx, &p_iteration_statement->declaration->init_declarator_list);
    }
    else if (p_iteration_statement->expression0)
    {
        flow_visit_expression(ctx, p_iteration_statement->expression0);
    }

    flow_visit_loop(ctx, p_iteration_statement, p_iteration_statement->expression1,
                    p_iteration_statement->expression2, true, true);
}

static void flow_visit_iteration_statement(struct flow_ctx* ctx, struct iteration_statement* p_iteration_statement)
{
    const int outer_iteration_pass = ctx->iteration_pass;
    ctx->iteration_pass = 1; /*first pass over this loop's body*/

    switch (p_iteration_statement->first_token->type)
    {
        case TK_KEYWORD_WHILE:
            flow_visit_while_statement(ctx, p_iteration_statement);
        break;
        case TK_KEYWORD_DO:
            flow_visit_do_while_statement(ctx, p_iteration_statement);
        break;
        case TK_KEYWORD_FOR:
            flow_visit_for_statement(ctx, p_iteration_statement);
        break;
        default:
            assert(false);
        break;
    }
    ctx->iteration_pass = outer_iteration_pass; /* restore */

    if (p_iteration_statement->p_lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_iteration_statement->p_lint_token);
    }
}

/* Render a _Clear/_Out/_Dtor exit-check's subject as source code would spell it ('source->tail') instead of '(.tail)' pointee notation -- strip member_designator's leading dot and use '->' for the first hop since param_name is always a pointer, keeping any further dots as-is. User-reported. */
static void flow_param_member_name_to_string(const char* param_name,
                                             const char* _Opt member_designator, struct osstream* ss)
{
    ss_clear(ss);
    ss_fprintf(ss, "%s", param_name);
    if (member_designator != NULL && member_designator[0] != '\0')
    {
        ss_fprintf(ss, "->%s",
                   member_designator[0] == '.' ? member_designator + 1 : member_designator);
    }
}

static void flow_check_clear_object_is_zero_at_exit(struct flow_ctx* ctx,
                                                    const struct object* p_obj,
                                                    const char* param_name,
                                                    const struct marker* marker,
                                                    const struct token* p_exit_token)
{
    if (p_obj->members.head)
    {
        for (const struct object* member = p_obj->members.head; member; member = member->next)
        {
            flow_check_clear_object_is_zero_at_exit(ctx, member, param_name, marker, p_exit_token);
        }
        return;
    }

    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, p_obj);
    if (e == NULL || e->alternatives.size == 0)
    {
        /* Never touched at all,  so no evidence of missing clear */
        struct osstream name_ss = { 0 };
        flow_param_member_name_to_string(param_name, p_obj->member_designator, &name_ss);
        diagnostic(W_FLOW_CLEAR_NOT_ZERO_AT_EXIT,
                   ctx->ctx,
                   NULL,
                   marker,
                   "_Clear parameter '%s' is never set to zero",
                   name_ss.c_str ? name_ss.c_str : param_name);
        ss_close(&name_ss);
        return;
    }

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

        if (flow_alternative_is_zero(p_alternative))
        {
            /* OK! */
            continue;
        }
        
        struct osstream name_ss2 = { 0 };
        flow_param_member_name_to_string(param_name, p_obj->member_designator, &name_ss2);
        diagnostic(W_FLOW_CLEAR_NOT_ZERO_AT_EXIT,
                    ctx->ctx,
                    NULL,
                    marker,
                    "_Clear parameter '%s' is not zero at exit (last set at line %d)",
                    name_ss2.c_str ? name_ss2.c_str : param_name,
                    flow_alternative_line(p_alternative));
        ss_close(&name_ss2);        
    }
}

/*
    _Out: every member of the pointee (not only _Owner) must be assigned at
    every exit. flow_parameter_object_init seeds them UNINITIALIZED.
*/
static void flow_check_ctor_object_is_initialized_at_exit(struct flow_ctx* ctx,
                                                          const struct object* p_obj,
                                                          const char* param_name,
                                                          const struct marker* marker,
                                                          const struct token* p_exit_token)
{
    if (p_obj->members.head)
    {
        for (const struct object* member = p_obj->members.head; member; member = member->next)
        {
            flow_check_ctor_object_is_initialized_at_exit(ctx, member, param_name, marker, p_exit_token);
        }
        return;
    }

    /*
        top_level (a bare scalar/pointer pointee, not a struct member) used
        to be skipped here: `*p = expr;` didn't update this object, so it
        always looked UNINITIALIZED. Fixed at the source (issue #471).
    */

    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, p_obj);
    if (e == NULL || e->alternatives.size == 0)
    {
        /*
            No entry at all -- never written, still carries the UNINITIALIZED
            seed from function entry.
        */
        struct osstream name_ss = { 0 };
        flow_param_member_name_to_string(param_name, p_obj->member_designator, &name_ss);
        diagnostic(W_FLOW_CTOR_NOT_INITIALIZED_AT_EXIT,
                   ctx->ctx,
                   NULL,
                   marker,
                   "_Out parameter '%s' is never initialized",
                   name_ss.c_str ? name_ss.c_str : param_name);
        
        ss_close(&name_ss);
        return;
    }

    /* every alternative still has the entry seed: never written on any path */
    int uninitialized_count = 0;
    const struct flow_alternative* p_first_uninitialized = NULL;
    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

        if (p_alternative->value_relation == FLOW_RELATION_UNINITIALIZED)
        {
            uninitialized_count++;
            if (p_first_uninitialized == NULL)
            {
                p_first_uninitialized = p_alternative;
            }
        }
    }

    if (p_first_uninitialized != NULL)
    {
        struct osstream name_ss2 = { 0 };
        flow_param_member_name_to_string(param_name, p_obj->member_designator, &name_ss2);
        if (uninitialized_count == e->alternatives.size)
        {
            diagnostic(W_FLOW_CTOR_NOT_INITIALIZED_AT_EXIT,
                       ctx->ctx,
                       NULL,
                       marker,
                       "_Out parameter '%s' is never initialized",
                       name_ss2.c_str ? name_ss2.c_str : param_name);
        }
        else
        {
            diagnostic(W_FLOW_CTOR_NOT_INITIALIZED_AT_EXIT,
                       ctx->ctx,
                       NULL,
                       marker,
                       "_Out parameter '%s' is possibly not initialized at exit (last set at line %d)",
                       name_ss2.c_str ? name_ss2.c_str : param_name,
                       flow_alternative_line(p_first_uninitialized));
        }
        ss_close(&name_ss2);
    }
}

/*
    A plain pointer parameter is a borrow: its _Owner members must be live
    at every exit. Mirror of flow_check_ctor_object_is_initialized_at_exit.
*/
static void flow_check_non_dtor_param_owner_not_consumed_at_exit(struct flow_ctx* ctx,
                                                                 const struct type* p_type,
                                                                 const struct object* p_obj,
                                                                 const char* param_name,
                                                                 const struct marker* marker,
                                                                 const struct token* p_exit_token,
                                                                 bool in_view,
                                                                 bool top_level,
                                                                 bool root_is_pointer,
                                                                 const struct flow_branch* _Opt p_pointer_origin)
{
    const bool view = in_view || type_is_view(p_type);

    if (p_obj->members.head)
    {
        for (const struct object* member = p_obj->members.head; member; member = member->next)
        {
            flow_check_non_dtor_param_owner_not_consumed_at_exit(ctx,
                                                                 &member->type,
                                                                 member,
                                                                 param_name,
                                                                 marker,
                                                                 p_exit_token,
                                                                 view,
                                                                 false,
                                                                 root_is_pointer,
                                                                 p_pointer_origin);
        }
        return;
    }

    if (top_level)
    {
        /*
            Same carve-out as flow_check_ctor_object_is_initialized_at_exit:
            a scalar/pointer pointee reached only through a bare `*p = ...`
            write is not yet reliably tracked back onto this exact arena
            object. Only members reached via `->` are checked.
        */
        return;
    }

    if (!type_is_owner(&p_obj->type) || view)
    {
        return;
    }

    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, p_obj);
    if (e == NULL)
    {
        return;
    }

    /*
        one report per parameter, with the count; joins the exit's table (see
        flow_check_object_at_exit)
    */
    flow_findings_join(ctx);

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

        /* a value the pointer cannot see: it points here only on other paths (another same-object side) */
        if (p_pointer_origin != NULL && !flow_origins_compatible(p_alternative->p_origin_map, p_pointer_origin))
        {
            continue;
        }

        if (p_alternative->imaginary == FLOW_IMAGINARY_MOVED ||
                p_alternative->imaginary == FLOW_IMAGINARY_ENDED)
        {
            struct osstream name_ss = { 0 };
            struct osstream ss = { 0 };
            const char* what = p_alternative->imaginary == FLOW_IMAGINARY_MOVED ? "moved" : "released";
            if (root_is_pointer)
            {
                flow_param_member_name_to_string(param_name, p_obj->member_designator, &name_ss);
                ss_fprintf(&ss,
                           "parameter '%s' was %s but never reassigned; only a _Dtor or _Owner parameter may leave it %s",
                           name_ss.c_str ? name_ss.c_str : param_name, what, what);
            }
            else
            {
                /* file scope object: its members already have the full name */
                ss_fprintf(&ss,
                           "file scope object '%s' was %s but never reassigned",
                           p_obj->member_designator ? p_obj->member_designator : param_name, what);
            }
            flow_finding_record(ctx, p_obj, W_FLOW_PARAM_OWNER_CONSUMED_AT_EXIT, marker,
                                p_alternative, p_alternative->p_origin_map,
                                ss.c_str ? ss.c_str : "");
            ss_close(&ss);
            ss_close(&name_ss);
        }
    }

    flow_findings_end(ctx);
}

/* One shared pass over parameters at every exit for _Clear (every member == 0), _Out (every member assigned), and _Dtor (every _Owner member released -- the callee-side half of flow_check_object_init_assigment's caller-side lifetime-ending) (dtor_is_opt.c). */
static void flow_check_write_qualified_params_at_exit(struct flow_ctx* ctx, const struct marker* marker, const struct token* p_exit_token)
{
    struct function_declarator* p_fd = ctx->p_current_function_declarator;

    if (p_fd == NULL ||
            p_fd->parameter_type_list_opt == NULL ||
            p_fd->parameter_type_list_opt->parameter_list == NULL)
    {
        return;
    }

    for (struct parameter_declaration* p_param = p_fd->parameter_type_list_opt->parameter_list->head;
            p_param;
            p_param = p_param->next)
    {
        if (p_param->declarator == NULL)
        {
            continue;
        }

        const struct type* p_param_type = &p_param->declarator->object.type;

        if (!type_is_pointer(p_param_type))
        {
            continue;
        }

        const bool is_clear = type_is_pointed_clear(p_param_type);
        const bool is_dtor = type_is_pointed_dtor(p_param_type);
        const bool is_ctor = type_is_pointed_out(p_param_type);

        /*
            A plain pointer (no _Clear/_Dtor/_Out) is a borrow and gets the exit
            check too -- except an _Owner pointer, checked where it is erased.
        */
        const bool is_owner_param = type_is_owner(p_param_type);

        /*
            Find the concrete pointee: flow_parameter_object_init wired
            this parameter's own alternative to an arena object at
            function entry (see the "non-optional pointer" case there).
        */
        const struct flow_key_alternatives* e =
            flow_branch_search_up(ctx->p_current_flow_branch, &p_param->declarator->object);

        if (e == NULL)
        {
            continue;
        }

        const char* param_name = p_param->declarator->name_opt ? p_param->declarator->name_opt->lexeme : "";

        for (int i = 0; i < e->alternatives.size; i++)
        {
            const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

            if (p_alternative->value_kind != FLOW_VALUE_KIND_PTR || p_alternative->value.p == NULL)
            {
                continue;
            }

            if (is_clear)
            {
                flow_check_clear_object_is_zero_at_exit(ctx, p_alternative->value.p, param_name, marker, p_exit_token);
            }

            if (is_dtor)
            {
                flow_check_object_at_exit(ctx,
                                          &p_alternative->value.p->type,
                                          p_alternative->value.p,
                                          marker,
                                          p_exit_token,
                                          false,
                                          param_name,
                                          true);
            }

            if (is_ctor)
            {
                flow_check_ctor_object_is_initialized_at_exit(ctx, p_alternative->value.p, param_name, marker, p_exit_token);
            }

            if (!is_clear && !is_dtor && !is_ctor && !is_owner_param)
            {
                flow_check_non_dtor_param_owner_not_consumed_at_exit(ctx,
                                                                     &p_alternative->value.p->type,
                                                                     p_alternative->value.p,
                                                                     param_name,
                                                                     marker,
                                                                     p_exit_token,
                                                                     false,
                                                                     true,
                                                                     true,
                                                                     p_alternative->p_origin_map);
            }
        }
    }
}

/*
   After the function ends, objects the caller can reach (pointees of non-_Dtor
   pointer parameters, and what the returned value points to) cannot be
   uninitialized, moved or have their lifetime ended. Issue #476.
*/
static void flow_check_exiting_object_r(struct flow_ctx* ctx,
                                        const struct object* p_obj,
                                        struct object_set* p_visited,
                                        const char* root_name,
                                        bool root_is_pointer, /* p_obj is (part of) the pointee of root_name */
                                        bool is_return,
                                        const struct marker* marker)
{
    const int visited_size_before = p_visited->size;
    if (object_set_add(p_visited, p_obj) != 0)
    {
        flow_stop_out_of_memory(ctx);
    }

    if (p_visited->size != visited_size_before)
    {
        /* Built on first use: most exiting objects report nothing. */
        struct osstream name_ss = { 0 };
        bool name_built = false;
        const char* name = root_name;

        for (const struct object* p_member = p_obj->members.head; p_member; p_member = p_member->next)
        {
            flow_check_exiting_object_r(ctx, p_member, p_visited, root_name, root_is_pointer, is_return, marker);
        }

        const struct flow_key_alternatives* p_alternatives = flow_branch_search_up(ctx->p_current_flow_branch, p_obj);

        for (int i = 0; p_alternatives != NULL && i < p_alternatives->alternatives.size; i++)
        {
            const struct flow_alternative* p_alternative = p_alternatives->alternatives.data[i]; //lint 33
            const struct object* p_target = p_alternative->value.p;

            /*
                the exiting object may be a local copy, so its own ENDED state does not matter;
                like _Dtor, an _Owner pointer may be left moved or released
            */
            if (p_target == NULL ||
                    p_target == p_obj ||
                    (p_alternative->imaginary == FLOW_IMAGINARY_MOVED && !type_is_owner(&p_obj->type) && p_alternative->value_kind != FLOW_VALUE_KIND_REF) ||
                    (p_alternative->value_kind != FLOW_VALUE_KIND_PTR && p_alternative->value_kind != FLOW_VALUE_KIND_REF))
            {
                continue;
            }

            /* a REF is the object itself, except on an array expression where it decays to a pointer */
            if (p_alternative->value_kind == FLOW_VALUE_KIND_REF && !type_is_array(&p_obj->type))
            {
                flow_check_exiting_object_r(ctx, p_target, p_visited, root_name, root_is_pointer, is_return, marker);
                continue;
            }

            /* an array parameter is a pointer: what it refers to belongs to the caller */
            if (p_alternative->value_kind == FLOW_VALUE_KIND_REF && (p_obj->type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER))
            {
                /*
                    char* f(char buffer[2]) {
                        buffer[0] = 0;
                        return buffer;
                    }
                */
                continue;
            }

            int line = 0;

            /* an _Owner pointer may be left released, but what a live pointee holds still reaches the caller (issue #512) */
            if (type_is_owner(&p_obj->type))
            {
                if (!flow_object_leaves_in_state(ctx, p_target, FLOW_LEAF_ENDED, p_alternative->p_origin_map, true, false, &line, NULL, NULL))
                {
                    if (!name_built)
                    {
                        if (root_is_pointer)
                        {
                            flow_param_member_name_to_string(root_name, p_obj->member_designator, &name_ss);
                        }
                        else
                        {
                            ss_fprintf(&name_ss, "%s", p_obj->member_designator ? p_obj->member_designator : root_name);
                        }
                        name_built = true;
                        name = name_ss.c_str ? name_ss.c_str : root_name;
                    }
                    flow_check_exiting_object_r(ctx, p_target, p_visited, name, true, is_return, marker);
                }
                continue;
            }

            enum diagnostic_id id = W_FLOW_LIFETIME_ENDED;
            const char* state = "an object whose lifetime has ended";

            if (!flow_object_leaves_in_state(ctx, p_target, FLOW_LEAF_ENDED, p_alternative->p_origin_map, true, false, &line, NULL, NULL))
            {
                /* a buffer (no members) is not tracked per element */
                id = W_FLOW_PARAM_UNINITIALIZED_AT_EXIT;
                state = "a possibly uninitialized object";
                if (p_target->members.head == NULL ||
                        !flow_object_leaves_in_state(ctx, p_target, FLOW_LEAF_UNINITIALIZED, p_alternative->p_origin_map, true, false, &line, NULL, NULL))
                {
                    if (!name_built)
                    {
                        if (root_is_pointer)
                        {
                            flow_param_member_name_to_string(root_name, p_obj->member_designator, &name_ss);
                        }
                        else
                        {
                            ss_fprintf(&name_ss, "%s", p_obj->member_designator ? p_obj->member_designator : root_name);
                        }
                        name_built = true;
                        name = name_ss.c_str ? name_ss.c_str : root_name;
                    }
                    flow_check_exiting_object_r(ctx, p_target, p_visited, name, true, is_return, marker);
                    continue;
                }
            }

            const int marker_line = marker->p_token_begin ? marker->p_token_begin->line : 0;
            if (!flow_finding_already_reported(ctx, p_obj, marker_line, id) &&
                    !(is_return && flow_finding_already_reported(ctx, p_target, marker_line, id)))
            {
                if (!name_built)
                {
                    if (root_is_pointer)
                    {
                        flow_param_member_name_to_string(root_name, p_obj->member_designator, &name_ss);
                    }
                    else
                    {
                        ss_fprintf(&name_ss, "%s", p_obj->member_designator ? p_obj->member_designator : root_name);
                    }
                    name_built = true;
                    name = name_ss.c_str ? name_ss.c_str : root_name;
                }
                diagnostic(id, ctx->ctx, NULL, marker,
                           is_return ?
                           "returned '%s' points to %s (see line %d)" :
                           "'%s' points to %s after the function returns (see line %d)",
                           name, state, line);
            }
        }

        ss_close(&name_ss);
    }
}

/* must run after the exit's end of lifetime */
static void flow_check_exiting_objects(struct flow_ctx* ctx,
                                       const struct expression* _Opt p_return_expression,
                                       const struct marker* marker)
{
    if (p_return_expression != NULL)
    {
        struct object_set visited = { 0 };
        struct osstream return_ss = { 0 };
        flow_expression_to_string(p_return_expression, &return_ss);
        const struct marker return_marker = expression_to_marker(p_return_expression);
        flow_check_exiting_object_r(ctx, &p_return_expression->object, &visited, return_ss.c_str ? return_ss.c_str : "", false, true, &return_marker);
        ss_close(&return_ss);
        object_set_destroy(&visited);
    }

    /* file scope objects the function used are in the map */
    struct flow_branch_entries it = flow_branch_entries_begin(ctx->p_current_flow_branch, NULL);
    for (const struct flow_key_alternatives* e; (e = flow_branch_entries_next(&it)) != NULL;)
    {
        const uintptr_t key = (uintptr_t)e->p_obj_key;
        if (key != UNINITIALIZED_VALUE &&
                key != ANY_VALUE &&
                e->p_obj_key->parent == NULL &&
                e->p_obj_key->member_designator != NULL &&
                e->p_obj_key->member_designator[0] != '\0' &&
                !(e->p_obj_key->type.storage_class_specifier_flags & (STORAGE_SPECIFIER_PARAMETER | STORAGE_SPECIFIER_BLOCK_SCOPE)))
        {
            struct object_set visited = { 0 };
            flow_check_exiting_object_r(ctx, e->p_obj_key, &visited, e->p_obj_key->member_designator, false, false, marker);
            object_set_destroy(&visited);

            /* 1.1.6: like a parameter's pointee, no owner is left moved */
            flow_check_non_dtor_param_owner_not_consumed_at_exit(ctx,
                                                                 &e->p_obj_key->type,
                                                                 e->p_obj_key,
                                                                 e->p_obj_key->member_designator,
                                                                 marker,
                                                                 marker->p_token_begin,
                                                                 false,
                                                                 false,
                                                                 false,
                                                                 NULL);
        }
    }

    struct function_declarator* p_fd = ctx->p_current_function_declarator;

    if (p_fd != NULL &&
            p_fd->parameter_type_list_opt != NULL &&
            p_fd->parameter_type_list_opt->parameter_list != NULL)
    {
        for (struct parameter_declaration* p_param = p_fd->parameter_type_list_opt->parameter_list->head;
                p_param;
                p_param = p_param->next)
        {
            if (p_param->declarator == NULL ||
                    !type_is_pointer(&p_param->declarator->object.type) ||
                    type_is_pointed_dtor(&p_param->declarator->object.type) ||
                    type_is_owner(&p_param->declarator->object.type))
            {
                continue;
            }

            const struct type* p_param_type = &p_param->declarator->object.type;
            const char* param_name = p_param->declarator->name_opt ? p_param->declarator->name_opt->lexeme : "";

            const struct flow_key_alternatives* p_alternatives =
                flow_branch_search_up(ctx->p_current_flow_branch, &p_param->declarator->object);

            for (int i = 0; p_alternatives != NULL && i < p_alternatives->alternatives.size; i++)
            {
                const struct flow_alternative* p_alternative = p_alternatives->alternatives.data[i]; //lint 33
                const struct object* p_pointee = p_alternative->value.p;
                int line = 0;

                /* p = &local; is not the caller's object */
                if (p_alternative->value_kind != FLOW_VALUE_KIND_PTR ||
                        p_pointee == NULL ||
                        flow_object_leaves_in_state(ctx, p_pointee, FLOW_LEAF_ENDED, ctx->p_current_flow_branch, false, false, &line, NULL, NULL))
                {
                    continue;
                }

                /* _Out and _Clear have their own exit checks */
                if (ctx->ctx->options.enable_cake_contracts && /* a contract: standard code assumes nothing */
                        p_pointee->members.head != NULL &&
                        !type_is_pointed_out(p_param_type) &&
                        !type_is_pointed_clear(p_param_type) &&
                        flow_object_leaves_in_state(ctx, p_pointee, FLOW_LEAF_UNINITIALIZED, ctx->p_current_flow_branch, false, false, &line, NULL, NULL))
                {
                    diagnostic(W_FLOW_PARAM_UNINITIALIZED_AT_EXIT, ctx->ctx, NULL, marker,
                               "'%s' points to a possibly uninitialized object after the function returns (see line %d)",
                               param_name, line);
                }

                struct object_set visited = { 0 };
                flow_check_exiting_object_r(ctx, p_pointee, &visited, param_name, true, false, marker);
                object_set_destroy(&visited);
            }
        }
    }
}

static void flow_check_function_exit(struct flow_ctx* ctx, struct jump_statement* p_jump_statement)
{
    if (ctx->stopped)
        return;

    flow_exit_block_visit_defer_list(ctx,
                                     &p_jump_statement->defer_list,
                                     p_jump_statement->first_token);


    const struct marker marker =
    {
        .p_token_begin = p_jump_statement->first_token,
        .p_token_end = p_jump_statement->first_token
    };

    /* Must run before flow_defer_list_set_end_of_lifetime: the exit's defer list includes the function's own parameters, so ending their lifetime first poisons the lookups this check depends on, silently skipping it on early-return paths (user-reported: a freed p->name left dangling, unreported). */
    flow_check_write_qualified_params_at_exit(ctx, &marker, p_jump_statement->first_token);

    flow_defer_list_set_end_of_lifetime(ctx,
                                        &p_jump_statement->defer_list,
                                        p_jump_statement->first_token);

    flow_check_exiting_objects(ctx, p_jump_statement->expression_opt, &marker);
}

static void flow_visit_jump_statement(struct flow_ctx* ctx, struct jump_statement* p_jump_statement)
{
    
    try
    {
        if (ctx->p_current_flow_branch == NULL)
        {
            bug();
            throw;
        }

        ctx->p_pending_ended_report_obj = NULL;

        if (p_jump_statement->first_token->type == TK_KEYWORD_CAKE_THROW)
        {
            if (ctx->p_throw_join_map == NULL)
            {
                bug();                
                throw;
            }
            
            /* One snapshot map per throw */
            struct flow_branch* p_throw_join = ctx->p_throw_join_map;
            struct flow_branch* p_throw_snapshot =
                flow_ctx_arena_new(ctx, p_throw_join,
                                    FLOW_BRANCH_THROW_JOIN);

            /* the defers of the scopes the jump leaves run first: the join gets the state after them */
            flow_exit_block_visit_defer_list(ctx, &p_jump_statement->defer_list,
                                             p_jump_statement->first_token);

            flow_defer_list_set_end_of_lifetime(ctx, &p_jump_statement->defer_list,
                                                p_jump_statement->first_token);

            if (flow_branch_accumulate_into_join(p_throw_join,
                                                 ctx->p_current_flow_branch,
                                                 p_throw_snapshot, false, ctx->throw_join_reached) != 0)
            {
                flow_stop_out_of_memory(ctx);
            }
            ctx->throw_join_reached = true;

            if (ctx->p_current_flow_branch != NULL)
            {
                ctx->p_current_flow_branch->is_unreachable = true;
            }
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_RETURN)
        {
            ctx->function_has_return = true;
            if (p_jump_statement->expression_opt)
            {
                const struct expression* p_saved_owner_sink = ctx->p_owner_sink;
                ctx->p_owner_sink = ctx->p_return_type != NULL ? flow_owner_sink_of(ctx->p_return_type, p_jump_statement->expression_opt) : NULL;
                flow_visit_expression(ctx, p_jump_statement->expression_opt);
                ctx->p_owner_sink = p_saved_owner_sink;

                if (ctx->p_return_type == NULL)
                {
                    bug();
                    throw;
                }

                struct object param_object = { 0 };
                flow_make_object(ctx, ctx->p_return_type, &param_object, MAKE_STATE_UNITIALIZED);
                flow_check_object_init_assigment(ctx, p_jump_statement->expression_opt, &param_object, &p_jump_statement->expression_opt->object, INIT_RETURN, false, false);
                flow_forget_array_rests_in(ctx, &param_object);
                object_destroy(&param_object);

                struct function_declarator* p_returning = ctx->p_current_function_declarator;
                if (p_returning != NULL && p_returning->p_compile_assert != NULL)
                {
                    struct flow_branch* p_return_scratch =
                        flow_ctx_arena_new(ctx, ctx->p_current_flow_branch, FLOW_BRANCH_MERGE_TEMP);
                    if (p_return_scratch != NULL)
                        flow_check_function_compile_asserts(ctx, p_return_scratch, p_returning, p_jump_statement->expression_opt, true);
                }
            }

            flow_check_function_exit(ctx, p_jump_statement);

            if (ctx->p_current_flow_branch != NULL)
            {
                ctx->p_current_flow_branch->is_unreachable = true;
            }
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_CONTINUE)
        {
            /* defers first, as for throw */
            flow_exit_block_visit_defer_list(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);
            flow_defer_list_set_end_of_lifetime(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);

            if (ctx->p_continue_join_map != NULL)
            {
                /* one snapshot per continue, as for throw: the body map becomes unreachable below */
                struct flow_branch* p_continue_join = ctx->p_continue_join_map;
                struct flow_branch* p_continue_snapshot =
                    flow_ctx_arena_new(ctx, p_continue_join,
                                          FLOW_BRANCH_CONTINUE_JOIN);

                if (flow_branch_accumulate_into_join(p_continue_join,
                                                     ctx->p_current_flow_branch,
                                                     p_continue_snapshot, false, ctx->continue_join_reached) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                ctx->continue_join_reached = true;
            }

            if (ctx->p_current_flow_branch != NULL)
            {
                ctx->p_current_flow_branch->is_unreachable = true;
            }
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_BREAK)
        {
            /* defers first, as for throw */
            flow_exit_block_visit_defer_list(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);
            flow_defer_list_set_end_of_lifetime(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);

            if (ctx->p_break_join_map != NULL && !ctx->switch_case_dead)
            {
                if (flow_branch_accumulate_into_join(ctx->p_break_join_map, ctx->p_current_flow_branch, NULL, false, ctx->break_join_reached) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
                ctx->break_join_reached = true;
            }

            if (ctx->p_current_flow_branch != NULL)
            {
                ctx->p_current_flow_branch->is_unreachable = true;
            }
        }
        else if (p_jump_statement->first_token->type == TK_KEYWORD_GOTO)
        {
            assert(p_jump_statement->label != NULL);

            struct flow_branch* p_goto_branch = ctx->p_current_flow_branch;

            /* defers first, as for throw */
            flow_exit_block_visit_defer_list(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);
            flow_defer_list_set_end_of_lifetime(ctx, &p_jump_statement->defer_list, p_jump_statement->first_token);

            bool found = false;
            for (int i = 0; i < ctx->labels_size; i++)
            {
                if (strcmp(ctx->labels[i].label_name, p_jump_statement->label->lexeme) == 0) //lint 33 assert line 11215
                {
                    if (flow_branch_accumulate_into_join(ctx->labels[i].p_flow_branch,
                                                         ctx->p_current_flow_branch, NULL, true, false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    found = true;
                    break;
                }
            }

            if (!found &&
                    ctx->labels_size < (int)(sizeof(ctx->labels) / sizeof(ctx->labels[0])))
            {
                /* the label holds a snapshot of every arriving path: under the arm of this goto, the values of the other paths would be incompatible with it */
                struct flow_branch* p_label_root = p_goto_branch;
                while (p_label_root->p_parent_map != NULL)
                    p_label_root = p_label_root->p_parent_map;

                struct flow_branch* p_label_map =
                    flow_ctx_arena_new(ctx, p_label_root, FLOW_BRANCH_GOTO_LABEL);

                if (p_label_map == NULL) throw;
                
                /*
                    Snapshot state at this goto into the label's map, as later jumps do
                    (flow_branch_accumulate_into_join): the parent chain keeps changing.
                */
                if (flow_branch_accumulate_into_join(p_label_map, ctx->p_current_flow_branch, NULL, true, false) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }

                ctx->labels[ctx->labels_size].label_name = p_jump_statement->label->lexeme; //lint 33 assert line 11215
                ctx->labels[ctx->labels_size].p_flow_branch = p_label_map;
                ctx->labels_size++;
                
            }

            if (ctx->p_current_flow_branch != NULL)
            {
                ctx->p_current_flow_branch->is_unreachable = true;
            }
        }
        else
        {
            assert(false);
        }

        if (p_jump_statement->p_lint_token)
        {
            flow_check_dianostic_suppression(ctx, p_jump_statement->p_lint_token);
        }
    }
    catch
    {
    }    
}

static void flow_visit_labeled_statement(struct flow_ctx* ctx, struct labeled_statement* p_labeled_statement)
{
    flow_visit_label(ctx, p_labeled_statement->label);
    flow_visit_statement(ctx, p_labeled_statement->statement);
}

static void flow_visit_primary_block(struct flow_ctx* ctx, struct primary_block* p_primary_block)
{
    if (p_primary_block->compound_statement)
    {
        flow_visit_compound_statement(ctx, p_primary_block->compound_statement);
    }
    else if (p_primary_block->iteration_statement)
    {
        flow_visit_iteration_statement(ctx, p_primary_block->iteration_statement);
    }
    else if (p_primary_block->selection_statement)
    {
        flow_visit_selection_statement(ctx, p_primary_block->selection_statement);
    }
    else if (p_primary_block->try_statement)
    {
        flow_visit_try_statement(ctx, p_primary_block->try_statement);
    }
}

static void flow_visit_unlabeled_statement(struct flow_ctx* ctx, struct unlabeled_statement* p_unlabeled_statement)
{
    if (p_unlabeled_statement->primary_block)
    {
        flow_visit_primary_block(ctx, p_unlabeled_statement->primary_block);
    }
    else if (p_unlabeled_statement->expression_statement)
    {
        flow_visit_expression_statement(ctx, p_unlabeled_statement->expression_statement);
    }
    else if (p_unlabeled_statement->defer_statement)
    {
        /* nothing */
    }
    else if (p_unlabeled_statement->jump_statement)
    {
        flow_visit_jump_statement(ctx, p_unlabeled_statement->jump_statement);
    }
    else
    {
        assert(false);
    }
}

static void flow_visit_statement(struct flow_ctx* ctx, struct statement* p_statement)
{
    if (ctx->stopped)
        return;

    if (p_statement->labeled_statement)
    {
        flow_visit_labeled_statement(ctx, p_statement->labeled_statement);
    }
    else if (p_statement->unlabeled_statement)
    {
        flow_visit_unlabeled_statement(ctx, p_statement->unlabeled_statement);
    }
}

static void flow_visit_label(struct flow_ctx* ctx, const struct label* p_label)
{
    try
    {
        if (p_label->p_identifier_opt)
        {
            for (int i = 0; i < ctx->labels_size; i++)
            {
                if (strcmp(ctx->labels[i].label_name, p_label->p_identifier_opt->lexeme) == 0)
                {
                    /*
                        A label is reached by goto (already in p_flow_branch) or by fall-through:
                        union both.
                    */
                    if (flow_branch_accumulate_into_join(ctx->labels[i].p_flow_branch, ctx->p_current_flow_branch, NULL, true, false) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                    ctx->p_current_flow_branch = ctx->labels[i].p_flow_branch;
                    break;
                }
            }
        }
        else
        {
            /* case/default — always start from the pre-switch state */
            if (ctx->p_initial_map == NULL)
            {
                return;
            }

            /*
                The previous case falls through into this label unless it ended with a jump
                (unreachable) or there is no previous case (still the switch body map).
            */
            struct flow_branch* p_fallthrough = ctx->p_current_flow_branch;
            if (p_fallthrough != NULL &&
                (ctx->switch_case_dead ||
                 p_fallthrough->is_unreachable ||
                 (p_fallthrough->kind == FLOW_BRANCH_SWITCH_BODY && p_fallthrough->p_parent_map == ctx->p_initial_map)))
            {
                p_fallthrough = NULL;
            }

            /* a fall-through from a live case still reaches a non-matching label */
            ctx->switch_case_dead = ctx->switch_is_constant &&
                p_label != ctx->p_switch_live_label &&
                p_fallthrough == NULL;

            if (p_label->constant_expression == NULL)
            {
                /*
                    `default:` needs its own child map: reusing p_initial_map corrupts it
                    when the body ends with a jump.
                */
                struct flow_branch* p_default_map =
                    flow_ctx_arena_new(ctx, ctx->p_initial_map, FLOW_BRANCH_DEFAULT);
                if (p_default_map != NULL && p_fallthrough != NULL)
                {
                    if (flow_branch_accumulate_into_join(p_default_map, p_fallthrough, NULL, false, true) != 0)
                    {
                        flow_stop_out_of_memory(ctx);
                    }
                }
                ctx->p_current_flow_branch = p_default_map;
                return;
            }

            /* case N: — create a child map that records the switch variable == N */
            struct flow_branch* p_case_map =
                flow_ctx_arena_new(ctx,
                                   ctx->p_initial_map,
                                   FLOW_BRANCH_CASE);

            if (p_case_map == NULL)
            {
                throw;
            }

            /*
                The condition refers to an object through each of its REFs. On the
                paths of a REF its object is the case value; the values of that
                object on the paths of the other REFs stay as they were.
            */
            const struct flow_key_alternatives* p_condition_entry =
                ctx->p_switch_condition != NULL && object_has_constant_value(&p_label->constant_expression->object) ?
                flow_branch_search_up(ctx->p_initial_map, &ctx->p_switch_condition->object) : NULL;

            for (int ref_index = 0; p_condition_entry != NULL && ref_index < p_condition_entry->alternatives.size; ref_index++)
            {
                const struct flow_alternative* p_ref = p_condition_entry->alternatives.data[ref_index]; //lint 33
                if (p_ref->value_kind != FLOW_VALUE_KIND_REF || p_ref->value.p == NULL)
                {
                    continue;
                }

                /* read before the entry of the case map is added: the values before the switch */
                const struct flow_key_alternatives* p_before_entry = flow_branch_search_up(ctx->p_initial_map, p_ref->value.p);

                struct flow_key_alternatives* p_case_entry = flow_ctx_find_add(ctx, p_case_map, p_ref->value.p);
                if (p_case_entry == NULL)
                    return; /* no entry to seed for this case */

                struct flow_alternative case_value =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = object_to_signed_long_long(&p_label->constant_expression->object)},
                    .value_relation = FLOW_RELATION_EQUAL,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = p_case_map,
                    /* only on the paths of this REF */
                    .p_narrowed_from = flow_branch_is_ancestor_or_self(p_ref->p_origin_map, p_case_map) ? NULL : p_ref->p_origin_map,
                    .p_origin_token = p_label->constant_expression->first_token
                };
                bool any_value_takes_case = false;

                for (int value_index = 0; p_before_entry != NULL && value_index < p_before_entry->alternatives.size; value_index++)
                {
                    const struct flow_alternative* p_value = p_before_entry->alternatives.data[value_index]; //lint 33
                    if (!flow_ref_sees_value(p_ref, p_value))
                    {
                        /* on another path of the object: this REF does not read it */
                        if (flow_alternatives_add(&p_case_entry->alternatives, p_value) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                        continue;
                    }

                    /* seen by this REF: it stays on the paths where the condition refers to another object */
                    for (int other_index = 0; other_index < p_condition_entry->alternatives.size; other_index++)
                    {
                        const struct flow_alternative* p_other_ref = p_condition_entry->alternatives.data[other_index]; //lint 33
                        if (other_index == ref_index ||
                            p_other_ref->value_kind != FLOW_VALUE_KIND_REF ||
                            p_other_ref->value.p == NULL ||
                            p_other_ref->value.p == p_ref->value.p)
                        {
                            continue;
                        }
                        struct flow_alternative kept = *p_value;
                        if (kept.p_narrowed_from == NULL &&
                            !flow_branch_is_ancestor_or_self(p_other_ref->p_origin_map, p_case_map))
                        {
                            kept.p_narrowed_from = p_other_ref->p_origin_map;
                        }
                        if (flow_alternatives_add(&p_case_entry->alternatives, &kept) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                    }

                    /* as an `if` narrows: a value that can be N gives the case value on its own path, a value that cannot be N does not take this case */
                    if (flow_evaluate_alternative_against_constant(p_value, case_value.value.i, true) != 0)
                    {
                        struct flow_alternative narrowed = case_value;
                        if (narrowed.p_narrowed_from == NULL &&
                            p_value->p_origin_map != NULL &&
                            !flow_branch_is_ancestor_or_self(p_value->p_origin_map, p_case_map))
                        {
                            narrowed.p_narrowed_from = p_value->p_origin_map;
                        }
                        if (flow_alternatives_add(&p_case_entry->alternatives, &narrowed) != 0)
                        {
                            flow_stop_out_of_memory(ctx);
                        }
                        any_value_takes_case = true;
                    }
                }

                if (!any_value_takes_case && flow_alternatives_add(&p_case_entry->alternatives, &case_value) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            /* a fall-through brings values from paths of other cases: no side of an earlier branch holds then */
            if (p_fallthrough == NULL)
            {
                flow_branch_derive_implied_facts(p_case_map, ctx->p_initial_map);
            }

            if (p_fallthrough != NULL)
            {
                if (flow_branch_accumulate_into_join(p_case_map, p_fallthrough, NULL, false, true) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            ctx->p_current_flow_branch = p_case_map;
        }
    }
    catch
    {
    }
}

/* 'name', or the type when the object has no name (a pointee, a temporary). */
static void flow_print_object_name_or_type(struct osstream* ss, const struct object* _Opt p, const struct platform* target)
{
    if (p == NULL)
        ss_fprintf(ss, "?");
    else if (p->member_designator && p->member_designator[0])
        ss_fprintf(ss, "'%s'", p->member_designator);
    else
    {
        struct osstream type = { 0 };
        print_type_no_names(&type, &p->type, target);
        ss_fprintf(ss, "an object of type '%s'", type.c_str ? type.c_str : "");
        ss_close(&type);
    }
}


/*
    Stops the analysis of the current function when it tracks too many objects or
    values, reporting the object that holds most of them.
*/
static void flow_check_limits(struct flow_ctx* ctx, const struct token* p_token)
{
    const int FLOW_DEFAULT_MAX_TRACKED_OBJECTS = 100000;
    const int FLOW_MAX_VALUES = 1000000;

    if (ctx->stopped)
        return;

    const int values = flow_alternatives_live_count();
    if (values > FLOW_MAX_VALUES)
    {
        const struct object* p_largest = NULL;
        int largest = 0;
        struct flow_branch_entries it = flow_branch_entries_begin(ctx->p_current_flow_branch, NULL);
        for (const struct flow_key_alternatives* e; (e = flow_branch_entries_next(&it)) != NULL;)
        {
            if (e->alternatives.size > largest)
            {
                largest = e->alternatives.size;
                p_largest = e->p_obj_key;
            }
        }
        struct osstream name = { 0 };
        flow_print_object_name_or_type(&name, p_largest, &ctx->ctx->options.platform);

        const struct marker m = { .p_token_begin = p_token, .p_token_end = p_token };
        diagnostic(W_FLOW_NOT_DONE, ctx->ctx, NULL, &m,
                   "flow analysis of this function was not done: %d values tracked (limit %d), %s has %d of them here",
                   values, FLOW_MAX_VALUES, name.c_str ? name.c_str : "", largest);
        ss_close(&name);
        ctx->stopped = true;
        return;
    }

    int entries = 0;
    for (const struct flow_branch* p = ctx->p_current_flow_branch; p; p = p->p_parent_map)
        entries += p->num_of_entries;

    const int max_tracked_objects = ctx->ctx->options.flow_max_tracked_objects != 0 ?
        ctx->ctx->options.flow_max_tracked_objects : FLOW_DEFAULT_MAX_TRACKED_OBJECTS;

    if (entries <= max_tracked_objects)
        return;

    struct { const struct object* p_root; int count; } roots[16] = { 0 };
    struct flow_branch_entries it = flow_branch_entries_begin(ctx->p_current_flow_branch, NULL);
    for (const struct flow_key_alternatives* e; (e = flow_branch_entries_next(&it)) != NULL;)
    {
        const struct object* p_root = e->p_obj_key;
        while (p_root->parent)
            p_root = p_root->parent;
        for (int k = 0; k < 16; k++)
        {
            if (roots[k].p_root == NULL)
                roots[k].p_root = p_root;
            if (roots[k].p_root == p_root)
            {
                roots[k].count++;
                break;
            }
        }
    }

    int top = 0;
    for (int k = 1; k < 16; k++)
    {
        if (roots[k].count > roots[top].count)
            top = k;
    }

    struct osstream name = { 0 };
    flow_print_object_name_or_type(&name, roots[top].p_root, &ctx->ctx->options.platform);

    const struct marker m = { .p_token_begin = p_token, .p_token_end = p_token };
    diagnostic(W_FLOW_NOT_DONE, ctx->ctx, NULL, &m,
               "flow analysis of this function was not done: %d objects tracked (limit %d), %d of them are parts of %s",
               entries, max_tracked_objects, roots[top].count, name.c_str ? name.c_str : "");
    ss_close(&name);
    ctx->stopped = true;
}

static void flow_visit_block_item(struct flow_ctx* ctx, struct block_item* p_block_item)
{
    if (ctx->stopped)
        return;

    if (p_block_item->declaration)
    {
        flow_visit_declaration(ctx, p_block_item->declaration);
    }
    else if (p_block_item->unlabeled_statement)
    {
        flow_visit_unlabeled_statement(ctx, p_block_item->unlabeled_statement);
    }
    else if (p_block_item->label)
    {
        flow_visit_label(ctx, p_block_item->label);
    }

    flow_check_limits(ctx, p_block_item->first_token);
}

static void flow_visit_block_item_list(struct flow_ctx* ctx, struct block_item_list* p_block_item_list)
{
    struct block_item* p_block_item = p_block_item_list->head;

    /* Warn once per run of dead code (map is_unreachable until a label). */
    bool warned_unreachable = false;

    while (p_block_item)
    {
        /* a block nested in dead code was already reported by the enclosing one */
        if (!warned_unreachable &&
                p_block_item->label == NULL &&
                ctx->p_current_flow_branch != NULL &&
                ctx->p_current_flow_branch->is_unreachable &&
                !(ctx->p_current_flow_branch->p_parent_map != NULL && ctx->p_current_flow_branch->p_parent_map->is_unreachable))
        {
            const struct marker m =
            {
                .p_token_begin = p_block_item->first_token,
                .p_token_end = p_block_item->first_token
            };
            diagnostic(W_FLOW_UNREACHABLE_CODE, ctx->ctx, NULL, &m, "unreachable code");
            warned_unreachable = true;
        }

        flow_visit_block_item(ctx, p_block_item);

        if (p_block_item->label != NULL &&
                ctx->p_current_flow_branch != NULL &&
                !ctx->p_current_flow_branch->is_unreachable)
        {
            /*
                label arrival (goto and/or fall-through) made the map
                live again; a later jump can start a new dead-code run
            */
            warned_unreachable = false;
        }

        p_block_item = p_block_item->next;
    }
}

static void flow_visit_pragma_declaration(struct flow_ctx* ctx, struct pragma_declaration* p_pragma_declaration)
{
    execute_pragma_declaration(ctx->ctx, p_pragma_declaration);
}

/* the objects p_object stands for: itself, or the objects its REFs reach */
static void object_static_debug_collect(struct flow_ctx* ctx, const struct object* p_object, struct flow_debug_filter* p_filter, int depth)
{
    if (depth > 10)
        return;

    /* a struct is shown with its members: the filter also matches the objects inside it */
    const struct flow_key_alternatives* p_entry = flow_branch_search_up(ctx->p_current_flow_branch, p_object);
    bool has_value = p_entry == NULL;
    for (int i = 0; p_entry != NULL && i < p_entry->alternatives.size; i++)
    {
        const struct flow_alternative* a = p_entry->alternatives.data[i]; //lint 33
        if (a->value_kind == FLOW_VALUE_KIND_REF && a->value.p != p_object)
        {
            if (a->value.p != NULL)
                object_static_debug_collect(ctx, a->value.p, p_filter, depth + 1);
        }
        else
        {
            has_value = true;
        }
    }

    if (has_value && p_filter->count < (int)(sizeof p_filter->data / sizeof p_filter->data[0]))
    {
        for (int i = 0; i < p_filter->count; i++)
        {
            if (p_filter->data[i] == p_object)
                return;
        }
        p_filter->data[p_filter->count++] = p_object;
    }
}

static void check_object_true(struct flow_ctx* ctx, const struct object* p_object, const struct flow_alternative* _Opt p_ref, const struct token* p_position_token, const char* _Opt p_argument, const char* _Opt p_contract)
{
    struct flow_key_alternatives* p_entry = flow_branch_search_up(ctx->p_current_flow_branch, p_object);
    if (p_entry == NULL)
        return;

    for (int i = 0; i < p_entry->alternatives.size; i++)
    {
        const struct flow_alternative* alt = p_entry->alternatives.data[i]; //lint 33
        if (p_ref != NULL && !flow_ref_sees_value(p_ref, alt))
        {
            continue;
        }
        if (alt->value_kind == FLOW_VALUE_KIND_REF)
        {
            check_object_true(ctx, alt->value.p, alt, p_position_token, p_argument, p_contract);
            continue;
        }

        if (!flow_alternative_is_true(alt))
        {
            struct osstream ss = { 0 };
            flow_explain_alternative_not_true(&ss, alt, p_position_token->line);
            /*
                Warning 67 (configurable, suppressible with //lint), not error 1080
                (logical-or-per-path.c).
            */
            /* the conditions assumed along the way are printed as "Assuming ..." notes */
            bool reported = false;
            if (p_argument != NULL && p_contract != NULL)
            {
                reported = diagnostic(W_COMPILE_ASSERT_UNPROVEM, ctx->ctx, p_position_token, NULL,
                                      "argument '%s' %s the contract %s",
                                      p_argument, flow_alternative_is_false(alt) ? "does not adhere to" : "may not adhere to", p_contract);
            }
            else
            {
                reported = diagnostic(W_COMPILE_ASSERT_UNPROVEM, ctx->ctx,
                                      p_position_token, NULL, "compile_assert failed: %s", empty_if_null(ss.c_str));
            }
            if (reported)
            {
                flow_diagnose_map_path(ctx, alt->p_origin_map, ctx->p_current_flow_branch);
            }
            ss_close(&ss);
        }
    }
}

static void flow_visit_compile_assert(struct flow_ctx* ctx, const struct static_assertion* p_static_assertion, const struct expression* p_expression)
{
    check_object_true(ctx,
                      &p_expression->object,
                      NULL,
                      p_static_assertion->first_token,
                      NULL,
                      NULL);
}

static void flow_visit_static_assertion(struct flow_ctx* ctx, struct static_assertion* p_static_assertion)
{
    struct expression* p_expression = p_static_assertion->constant_expression;

    if (p_static_assertion->first_token->type == TK_KEYWORD_RUNTIME_ASSERT)
    {
        /*
            _Assert(cond) assumes nothing: cond is visited like an expression
            statement and both arms continue.
        */
        if (p_expression)
            flow_visit_expression(ctx, p_expression);
        return;
    }

    const bool t2 = ctx->expression_is_not_evaluated;
    ctx->expression_is_not_evaluated = true;

    if (p_expression)
        flow_visit_expression(ctx, p_expression);

    ctx->expression_is_not_evaluated = t2; /* restore */

    /* a loop's first pass only warms up state; print on the reporting pass */
    if ((p_static_assertion->first_token->type == TK_KEYWORD_CAKE_STATIC_DEBUG ||
            p_static_assertion->first_token->type == TK_KEYWORD_CAKE_STATIC_DEBUG_EX) &&
            ctx->iteration_pass != 1)
    {
        flow_static_debug_header(ctx, p_static_assertion->first_token);
        /* static_debug() and static_debug(0) print the whole map */
        if (p_expression == NULL || object_is_zero(&p_expression->object))
        {
            flow_branch_raw_dump(ctx->p_current_flow_branch, &ctx->flow_branch_arena, !ctx->ctx->options.color_disabled, NULL);
        }
        else
        {
            flow_expression_static_debug(ctx, p_expression);
        }
    }
    else if (p_static_assertion->first_token->type == TK_KEYWORD__COMPILE_ASSERT && p_expression)
    {
        flow_visit_compile_assert(ctx, p_static_assertion, p_expression);
    }

    /*
        compile_assert's diagnostic is queued above, during flow analysis, so
        its `//lint N` has to be checked here at phase 2. parser.c checks the
        same token at phase 0, which is too early to see it.
    */
    if (p_static_assertion->p_lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_static_assertion->p_lint_token);
    }
}

#define FLOW_ALIAS_MAX_PARAMETERS 16
static int flow_alias_parameters(const struct function_declarator* _Opt p_function, const struct declarator* out[], int max);
static bool flow_alias_same_pointee(const struct declarator* a, const struct declarator* b);
static bool flow_alias_is_restrict(const struct declarator* p);

static void flow_seed_parameter(struct flow_ctx* ctx, struct parameter_declaration* p_parameter)
{
    if (p_parameter->declarator == NULL)
        return;

    ctx->p_parameter_being_initialized = p_parameter->declarator;
    flow_parameter_object_init(ctx,
                               &p_parameter->declarator->object,
                               &p_parameter->declarator->object.type,
                               p_parameter->declarator->object.member_designator,
                               p_parameter->declaration_specifiers->first_token);
    ctx->p_parameter_being_initialized = NULL;
}

/* the parameters of a function made at its entry (a definition already had them seeded by its declarator) */
static void flow_seed_parameters(struct flow_ctx* ctx, struct function_declarator* _Opt p_function_declarator)
{
    ctx->restrict_pointees_count = 0;
    if (p_function_declarator == NULL ||
        p_function_declarator->parameter_type_list_opt == NULL ||
        p_function_declarator->parameter_type_list_opt->parameter_list == NULL)
    {
        return;
    }

    for (struct parameter_declaration* p_parameter = p_function_declarator->parameter_type_list_opt->parameter_list->head;
         p_parameter;
         p_parameter = p_parameter->next)
    {
        if (p_parameter->declarator)
        {
            flow_seed_parameter(ctx, p_parameter);
        }
    }
}

/*
    All the ifs (same object) of the function, made at its entry: two pointer
    parameters, or a parameter and a file scope object the function uses, may
    be the same object. restrict says they are not; two _Owner own different
    objects; two const views only read.
*/
/* the parameter seeding below is shared by the definition and the literal; p_function_opt (the declarator of a definition) has the file scope objects the function uses */
static void flow_create_parameter_same_objects(struct flow_ctx* ctx,
                                               const struct function_declarator* _Opt p_function_declarator,
                                               const struct declarator* p_function_opt)
{
    const struct declarator* params[FLOW_ALIAS_MAX_PARAMETERS] = { 0 };
    const int params_count = flow_alias_parameters(p_function_declarator, params, FLOW_ALIAS_MAX_PARAMETERS);

    for (int i = 0; i < params_count; i++)
    {
        for (int j = i + 1; j < params_count; j++)
        {
            const bool both_owner = type_is_owner(&params[i]->object.type) && type_is_owner(&params[j]->object.type);
            const bool both_const_views =
                flow_dest_pointee_is_const(&params[i]->object.type) && !type_is_owner(&params[i]->object.type) &&
                flow_dest_pointee_is_const(&params[j]->object.type) && !type_is_owner(&params[j]->object.type);
            /* an _Out pointee is a distinct object that must be initialized on its own */
            const bool any_out = type_is_pointed_out(&params[i]->object.type) || type_is_pointed_out(&params[j]->object.type);
            if (!flow_alias_is_restrict(params[i]) &&
                !flow_alias_is_restrict(params[j]) &&
                !any_out &&
                !both_owner &&
                !both_const_views &&
                flow_alias_same_pointee(params[i], params[j]))
            {
                struct flow_key_alternatives* p_dest_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &params[j]->object);
                const struct flow_key_alternatives* p_src_entry = flow_branch_search_up(ctx->p_current_flow_branch, &params[i]->object);
                for (int k = 0; p_dest_entry != NULL && p_src_entry != NULL && k < p_src_entry->alternatives.size; k++)
                {
                    const struct flow_alternative* p_src_alternative = p_src_entry->alternatives.data[k]; //lint 33
                    /* the own pointee of params[i]: not one it got from an earlier pair */
                    if (p_src_alternative->value_kind == FLOW_VALUE_KIND_PTR &&
                        p_src_alternative->value_relation == FLOW_RELATION_EQUAL &&
                        p_src_alternative->value.p != NULL &&
                        flow_same_object_side_of(ctx, p_src_alternative->p_origin_map) == NULL)
                    {
                        flow_add_same_object_target(ctx, p_dest_entry, p_src_alternative->value.p, params[j]->name_opt, true,
                                                    params[j]->name_opt ? params[j]->name_opt->lexeme : "",
                                                    params[i]->name_opt ? params[i]->name_opt->lexeme : "");
                    }
                }
            }
        }
    }

    /* a parameter may point to a file scope object the function uses: f(&g); an _Owner cannot own one */
    const struct declarator* p_function = p_function_opt;
    for (int i = 0; p_function != NULL && i < params_count; i++)
    {
        if (flow_alias_is_restrict(params[i]) || type_is_owner(&params[i]->object.type))
        {
            continue;
        }

        struct type pointed = type_remove_pointer(&params[i]->object.type);
        for (int g = 0; g < p_function->used_globals_count; g++)
        {
            const struct declarator* p_global = p_function->used_globals[g]; //lint 33
            if (p_global == NULL ||
                type_is_pointer(&p_global->object.type) ||
                !type_is_same(&pointed, &p_global->object.type, false) ||
                (type_is_const_or_constexpr(&p_global->object.type) && !type_is_const(&pointed)))
            {
                /* a pointer to non-const cannot point to a const object */
                continue;
            }

            /* seeded as on its first use */
            struct flow_key_alternatives* p_global_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &p_global->object);
            if (p_global_entry != NULL && p_global_entry->alternatives.size == 0)
            {
                struct flow_alternative a =
                {
                    .value_kind = FLOW_VALUE_KIND_SIGNED,
                    .value = {.i = ANY_VALUE},
                    .value_relation = FLOW_RELATION_ANY,
                    .imaginary = FLOW_IMAGINARY_NONE,
                    .p_origin_map = ctx->p_current_flow_branch,
                    .p_origin_token = p_global->name_opt
                };
                if (flow_alternatives_add(&p_global_entry->alternatives, &a) != 0)
                {
                    flow_stop_out_of_memory(ctx);
                }
            }

            struct flow_key_alternatives* p_dest_entry = flow_ctx_find_add(ctx, ctx->p_current_flow_branch, &params[i]->object);
            if (p_dest_entry != NULL)
            {
                char global_name[100] = { 0 };
                snprintf(global_name, sizeof global_name, "&%s", p_global->name_opt ? p_global->name_opt->lexeme : "");
                flow_add_same_object_target(ctx, p_dest_entry, &p_global->object, params[i]->name_opt, true,
                                            params[i]->name_opt ? params[i]->name_opt->lexeme : "", global_name);
            }
        }
        type_destroy(&pointed);
    }
}

static void flow_visit_direct_declarator(struct flow_ctx* ctx, struct direct_declarator* p_direct_declarator)
{
    if (p_direct_declarator->function_declarator)
    {
        struct parameter_declaration* parameter = NULL;

        if (p_direct_declarator->function_declarator->parameter_type_list_opt &&
                p_direct_declarator->function_declarator->parameter_type_list_opt->parameter_list)
        {
            parameter = p_direct_declarator->function_declarator->parameter_type_list_opt->parameter_list->head;
        }

        ctx->parameter_list++;
        ctx->restrict_pointees_count = 0;

        while (parameter)
        {
            if (parameter->declarator)
            {
                flow_visit_declaration_specifiers(ctx, parameter->declaration_specifiers);
                flow_visit_declarator(ctx, parameter->declarator);
                flow_seed_parameter(ctx, parameter);
            }
            parameter = parameter->next;
        }

        ctx->parameter_list--;
    }
    else if (p_direct_declarator->array_declarator)
    {
        if (p_direct_declarator->array_declarator->assignment_expression)
        {
            flow_visit_expression(ctx, p_direct_declarator->array_declarator->assignment_expression);
        }
    }
}

static void flow_visit_declarator(struct flow_ctx* ctx, struct declarator* p_declarator)
{
    if (p_declarator->object.type.category != TYPE_CATEGORY_FUNCTION)
    {
        if (ctx->parameter_list > 1)
        {
            /*
                Parameters of a function-pointer parameter are not in scope:
                `void x_destroy(void (*f)(void * _Owner p))` adds f, not p.
            */
            return;
        }
    }

    if (p_declarator->direct_declarator)
    {
        flow_visit_direct_declarator(ctx, p_declarator->direct_declarator);
    }
}

static void flow_visit_init_declarator_list(struct flow_ctx* ctx, struct init_declarator_list* p_init_declarator_list)
{
    struct init_declarator* p_init_declarator = p_init_declarator_list->head;
    while (p_init_declarator)
    {
        flow_visit_init_declarator(ctx, p_init_declarator);
        p_init_declarator = p_init_declarator->next;
    }
}

static void flow_visit_member_declarator(struct flow_ctx* ctx, struct member_declarator* p_member_declarator)
{
    if (p_member_declarator->declarator)
    {
        flow_visit_declarator(ctx, p_member_declarator->declarator);
    }
}

static void flow_visit_member_declarator_list(struct flow_ctx* ctx, struct member_declarator_list* p_member_declarator_list)
{
    struct member_declarator* p_member_declarator = p_member_declarator_list->head;
    while (p_member_declarator)
    {
        flow_visit_member_declarator(ctx, p_member_declarator);
        p_member_declarator = p_member_declarator->next;
    }
}

static void flow_visit_member_declaration(struct flow_ctx* ctx, struct member_declaration* p_member_declaration)
{
    if (p_member_declaration->member_declarator_list_opt)
    {
        flow_visit_member_declarator_list(ctx, p_member_declaration->member_declarator_list_opt);
    }
}

static void flow_visit_member_declaration_list(struct flow_ctx* ctx, struct member_declaration_list* p_member_declaration_list)
{
    struct member_declaration* p_member_declaration = p_member_declaration_list->head;
    while (p_member_declaration)
    {
        flow_visit_member_declaration(ctx, p_member_declaration);
        p_member_declaration = p_member_declaration->next;
    }
}

static void flow_visit_struct_or_union_specifier(struct flow_ctx* ctx, struct struct_or_union_specifier* p_struct_or_union_specifier)
{
    flow_visit_member_declaration_list(ctx, &p_struct_or_union_specifier->member_declaration_list);
}

static void flow_visit_enumerator(struct flow_ctx* ctx, struct enumerator* p_enumerator)
{
    if (p_enumerator->constant_expression_opt)
    {
        flow_visit_expression(ctx, p_enumerator->constant_expression_opt);
    }
}

static void flow_visit_enumerator_list(struct flow_ctx* ctx, struct enumerator_list* p_enumerator_list)
{
    struct enumerator* current = p_enumerator_list->head;
    while (current)
    {
        flow_visit_enumerator(ctx, current);
        current = current->next;
    }
}

static void flow_visit_enum_specifier(struct flow_ctx* ctx, struct enum_specifier* p_enum_specifier)
{
    flow_visit_enumerator_list(ctx, &p_enum_specifier->enumerator_list);
}

static void flow_visit_type_specifier(struct flow_ctx* ctx, struct type_specifier* p_type_specifier)
{
    if (p_type_specifier->struct_or_union_specifier)
    {
        flow_visit_struct_or_union_specifier(ctx, p_type_specifier->struct_or_union_specifier);
    }

    if (p_type_specifier->enum_specifier)
    {
        flow_visit_enum_specifier(ctx, p_type_specifier->enum_specifier);
    }
}

static void flow_visit_type_specifier_qualifier(struct flow_ctx* ctx, struct type_specifier_qualifier* p_type_specifier_qualifier)
{
    if (p_type_specifier_qualifier->type_specifier)
    {
        flow_visit_type_specifier(ctx, p_type_specifier_qualifier->type_specifier);
    }
}

static void flow_visit_declaration_specifier(struct flow_ctx* ctx, struct declaration_specifier* p_declaration_specifier)
{
    if (p_declaration_specifier->type_specifier_qualifier)
    {
        flow_visit_type_specifier_qualifier(ctx, p_declaration_specifier->type_specifier_qualifier);
    }
}

static void flow_visit_declaration_specifiers(struct flow_ctx* ctx, struct declaration_specifiers* p_declaration_specifiers)
{
    struct declaration_specifier* p_declaration_specifier = p_declaration_specifiers->head;
    while (p_declaration_specifier)
    {
        flow_visit_declaration_specifier(ctx, p_declaration_specifier);
        p_declaration_specifier = p_declaration_specifier->next;
    }
}

static void flow_check_object_at_exit(struct flow_ctx* ctx,
                                      const struct type* p_type,
                                      const struct object* p_obj,
                                      const struct marker* marker,
                                      const struct token* p_exit_token,
                                      bool in_view,
                                      const char* _Opt p_root_name_opt,
                                      bool root_is_pointer)
{
    /* Under a _View ancestor, _Owner members are views: not reported at exit. */
    const bool view = in_view || type_is_view(p_type);

    if (p_obj->members.head)
    {
        for (const struct object* member = p_obj->members.head; member; member = member->next)
        {
            flow_check_object_at_exit(ctx,
                                      &member->type,
                                      member,
                                      marker,
                                      p_exit_token,
                                      view,
                                      p_root_name_opt,
                                      root_is_pointer);
        }
        return;
    }

    const bool is_owner = type_is_owner(&p_obj->type) && !view;

    const struct flow_key_alternatives* e = flow_branch_search_up(ctx->p_current_flow_branch, p_obj);
    if (e == NULL) return;

    /*
        One report per object at this exit, not per alternative. Joins (does
        not clear) the table: the return's own findings must survive.
    */
    flow_findings_join(ctx);
    const struct marker exit_marker =
    {
        .p_token_caret = p_exit_token,
        .p_token_begin = p_exit_token,
        .p_token_end = p_exit_token,
    };

    for (int i = 0; i < e->alternatives.size; i++)
    {
        const struct flow_alternative* p_alternative = e->alternatives.data[i]; //lint 33

        if (p_alternative->value_kind == FLOW_VALUE_KIND_REF)
        {
            /* IS THIS POSSIBLE? */
            if (p_alternative->value.p != p_obj)
            {
                flow_check_object_at_exit(ctx,
                                          p_type,
                                          p_alternative->value.p,
                                          marker,
                                          p_exit_token,
                                          view,
                                          p_root_name_opt,
                                          true);
                continue;
            }
        }

        /* a value whose origin conflicts with this path is not here to leak */
        if (is_owner &&
                p_alternative->imaginary != FLOW_IMAGINARY_MOVED &&
                p_alternative->imaginary != FLOW_IMAGINARY_ENDED &&
                flow_value_on_path(p_alternative, ctx->p_current_flow_branch))
        {
            /* ENDED (a _Dtor call) resolves an owner, like MOVED. */
            if (flow_alternative_is_zero(p_alternative) ||
                    p_alternative->value_relation == FLOW_RELATION_UNINITIALIZED)
            {
                /* UNINITIALIZED owns nothing: not a leak (owner-resource-074.c). */
            }
            else
            {
                const char* member_suffix = p_obj->member_designator ? p_obj->member_designator : "";
                /* Combine member_designator ('.m') with p_root_name_opt: 'p->m' or 'x.m'. */
                char object_name_buf[256] = { 0 } ;
                const char* object_name;
                if (p_root_name_opt != NULL && p_root_name_opt[0] != 0 &&
                        strcmp(p_root_name_opt, member_suffix) != 0)
                {
                    /*
                        A suffix without leading '.' is the root itself: don't concatenate
                        ('p.p').
                    */
                    if (member_suffix[0] == '.')
                    {
                        snprintf(object_name_buf, sizeof(object_name_buf), "%s%s%s", p_root_name_opt, root_is_pointer ? "->" : ".", member_suffix + 1);
                    }
                    else if (member_suffix[0] == '[')
                    {
                        /* an element: 'a[1]', '(*p)[1]' */
                        snprintf(object_name_buf, sizeof(object_name_buf), root_is_pointer ? "(*%s)%s" : "%s%s", p_root_name_opt, member_suffix);
                    }
                    else if (member_suffix[0] != 0)
                    {
                        object_name_buf[0] = 0;
                        snprintf(object_name_buf, sizeof(object_name_buf), "%s", member_suffix);
                    }
                    else
                    {
                        snprintf(object_name_buf, sizeof(object_name_buf), "%s", p_root_name_opt);
                    }
                    object_name = object_name_buf;
                }
                else
                {
                    object_name = member_suffix;
                }
                /*
                    W_FLOW_MISSING_DTOR (29), not 31: a leak is the inverse of
                    "used after lifetime ended", separately suppressible.
                */
                /* Report the leak at the exit point, where the fix goes. */
                struct osstream ss = { 0 };
                if (object_name[0] == '\0')
                    ss_fprintf(&ss, "unnamed parameter lifetime ended while still owning its resource");
                else
                    ss_fprintf(&ss, "'%s' lifetime ended while still owning its resource", object_name);
                flow_finding_record(ctx, p_obj, W_FLOW_MISSING_DTOR, &exit_marker,
                                    p_alternative, p_alternative->p_origin_map,
                                    ss.c_str ? ss.c_str : "");
                ss_close(&ss);
            }
        }

    }

    flow_findings_end(ctx);
}

static void flow_check_write_qualifier_placement(const struct flow_ctx* ctx,
                                                 const struct type* _Opt p_type,
                                                 const struct token* _Opt p_token)
{
    if (p_type == NULL || p_token == NULL)
        return;

    /* a function declarator: check its return type */
    if (type_is_function(p_type))
    {
        if (p_type->next != NULL)
        {
            flow_check_write_qualifier_placement(ctx, p_type->next, p_token);
        }
        return;
    }

    /* the qualifier on the declared object itself (non-pointer, or 'T * _Clear') is misplaced */
    if (type_is_clear(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE, ctx->ctx, p_token, NULL,
                   "_Clear qualifies the pointed object: write 'T * _Clear' as '_Clear T *'");
        return;
    }
    else if (type_is_dtor(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE, ctx->ctx, p_token, NULL,
                   "_Dtor qualifies the pointed object: write 'T * _Dtor' as '_Dtor T *'");
        return;
    }
    else if (type_is_out(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE, ctx->ctx, p_token, NULL,
                   "_Out qualifies the pointed object: write 'T * _Out' as '_Out T *'");
        return;
    }
    else if (type_is_uninit(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE, ctx->ctx, p_token, NULL,
                   "_Uninitialized qualifies the pointed object: write 'T * _Uninitialized' as '_Uninitialized T *'");
        return;
    }

    if (!type_is_pointer(p_type))
        return;

    /* only the declared pointer's own pointee can be written by contract: '_Out char* _Owner* r' qualifies '**r' (issue #554) */
    for (const struct type* p = p_type->next; p != NULL && type_is_pointer(p); p = p->next)
    {
        if (p->next == NULL)
            break;
        const char* name =
            type_is_clear(p->next) ? "_Clear" :
            type_is_dtor(p->next) ? "_Dtor" :
            type_is_out(p->next) ? "_Out" :
            type_is_uninit(p->next) ? "_Uninitialized" : NULL;
        if (name != NULL)
        {
            diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE, ctx->ctx, p_token, NULL,
                       "%s qualifies only the first pointed object: write 'T* %s* p', not '%s T** p'", name, name, name);
            return;
        }
    }

    if (!type_is_pointed_const(p_type))
        return;

    if (type_is_pointed_clear(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST, ctx->ctx, p_token, NULL,
                   "_Clear pointee cannot also be const");
    }
    else if (type_is_pointed_dtor(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST, ctx->ctx, p_token, NULL,
                   "_Dtor pointee cannot also be const");
    }
    else if (type_is_pointed_out(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST, ctx->ctx, p_token, NULL,
                   "_Out pointee cannot also be const");
    }
    else if (type_is_pointed_uninit(p_type))
    {
        diagnostic(C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST, ctx->ctx, p_token, NULL,
                   "_Uninitialized pointee cannot also be const");
    }
}

static void flow_check_write_qualifier_parameters(const struct flow_ctx* ctx, struct declarator* p_declarator)
{
    const struct param_list* p_param_list = type_get_func_or_func_ptr_params(&p_declarator->object.type);
    if (p_param_list == NULL)
    {
        return;
    }

    struct token* p_token = p_declarator->first_token_opt ? p_declarator->first_token_opt : p_declarator->name_opt;

    for (const struct param* p_current_parameter_type = p_param_list->head;
            p_current_parameter_type;
            p_current_parameter_type = p_current_parameter_type->next)
    {
        flow_check_write_qualifier_placement(ctx, &p_current_parameter_type->type, p_token);
    }
}

static void flow_check_write_qualifier_declarator(const struct flow_ctx* ctx, struct declarator* p_declarator)
{
    struct token* p_token = p_declarator->first_token_opt ? p_declarator->first_token_opt : p_declarator->name_opt;
    flow_check_write_qualifier_placement(ctx, &p_declarator->object.type, p_token);
}

/*
    The analysis of a function body, shared by the three kinds of function: a function
    definition, a local function (a definition inside another function) and a function
    literal. p_function_type is the type of the function; p_function is the declarator
    of the function (the abstract declarator of a literal, it has the file scope objects the
    function uses) and p_declaration_opt the definition, NULL for a literal.
*/
static void flow_analyze_function_body(struct flow_ctx* ctx,
                                       struct function_declarator* _Opt p_function_declarator,
                                       struct compound_statement* p_body,
                                       const struct type* p_function_type,
                                       const struct declarator* p_function,
                                       const struct declaration* p_declaration_opt,
                                       bool is_nested)
{
    struct type return_type = get_function_return_type(p_function_type);
    ctx->p_return_type = &return_type;
    ctx->p_current_function_declarator = p_function_declarator;
    const bool saved_function_has_return = ctx->function_has_return;
    ctx->function_has_return = false;

    /*
        The parameters of a top-level definition were seeded by its declarator; a nested
        one (local function, literal) is seeded here, in its own map.
    */
    if (is_nested || p_declaration_opt == NULL)
    {
        flow_seed_parameters(ctx, p_function_declarator);
    }

    flow_create_parameter_same_objects(ctx, p_function_declarator, p_function);

    /*
        compile_assert and runtime_assert after the declarator: the body starts
        in the state of a path that went through `if (condition)` for each
        condition that does not use _result (those are proved at each return).
    */
    for (struct static_assertion* p_assertion = p_function_declarator ? p_function_declarator->p_compile_assert : NULL;
         p_assertion && ctx->p_current_flow_branch != NULL;
         p_assertion = p_assertion->next)
    {
        if (p_assertion->constant_expression == NULL || p_assertion->uses_result)
            continue;

        struct flow_true_false_branches assumed = flow_visit_condition(ctx, p_assertion->constant_expression);
        if (assumed.p_true != NULL)
            ctx->p_current_flow_branch = assumed.p_true;
    }

    /*
        _core: the body's trailing `//lint N` is checked below instead,
        after the fall-off-the-end exit diagnostics have been queued.
        See flow_visit_compound_statement_core.
    */
    flow_visit_compound_statement_core(ctx, p_body);

    if (!ctx->stopped && !compound_statement_is_last_item_return(p_body))
    {
        /* the body's defers already ran in flow_visit_compound_statement_core */
        const struct marker marker =
        {
            .p_token_begin = p_body->last_token,
            .p_token_end = p_body->last_token
        };
        /*
            Falling off the end is an exit: check _Clear/_Dtor contracts. Before
            p_current_function_declarator is cleared, and before
            flow_defer_list_set_end_of_lifetime (as in flow_check_function_exit).
        */
        flow_check_write_qualified_params_at_exit(ctx, &marker, p_body->last_token); //lint 35
        flow_defer_list_set_end_of_lifetime(ctx, &p_body->defer_list, p_body->last_token); //lint 35
        flow_check_exiting_objects(ctx, NULL, &marker);

        const struct token* p_name = NULL;
        if (p_declaration_opt != NULL && p_declaration_opt->init_declarator_list.head != NULL)
        {
            p_name = p_declaration_opt->init_declarator_list.head->p_declarator->name_opt;
        }
        const char* func_name = p_name ? p_name->lexeme : NULL;
        if (!type_is_void(&return_type) &&
            !(ctx->p_current_flow_branch != NULL && ctx->p_current_flow_branch->is_unreachable) &&
            !(p_declaration_opt && p_declaration_opt->declaration_specifiers &&
              (p_declaration_opt->declaration_specifiers->function_specifier_flags & FUNCTION_SPECIFIER_NORETURN)) &&
            !(p_body->block_item_list.tail && p_body->block_item_list.tail->unlabeled_statement &&
              unlabeled_statement_ends_with_jump(p_body->block_item_list.tail->unlabeled_statement)) &&
            !(func_name && strcmp(func_name, "main") == 0))
        {
            diagnostic(W_FLOW_RETURN_TYPE, ctx->ctx, NULL, &marker, "control reaches end of non-void function");
        }
    }

    /* every path ends in a noreturn call or a jump other than return */
    if (!ctx->function_has_return && p_declaration_opt != NULL && !is_nested &&
        p_declaration_opt->init_declarator_list.head != NULL &&
        p_declaration_opt->declaration_specifiers &&
        !(p_declaration_opt->declaration_specifiers->function_specifier_flags & FUNCTION_SPECIFIER_NORETURN) &&
        !(p_declaration_opt->declaration_specifiers->attributes_flags & STD_ATTRIBUTE_NORETURN) &&
        p_body->block_item_list.tail && p_body->block_item_list.tail->unlabeled_statement &&
        unlabeled_statement_ends_with_jump(p_body->block_item_list.tail->unlabeled_statement))
    {
        const struct token* p_fname = p_declaration_opt->init_declarator_list.head->p_declarator->name_opt;
        if (p_fname != NULL && strcmp(p_fname->lexeme, "main") != 0)
        {
            const struct marker fmarker = { .p_token_begin = p_body->last_token, .p_token_end = p_body->last_token };
            diagnostic(W_FLOW_FUNCTION_NEVER_RETURNS, ctx->ctx, NULL, &fmarker,
                       "function '%s' never returns; consider [[noreturn]]", p_fname->lexeme);
        }
    }
    ctx->function_has_return = saved_function_has_return;

    if (p_body->lint_token)
    {
        flow_check_dianostic_suppression(ctx, p_body->lint_token);
    }

    type_destroy(&return_type);
    ctx->p_current_function_declarator = NULL;
    ctx->p_return_type = NULL;
}

/*
    The analysis of a function body, shared by the three kinds of function: a function
    definition, a local function (a definition inside another function) and a function
    literal. A nested one (local function, literal) cannot use the objects of the
    enclosing function, so it is analyzed in its own flow_ctx: a copy of this one, from a
    new root map and with nothing of the enclosing function's jumps, switch or loops. What
    all the functions share (the arenas, the findings, the limits) is given back after.
*/
static void flow_visit_function_body(struct flow_ctx* ctx,
                                     struct function_declarator* _Opt p_function_declarator,
                                     struct compound_statement* p_body,
                                     const struct type* p_function_type,
                                     const struct declarator* p_function,
                                     const struct declaration* p_declaration_opt)
{
    const bool is_nested = ctx->p_return_type != NULL;
    if (!is_nested)
    {
        flow_analyze_function_body(ctx, p_function_declarator, p_body, p_function_type, p_function, p_declaration_opt, false);
        return;
    }

    struct flow_ctx function_ctx = *ctx;
    flow_ctx_start_function(&function_ctx);
    function_ctx.p_current_flow_branch = flow_branch_arena_new(&function_ctx.flow_branch_arena, NULL, FLOW_BRANCH_ROOT);
    if (function_ctx.p_current_flow_branch != NULL)
    {
        flow_analyze_function_body(&function_ctx, p_function_declarator, p_body, p_function_type, p_function, p_declaration_opt, true);
    }

    ctx->allocated_object_arena = function_ctx.allocated_object_arena;
    ctx->flow_branch_arena = function_ctx.flow_branch_arena;
    ctx->p_arrays_with_rest = function_ctx.p_arrays_with_rest;
    ctx->arrays_with_rest_size = function_ctx.arrays_with_rest_size;
    ctx->arrays_with_rest_capacity = function_ctx.arrays_with_rest_capacity;
    ctx->next_branch_id = function_ctx.next_branch_id;
    ctx->p_reported_findings = function_ctx.p_reported_findings;
    ctx->findings_depth = function_ctx.findings_depth;
    ctx->findings_text = function_ctx.findings_text;
}

void flow_visit_declaration(struct flow_ctx* ctx, struct declaration* p_declaration)
{
    try
    {
        if (p_declaration->static_assertion)
        {
            flow_visit_static_assertion(ctx, p_declaration->static_assertion);
        }

        if (p_declaration->pragma_declaration)
        {
            flow_visit_pragma_declaration(ctx, p_declaration->pragma_declaration);
        }

        if (p_declaration->declaration_specifiers)
        {
            if (p_declaration->init_declarator_list.head)
            {
                flow_visit_declaration_specifiers(ctx, p_declaration->declaration_specifiers);
            }
            else
            {
                flow_visit_declaration_specifiers(ctx, p_declaration->declaration_specifiers);

            }
        }

        if (p_declaration->init_declarator_list.head)
        {
            flow_check_write_qualifier_parameters(ctx, p_declaration->init_declarator_list.head->p_declarator);

            /* ...and the declarators themselves (moved from parser.c). */
            for (struct init_declarator* p_id = p_declaration->init_declarator_list.head;
                    p_id;
                    p_id = p_id->next)
            {
                flow_check_write_qualifier_declarator(ctx, p_id->p_declarator);
            }
        }

        if (p_declaration->init_declarator_list.head)
        {
            flow_visit_init_declarator_list(ctx, &p_declaration->init_declarator_list);
        }

        if (p_declaration->function_body)
        {
            if (p_declaration->init_declarator_list.head == NULL) throw;

            struct declarator* p_function_declarator_decl = p_declaration->init_declarator_list.head->p_declarator;
            flow_visit_function_body(ctx,
                                     declarator_find_function_declarator(p_function_declarator_decl),
                                     p_declaration->function_body,
                                     &p_function_declarator_decl->object.type,
                                     p_function_declarator_decl,
                                     p_declaration);
        }

        if (p_declaration->lint_token)
        {
            flow_check_dianostic_suppression(ctx, p_declaration->lint_token);
        }
    }
    catch
    {
    }
}

static void flow_analyze_declaration(struct flow_ctx* ctx, struct declaration* p_declaration)
{
    try
    {
        flow_ctx_start_function(ctx);

        flow_allocated_object_arena_clear(&ctx->allocated_object_arena);
        flow_branch_arena_clear(&ctx->flow_branch_arena);
        ctx->next_branch_id = 0;

        ctx->p_current_flow_branch = flow_ctx_arena_new(ctx, NULL, FLOW_BRANCH_ROOT);
        if (ctx->p_current_flow_branch == NULL)
            throw;

        flow_visit_declaration(ctx, p_declaration);

        const long elapsed_ms = (long)((clock() - ctx->function_start_time) * 1000 / CLOCKS_PER_SEC);
        const struct init_declarator* p_init_declarator = p_declaration->init_declarator_list.head;
        const struct token* p_name_opt = p_init_declarator ? p_init_declarator->p_declarator->name_opt : NULL;
        if (p_declaration->function_body && p_name_opt && elapsed_ms > 5000)
        {
            const struct marker m =
            {
                .p_token_begin = p_name_opt,
                .p_token_end = p_name_opt
            };
            diagnostic(W_INFO, ctx->ctx, NULL, &m,
                       "flow analysis of '%s' (line %d) took %ld ms", p_name_opt->lexeme, p_name_opt->line, elapsed_ms);
        }

        flow_remove_array_rests(ctx);
        flow_allocated_object_arena_clear(&ctx->allocated_object_arena);
        flow_branch_arena_clear(&ctx->flow_branch_arena);
        ctx->p_current_flow_branch = NULL;
    }
    catch
    {
        flow_remove_array_rests(ctx);
    }
}

/* Pointer parameters of the function definition that point to objects (not void, not functions). */
static int flow_alias_parameters(const struct function_declarator* _Opt p_function, const struct declarator* out[], int max)
{
    if (p_function == NULL ||
            p_function->parameter_type_list_opt == NULL ||
            p_function->parameter_type_list_opt->parameter_list == NULL)
    {
        return 0;
    }
    
    int count = 0;
    for (const struct parameter_declaration* p = p_function->parameter_type_list_opt->parameter_list->head; p && count < max; p = p->next)
    {
        if (p->declarator == NULL || p->declarator->name_opt == NULL || !type_is_pointer(&p->declarator->object.type))
            continue;
        struct type pointed = type_remove_pointer(&p->declarator->object.type);
        const bool is_object = !type_is_void(&pointed) && !type_is_function(&pointed);
        type_destroy(&pointed);
        if (is_object)
            out[count++] = p->declarator;
    }
    return count;
}

static bool flow_alias_same_pointee(const struct declarator* a, const struct declarator* b)
{
    struct type ta = type_remove_pointer(&a->object.type);
    struct type tb = type_remove_pointer(&b->object.type);
    const bool same = type_is_same(&ta, &tb, false);
    type_destroy(&ta);
    type_destroy(&tb);
    return same;
}

static bool flow_alias_is_restrict(const struct declarator* p)
{
    return (p->object.type.type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) != 0;
}

void flow_start_visit_declaration(struct flow_ctx* ctx, struct declaration* p_declaration)
{
    flow_analyze_declaration(ctx, p_declaration);
}

void flow_visit_ctx_destroy(_Dtor struct flow_ctx* ctx)
{
    ss_close(&ctx->findings_text);
    free(ctx->p_reported_findings);
    free(ctx->p_arrays_with_rest);
    flow_allocated_object_arena_clear(&ctx->allocated_object_arena);
    flow_branch_arena_clear(&ctx->flow_branch_arena);
    flow_alternatives_pool_shutdown();
}

#undef object_get_referenced
