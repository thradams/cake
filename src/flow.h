/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#pragma once
#include "parser.h"
#include "flow_branch.h"
#include <time.h>

struct flow_label_state
{
    const char* _Notnull label_name;
    struct flow_branch* _Notnull p_flow_branch;
};

/*
    A pointee write-effect of a function call, deferred until after all
    arguments are evaluated (C evaluates arguments first, then the callee runs).
*/
enum flow_pointee_effect_kind
{
    FLOW_EFFECT_NONE = 0,             /* no write-effect on the pointee */
    FLOW_EFFECT_CLEAR,                /* _Clear: every member set to zero
                                           (+ reachable owner pointees ended) */
    FLOW_EFFECT_LIFETIME_ENDED,       /* plain _Owner parameter consuming the
                                           whole object: every member ended */
    FLOW_EFFECT_ANY,                  /* _Out, or a plain mutable pointer:
                                           possibly-modified/unknown */
    FLOW_EFFECT_DTOR,                 /* _Dtor: every member set to
                                           uninitialized (+ reachable owner
                                           pointees ended) */
    FLOW_EFFECT_REACHABLE_ANY         /* const pointer (const is shallow): the
                                           pointee is kept, what its pointer
                                           members point to becomes ANY
                                           (flow.md 6.3) */
};

struct flow_deferred_pointee_effect
{
    const struct object* pointee;
    enum flow_pointee_effect_kind kind;
    const struct token* p_token; /* where the call is, for the state it sets */
    int pointee_nullability; /* the parameter's pointee pointer after the call: 0 not a pointer, 1 non-null, 2 may be null */

    /*
        The pointer value the pointee came from: its origin, the object whose
        values it is one of, and the argument. Effects with the same object and
        argument are alternatives (the pointer points to one of them) and are
        applied in pointer target arms; the others all happen.
    */
    const struct flow_branch* p_target_origin;
    const struct object* p_pointer_object;
    int argument_serial;
};

/* A pointee passed to a call that has a restrict parameter (see flow_check_restrict_arguments). */

struct flow_restrict_argument
{
    const struct object* pointee;
    int argument_serial;
    bool is_restrict; /* the parameter receiving it is restrict */
    bool is_owner; /* the parameter receiving it is _Owner */
    bool is_pointee_const; /* the parameter receiving it points to const */
    const struct expression* p_argument;
    const struct flow_branch* p_same_object_side; /* the pointee is the argument's only on this side */
};

#define FLOW_MAX_RESTRICT_ARGUMENTS 64


/* Entries in flow_ctx.p_reported_findings. */
#define FLOW_MAX_REPORTED_FINDINGS 256

/* Branches explained for one finding; the others are only counted. */
#define FLOW_FINDING_MAX_SAMPLES 3

/* Where one alternative supporting a finding came from (see flow_explain_alternative). */
struct flow_finding_sample
{
    const struct token* p_origin_token;
    const struct flow_branch* p_origin_map;
    const struct flow_branch* p_path_map; /* the branch path explained */
    const struct flow_branch* p_use_map; /* the branch where the finding was seen */
};

/*
   One fact (object, line, diagnostic), accumulated across every alternative
   and every path that supports it and reported once by flow_findings_flush:
   "'p' may be null (+2 branches)", explained from a few samples only.
   An entry with no pending message only deduplicates
   (flow_finding_already_reported), and so does an entry already flushed.
*/
struct flow_reported_finding
{
    const struct object* p_object; /* NULL marks the end of the used entries */
    int line;
    int diagnostic_id;

    int message_offset; /* pending report in flow_ctx.findings_text; -1 when none */
    struct marker marker;
    int count; /* alternatives supporting the finding */
    int sample_count;
    struct flow_finding_sample samples[FLOW_FINDING_MAX_SAMPLES];
    const struct flow_branch* p_same_object_side; /* the same-object side of the alternatives, when all have one */
    bool has_plain; /* an alternative on no same-object side supports it */
};

struct flow_ctx
{
    struct parser_ctx* _Notnull const ctx;

    clock_t function_start_time; /* see flow_start_visit_declaration */
    bool stopped; /* the analysis of the current function was stopped, see flow_check_limits */


    /* per function: a function nested in another (literal, local function) is analyzed in its own flow_ctx */
    /*
     * Set while visiting a function body so that flow_visit_jump_statement
     * can call flow_check_params_at_function_exit on every return path.
     * NULL outside of a function body.
     */
    struct function_declarator* p_current_function_declarator;
    struct type* p_return_type;
    bool function_has_return; /* a return was visited in the current function */

    struct flow_branch* p_throw_join_map;  /*map where throws are joined*/
    bool throw_join_reached;    /* a throw reached p_throw_join_map */
    bool break_join_reached;    /* a break reached p_break_join_map */
    bool continue_join_reached; /* a continue reached p_continue_join_map */
    struct flow_branch* p_break_join_map;  /*map where breaks are joined*/
    struct flow_branch* p_continue_join_map;  /*map where continues are joined*/
    bool switch_case_dead;                         /* the current case of a constant switch is never reached */
    const struct expression* p_switch_condition; /* the condition of the switch: a case narrows every object it refers to */
    bool switch_is_constant;                       /* the switch condition is known at compile time */
    const struct label* p_switch_live_label;  /* the label a constant switch jumps to */
    struct flow_branch* p_initial_map;     /*map snapshot of the original state*/

    /* the expression being visited as a condition (see flow_visit_condition) */
    const struct expression* p_condition;

    /* the expression whose value an _Owner destination takes: a ?: moves its owner arm only then */
    const struct expression* p_owner_sink;

    /*
       Which pass over the innermost enclosing loop body is running:
       0 outside any loop (so a zero-initialized context starts out correct),
       1 while visiting it the first time, 2 the second, and so on. Restored
       to the enclosing loop's value when a nested loop finishes.

       Diagnostics that claim a value is settled ("condition is always true")
       must stay quiet whenever this is not 0: the same expression is visited
       in one iteration's state, and the next iteration can contradict it.
    */
    int iteration_pass;

    struct flow_label_state labels[100]; //max 100 labels in a function (case not included)
    int labels_size;

    /* pointees of the restrict parameters of the function: the result cannot point into them */
    const struct object* restrict_pointees[16];
    const struct declarator* restrict_parameters[16];
    int restrict_pointees_count;

    /*
        Arguments whose call may have changed what is reachable from them
        (flow.md 6.3). A state set there is explained as a call effect, not
        as "value set here". Reset for each function.
    */
    const struct expression* call_effect_arguments[64];
    int call_effect_arguments_count;

    int parameter_list;

    bool expression_is_not_evaluated; //true when is expression for sizeof, missing state_set, typeof

    /*
        Function-call pointee write-effects, deferred until after all arguments
        are evaluated (see flow_visit_function_arguments).
    */
    struct flow_deferred_pointee_effect deferred_effects[64];
    int deferred_effects_count;
    bool collect_deferred_effects;
    int argument_serial; /* the argument being checked, see flow_deferred_pointee_effect */

    /* the call whose arguments are checked has a restrict parameter: its arguments' pointees are recorded */
    bool call_has_restrict;
    struct flow_restrict_argument restrict_arguments[FLOW_MAX_RESTRICT_ARGUMENTS];
    int restrict_arguments_count;

    /* the parameter flow_parameter_object_init is making, to record its restrict pointee */
    const struct declarator* p_parameter_being_initialized;


    struct flow_allocated_object_arena allocated_object_arena;
    struct flow_branch_arena flow_branch_arena;
    struct object** _Owner p_arrays_with_rest; /* arrays that got a rest element (flow_array_rest), in order; the rests are removed after each declaration */
    int arrays_with_rest_size;
    int arrays_with_rest_capacity;
    struct flow_branch* p_current_flow_branch;
    int next_branch_id;

    /*
        Findings accumulated or already reported, so one fact is reported once
        (see flow_finding_record); cleared per assignment.
    */
    struct flow_reported_finding* _Owner p_reported_findings; /* FLOW_MAX_REPORTED_FINDINGS entries, allocated on first use */
    int findings_depth; /* nested assignment checks sharing p_reported_findings */
    struct osstream findings_text; /* pending messages, each ending in '\0' */


    /*
     * Set by the `*` and `->` "dereference of an ended pointee"
     * checks right after they report one, so flow_check_object_init_assigment
     * -- called right afterward when that same dereference is ALSO used as
     * an assignment/return/argument source -- can tell it was already
     * reported and skip its own, otherwise-duplicate, report of the exact
     * same fact. NULL/0 when nothing is pending consumption. See the
     * comment above the EXPR_UNARY_CONTENT lifetime check itself.
     */
    const struct object* p_pending_ended_report_obj;

    /* origin of the REF being followed as an assignment source; its values must be compatible */
    const struct flow_branch* p_source_ref_origin;

    /* inside `a = b`: an unknown b overwrites the old value of a with ANY */
    bool assignment_overwrites;

    /*
     * The subscript expression an assignment, compound assignment or ++/--
     * is about to write, set while its left operand is visited. The subscript
     * visit invalidates the array for an unknown index while the REF
     * alternatives of its own operand are still in the map.
     */
    const struct expression* p_subscript_being_written;
    int pending_ended_report_line;
};

void flow_visit_ctx_destroy(_Dtor struct flow_ctx* p);
void flow_start_visit_declaration(struct flow_ctx* ctx, struct declaration* p_declaration);
