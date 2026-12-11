/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#pragma safety enable


#include "cake_compat.h"
#include "options.h"
#include <string.h>
#include "console.h"
#include <stdio.h>
#include <assert.h>
#include <stdlib.h>

#ifndef _Countof
#define _Countof(X) (sizeof(X)/sizeof(X[0]))
#endif

static void bitset_clear(struct bitset* b)
{
    for (int i = 0; i < BITSET_WORDS; ++i)
        b->bits[i] = 0;
}

static void bitset_setall(struct bitset* b)
{
    unsigned long mask = ~0UL;
    for (int i = 0; i < BITSET_WORDS; ++i)
        b->bits[i] = mask;
}

static void bitset_set(struct bitset* b, int pos, int value)
{
    if (pos < 0 || pos >= BITSET_SIZE)
        return;
    int word = pos / BITSET_WORD_BITS;
    int bit = pos % BITSET_WORD_BITS;
    unsigned long mask = 1UL << bit;
    if (value)
        b->bits[word] |= mask;
    else
        b->bits[word] &= ~mask;
}

static int bitset_get(const struct bitset* b, int pos)
{
    if (pos < 0 || pos >= BITSET_SIZE)
        return 0;
    int word = pos / BITSET_WORD_BITS;
    int bit = pos % BITSET_WORD_BITS;
    return (b->bits[word] >> bit) & 1UL;
}

bool is_diagnostic_enabled(const struct options* options, enum diagnostic_id w)
{
    /* report modes: the checks behind a muted diagnostic (style...) do not even run */
    if (options_diagnostic_is_muted(options, w))
        return false;

    if (w == W_LOCATION)
        return true;

    if (w >= BITSET_SIZE)
        return true;

    return bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].errors, w) ||
           bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w) ||
           bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes, w);
}

bool is_diagnostic_note(enum diagnostic_id id)
{
    if (id == W_LOCATION)
    {
        return true;
    }

    return false;
}

bool is_diagnostic_warning(enum diagnostic_id id)
{
    if (id == W_LOCATION)
        return false;

    return id < BITSET_SIZE;
}

bool is_diagnostic_error(enum diagnostic_id id)
{
    if (id == W_LOCATION)
        return false;

    return id >= BITSET_SIZE;
}

bool is_diagnostic_configurable(enum diagnostic_id id)
{
    if (id == W_LOCATION)
        return false;

    return id >= 0 && id < BITSET_SIZE;
}

int diagnostic_stack_push_empty(struct diagnostic_stack* diagnostic_stack)
{
    if (diagnostic_stack->top_index >= _Countof(diagnostic_stack->stack))
    {
        assert(false);
        return 0;
    }

    int index = diagnostic_stack->top_index;
    diagnostic_stack->top_index++;
    bitset_clear(&diagnostic_stack->stack[diagnostic_stack->top_index].errors);
    bitset_clear(&diagnostic_stack->stack[diagnostic_stack->top_index].warnings);
    bitset_clear(&diagnostic_stack->stack[diagnostic_stack->top_index].notes);
    return index;
}

void diagnostic_stack_pop(struct diagnostic_stack* diagnostic_stack)
{
    if (diagnostic_stack->top_index > 0)
    {
        diagnostic_stack->top_index--;
    }
    else
    {
        assert(false);
    }
}



void diagnostic_remove(struct diagnostic* d, enum diagnostic_id w)
{
    if (!is_diagnostic_configurable(w))
        return; //ops

    bitset_set(&d->warnings, w, false);
    bitset_set(&d->errors, w, false);
    bitset_set(&d->notes, w, false);
}



/* false when the option that emits w is off, so a //lint for it is not unnecessary */
bool diagnostic_can_happen(const struct options* options, enum diagnostic_id w)
{
    switch (w)
    {
    case W_NON_OWNER_TO_OWNER_ASSIGN:
    case W_USING_TEMPORARY_OWNER:
    case W_POINTER_TO_OWNER_EXPECTED:
    case W_OWNER_ALIASED_BY_NON_OWNER_POINTER:
    case W_MOVE_FROM_CONST_OWNER:
        return options->enable_cake_contracts;
    default:
        break;
    }
    return get_diagnostic_phase(w) != 2 || options->flow_analysis;
}

int get_diagnostic_phase(enum diagnostic_id w)
{
    switch (w)
    {

    case C_ERROR_EXIT_DEFER:
    case C_ERROR_JUMP_OVER_VLA:
        return 1;

        /*later after function is completed*/
    case W_UNUSED_LABEL:
    case W_SWITCH:
    case W_FLOW_FALLTHROUGH:
    case W_UNRECHEBABLE_CATCH:
    case C_ERROR_LABEL_NOT_DEFINED:
        return 1;

    case W_FLOW_NULLABLE_TO_NON_NULLABLE:
    case W_FLOW_MISSING_DTOR:
    case W_FLOW_UNINITIALIZED:
    case W_FLOW_MOVED:
    case W_FLOW_NULL_DEREFERENCE:
    case W_FLOW_NOT_USED_34:
    case W_FLOW_NON_NULL:
    case W_FLOW_LIFETIME_ENDED:
    case W_FLOW_DIVISION_BY_ZERO:
    case W_FLOW_UNREACHABLE_CODE:
    case W_FLOW_CLEAR_NOT_ZERO_AT_EXIT:
    case W_FLOW_OUT_OF_BOUNDS:
    case W_FLOW_CTOR_NOT_INITIALIZED_AT_EXIT:
    case W_FLOW_PARAM_OWNER_CONSUMED_AT_EXIT:
    case W_FLOW_PARAM_UNINITIALIZED_AT_EXIT:
    case W_FLOW_NOT_DONE:
    case W_FLOW_RETURN_TYPE:
    case W_FLOW_FUNCTION_NEVER_RETURNS:
    case W_FLOW_RESTRICT_ARGUMENTS_ALIAS:
    case W_FLOW_RESTRICT_PARAMETER_RETURNED:
    case W_FLOW_ARGUMENT_SMALLER_THAN_ARRAY_PARAMETER:
    case W_FLOW_VALUE_NOT_TRACKED:
    case W_FLOW_PARAM_MAY_ALIAS:
    case W_FLOW_CONDITION_KNOWN_AT_COMPILE_TIME:
    case W_COMPILE_ASSERT_UNPROVEM:

        /*
            The former W_OWNERSHIP_* group (22-26). These are now reported by
            flow analysis (flow1/flow3), so they must be phase 2 -- otherwise
            they default to phase 0 and a `//lint 26` is checked while parsing,
            before flow analysis has queued the diagnostic. The removal then
            fails and the suppression itself is reported as
            "diagnostic '26' not recognized" while the warning still fires.
        */
    case W_FLOW_NOT_OWNER:
    case W_FLOW_USING_TEMPORARY_OWNER:
    case W_FLOW_MOVE_ASSIGNMENT_OF_NON_OWNER:
    case W_FLOW_NON_OWNER_TO_OWNER_ASSIGN:
    case W_FLOW_DISCARDING_OWNER:

        /* Emitted only from flow1.c. */
    case W_UNINITIALZED:

        /*
            ERRORS reported by flow analysis. They are suppressible with a
            `//lint <id>` comment just like warnings are, so they need the flow
            phase too -- otherwise the suppression is checked while parsing,
            before flow analysis has queued the diagnostic, and the comment is
            reported as "diagnostic '<id>' not recognized" while the error still
            fires (tests/unit-tests/flow_owner_increment.c).
        */
    case C_ERROR_FLOW_OPERATOR_INCREMENT_CANNOT_BE_USED_IN_OWNER:
    case C_ERROR_FLOW_OPERATOR_DECREMENT_CANNOT_BE_USED_IN_OWNER:
    case C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE:
    case C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST:

        return 2; /*returns 2 if it flow analysis*/

        /*
           NOTE: W_OUT_OF_BOUNDS (42) is deliberately NOT here -- it stays
           phase 0. It used to be emitted from BOTH phases (expressions.c for
           a constant index, flow.c for a flow-derived one), which no single
           per-id phase can describe: `//lint 42` worked on the parse-time
           form and reported "diagnostic '42' not recognized" on the flow one.
           Rather than make the phase per-site, the flow form was given its
           own id, W_FLOW_OUT_OF_BOUNDS (70), listed above as phase 2. Each id
           now has exactly one emitting phase. See samples/flow3/array-bounds.c.
        */

    default:
        break;
    }
    return 0;
}




static int has_prefix(const char* str, const char* prefix)
{
    size_t len_prefix = strlen(prefix);
    return strncmp(str, prefix, len_prefix) == 0;
}

int option_value_count(const char* arg)
{
    if (strcmp(arg, "-o") == 0 ||
        strcmp(arg, "-sarif-path") == 0 ||
        strcmp(arg, "-I") == 0)
        return 1;

    if (strcmp(arg, "-find-definition") == 0 || strcmp(arg, "-find-declaration") == 0 ||
        strcmp(arg, "-find-usages") == 0 || strcmp(arg, "-complete") == 0)
        return 2; // line and col

    if (strcmp(arg, "-rename") == 0)
        return 3; // line, col and new name

    return 0;
}

int fill_options(struct options* options,
    int argc,
    const char** argv)
{
    
#ifdef __EMSCRIPTEN__
    options->use_cake_headers = true;
#endif

    platform_default(&options->platform);

    options_set_all_warnings(options);
    options_set_warning(options, W_UNUSED_PARAMETER, false);
    //options_set_warning(options, W_PARAM_COULD_BE_CONST, false);
    options_set_warning(options, W_PARAM_SET_BUT_NOT_USED, false);
    options_set_warning(options, W_SET_BUT_NOT_USED, false);
    options_set_warning(options, W_UNUSED_VARIABLE, false);
    /*
        Off by default: it fires on plenty of deliberate code (a condition
        decided by a build-time macro, a redundant null guard kept for
        clarity), so it is opt-in with -w085.
    */
    options_set_warning(options, W_FLOW_CONDITION_KNOWN_AT_COMPILE_TIME, false);

    options_set_warning(options, W_STYLE, false);

    /*
        Off by default: implicit int/bool to enum assignment fires on plenty
        of existing code (flags, raw constants), so it is opt-in.
    */
    options_set_warning(options, W_INT_TO_ENUM_CONVERSION, false);

    /* Off by default: reported by -unused-extern-report. */
    options_set_warning(options, W_UNUSED_MACRO, false);
    options_set_warning(options, W_UNUSED_ENUMERATOR, false);

    options_set_note(options, W_INFO, true);
    options_set_note(options, W_FIND_DEFINITION, true);

    /*first loop used to collect options*/
    for (int i = 1; i < argc; i++)
    {
        if (argv[i] == NULL)
            continue;

        if (argv[i][0] != '-')
            continue;

        if (argv[i][1] == 'I' ||
            argv[i][1] == 'D')
        {
            /*
              Valid, but handled with preprocessor
            */
            continue;
        }

        if (strcmp(argv[i], "-cake-headers") == 0)
        {
            options->use_cake_headers = true;
            continue;
        }

        if (strcmp(argv[i], "-ignore-lint") == 0)
        {
            options->ignore_lint = true;
            continue;
        }

        if (strcmp(argv[i], "-no-output") == 0)
        {
            options->no_output = true;
            continue;
        }

        if (strcmp(argv[i], "-const-literal") == 0)
        {
            options->const_literal = true;
            continue;
        }

        if (strcmp(argv[i], "-no-bitfields") == 0)
        {
            options->no_bitfields = true;
            continue;
        }

        if (strcmp(argv[i], "-flexible-array-member") == 0)
        {
            options->flexible_array_member = true;
            continue;
        }

        if (strcmp(argv[i], "-dont-generate-time-stamp") == 0)
        {
            options->dont_generate_time_stamp = true;
            continue;
        }

        if (strcmp(argv[i], "-keep-inactive-tokens") == 0)
        {
            options->keep_inactive_tokens = true;
            continue;
        }

        if (strcmp(argv[i], "-o") == 0)
        {
            if (i + 1 < argc)
            {
                strcpy(options->output, argv[i + 1]);
                i++;
            }
            else
            {
                //ops
            }
            continue;
        }

        if (strcmp(argv[i], "-sarif-path") == 0)
        {
            if (i + 1 < argc)
            {
                strcpy(options->sarifpath, argv[i + 1]);
                i++;
            }
            else
            {
                //ops
            }
            continue;
        }

        if (strcmp(argv[i], "-find-definition") == 0 || strcmp(argv[i], "-find-declaration") == 0 ||
            strcmp(argv[i], "-find-usages") == 0)
        {
            if (i + 2 < argc)
            {
                options->request =
                    strcmp(argv[i], "-find-definition") == 0 ? REQUEST_FIND_DEFINITION :
                    strcmp(argv[i], "-find-declaration") == 0 ? REQUEST_FIND_DECLARATION :
                    REQUEST_FIND_USAGES;
                options->find_definition_line = atoi(argv[i + 1]);
                options->find_definition_col = atoi(argv[i + 2]);
                options->no_output = true;
                i += 2;
            }
            else
            {
                printf("%s requires line and column\n", argv[i]);
                return 1;
            }
            continue;
        }

        if (strcmp(argv[i], "-complete") == 0)
        {
            if (i + 2 < argc)
            {
                options->request = REQUEST_COMPLETE;
                options->find_definition_line = atoi(argv[i + 1]);
                options->find_definition_col = atoi(argv[i + 2]);
                options->no_output = true;
                i += 2;
            }
            else
            {
                printf("-complete requires line and column\n");
                return 1;
            }
            continue;
        }

        if (strcmp(argv[i], "-rename") == 0)
        {
            if (i + 3 < argc)
            {
                options->request = REQUEST_RENAME;
                options->find_definition_line = atoi(argv[i + 1]);
                options->find_definition_col = atoi(argv[i + 2]);
                snprintf(options->rename_new_name, sizeof options->rename_new_name, "%s", argv[i + 3]);
                options->no_output = true;
                i += 3;
            }
            else
            {
                printf("-rename requires line, column and new name\n");
                return 1;
            }
            continue;
        }

        if (strcmp(argv[i], "-quiet") == 0)
        {
            options->quiet = true;
            continue;
        }

        if (strcmp(argv[i], "-H") == 0)
        {
            options->show_includes = true;
            continue;
        }

        if (strcmp(argv[i], "-E") == 0)
        {
            options->preprocess_only = true;
            continue;
        }

        if (strcmp(argv[i], "-preprocess-def-macro") == 0)
        {
            options->preprocess_def_macro = true;
            continue;
        }

        if (strcmp(argv[i], "-sarif") == 0)
        {
            options->sarif_output = true;
            continue;
        }

        if (strcmp(argv[i], "-flow") == 0)
        {
            options->flow_analysis = true;
            continue;
        }

        if (has_prefix(argv[i], "-flow-limit="))
        {
            options->flow_max_tracked_objects = atoi(argv[i] + (sizeof("-flow-limit=") - 1)); //lint 35
            continue;
        }

        if (strcmp(argv[i], "-no-register") == 0)
        {
            options->no_register_temporaries = true;
            continue;
        }

        if (strcmp(argv[i], "-line-directives") == 0)
        {
            options->line_directives = true;
            continue;
        }

        if (strcmp(argv[i], "-unused-extern-report") == 0)
        {
            options->request = REQUEST_REPORT_UNUSED;
            options->no_output = true;
            continue;
        }

        if (strcmp(argv[i], "-safety") == 0)
        {
            options->enable_cake_contracts = true;
            options->flow_analysis = true;
            continue;
        }

        if (strcmp(argv[i], "-test-mode") == 0)
        {
            options->test_mode = true;
            continue;
        }


        if (strcmp(argv[i], "-runtime-asserts") == 0)
        {
            options->runtime_asserts = true;
            continue;
        }

        if (has_prefix(argv[i], "-fdiagnostics"))
        {
            if (strcmp(argv[i], "-fdiagnostics-color=never") == 0)
            {
                options->color_disabled = true;
                continue;
            }

            if (strcmp(argv[i], "-fdiagnostics-format=msvc") == 0) //same as clang
            {
                options->diagnostic_ouput_format = DIAGNOSTIC_OUTPUT_FORMAT_MSVC;
                continue;
            }

            if (strcmp(argv[i], "-fdiagnostics-format=gcc") == 0)
            {
                options->diagnostic_ouput_format = DIAGNOSTIC_OUTPUT_FORMAT_GCC;
                continue;
            }

            if (strcmp(argv[i], "-fdiagnostics-format=ide") == 0)
            {
                options->diagnostic_ouput_format = DIAGNOSTIC_OUTPUT_FORMAT_CAKE;
                continue;
            }

            printf("Invalid. Valid options are:"
                   "-fdiagnostics-color=never" " "
                   "-fdiagnostics-format=gcc" " "
                   "-fdiagnostics-format=msvc" " "
                   "-fdiagnostics-format=ide"
                   "\n");
        }

        if (strcmp(argv[i], "-msvc-output") == 0) //same as clang
        {
            options->color_disabled = true;
            options->diagnostic_ouput_format = DIAGNOSTIC_OUTPUT_FORMAT_MSVC;
            continue;
        }

        if (has_prefix(argv[i], "-style"))
        {
            if (strcmp(argv[i], "-style=cake") == 0)
            {
                options->style = style_options_cake();
                options_set_note(options, W_STYLE, true);
                continue;
            }

            if (strcmp(argv[i], "-style=gnu") == 0)
            {
                options->style = style_options_gnu();
                options_set_note(options, W_STYLE, true);
                continue;
            }
            if (strcmp(argv[i], "-style=microsoft") == 0)
            {
                options->style = style_options_microsoft();
                options_set_note(options, W_STYLE, true);
                continue;
            }

            if (strcmp(argv[i], "-style=none") == 0)
            {
                options_set_note(options, W_STYLE, false);
                continue;
            }

            printf("Invalid style. Options are: "
                   "none, cake, gnu, microsoft"
                   "\n");
            options_set_note(options, W_STYLE, false);
        }

        if (has_prefix(argv[i], "-format-lines="))
        {
            int first = 0, last = 0;
            if (sscanf(argv[i] + strlen("-format-lines="), "%d:%d", &first, &last) == 2) //lint 35
            {
                options->format_first_line = first;
                options->format_last_line = last;
            }
            continue;
        }

        if (strcmp(argv[i], "-format") == 0)
        {
            options->format = true;
            options->keep_inactive_tokens = true;

            const struct style_options none = { 0 };
            if (memcmp(&options->style, &none, sizeof none) == 0)
            {
                options->style = style_options_cake();
            }
            options_set_note(options, W_STYLE, true);
            continue;
        }


        if (strcmp(argv[i], "-autoconfig") == 0 ||
            strcmp(argv[i], "-auto-config") == 0)
        {
            options->auto_config = true;
            continue;
        }

        if (strcmp(argv[i], "-no-includes") == 0)
        {
            options->no_includes = true;
            continue;
        }

        if (has_prefix(argv[i], "-output-root="))
        {
            snprintf(options->output_root, sizeof options->output_root, "%s", argv[i] + (sizeof("-output-root=") - 1));
            continue;
        }

        if (has_prefix(argv[i], "-target="))
        {
            int r = parse_target(argv[i] + (sizeof("-target=") - 1), &options->platform); //lint 35
            if (r != 0)
            {
                printf("Invalid target. Options: ");
                print_target_options();
                printf("\n");
            }
            continue;
        }


        if (strcmp(argv[i], "-std=c2x") == 0 ||
            strcmp(argv[i], "-std=c23") == 0)
        {
            options->input = STD_C23;
            continue;
        }
        if (strcmp(argv[i], "-std=cxx") == 0)
        {
            options->input = STD_EXT;
            continue;
        }

        if (strcmp(argv[i], "-Werror") == 0)
        {
            options->warnings_as_errors = true;
            continue;
        }

        if (strcmp(argv[i], "-Wall") == 0)
        {
            options_set_all_warnings(options);
            continue;
        }

        //warnings
        if (argv[i][1] == 'w')
        {
            if (strcmp(argv[i], "-wall") == 0)
            {
                options_set_all_warnings(options);
                continue;
            }
            const bool enable_warning = (argv[i][2] != 'd');

            const int w = atoi(argv[i] + (enable_warning ? 2 : 3)); //lint 35

            if (!is_diagnostic_configurable(w))
            {
                printf("diagnostic '%d' is not configurable", w);
                return 1;
            }

            options_set_warning(options, w, enable_warning);
            continue;
        }

        if (strcmp(argv[i], "-dump-tokens") == 0)
        {
            options->dump_tokens = true;
            continue;
        }

        if (strcmp(argv[i], "-dump-pp-tokens") == 0)
        {
            options->dump_pptokens = true;
            continue;
        }

        if (has_prefix(argv[i], "-copy-headers="))
        {
            snprintf(options->copy_headers, sizeof options->copy_headers, "%s", argv[i] + 14);            
            continue;
        }

        printf("unknown option '%s'", argv[i]);
        return 1;
    }

    /* after -target=, which replaces the whole platform */
    if (options->flexible_array_member)
        options->platform.code_flexible_array_member = true;

    /* after -Wall/-w..., which would turn it into a warning (dropped inside headers) */
    if (options_is_find_request(options))
        options_set_note(options, W_FIND_DEFINITION, true);

    /* report modes do not need the tokens of inactive #if blocks */
    if (options_is_report_mode(options))
        options->keep_inactive_tokens = false;

    /* the report itself, even if -wd57/-wd94 disabled it */
    if (options->request == REQUEST_REPORT_UNUSED)
    {
        options_set_warning(options, W_UNUSED_FUNCTION, true);
        options_set_warning(options, W_UNUSED_EXTERN_FUNCTION, true);
        options_set_warning(options, W_UNUSED_MACRO, true);
        options_set_warning(options, W_UNUSED_ENUMERATOR, true);
    }

    return 0;
}

bool options_is_report_mode(const struct options* options)
{
    return options->request != REQUEST_NONE;
}

bool options_is_find_request(const struct options* options)
{
    return options->request == REQUEST_FIND_DEFINITION ||
        options->request == REQUEST_FIND_DECLARATION ||
        options->request == REQUEST_RENAME ||
        options->request == REQUEST_FIND_USAGES;
}

bool options_find_wants_declaration(const struct options* options)
{
    return options->request == REQUEST_FIND_DECLARATION ||
        options->request == REQUEST_RENAME ||
        options->request == REQUEST_FIND_USAGES;
}

bool options_diagnostic_is_muted(const struct options* options, enum diagnostic_id w)
{
    switch (options->request)
    {
    case REQUEST_NONE:
        return false;
    case REQUEST_FIND_DEFINITION:
    case REQUEST_FIND_DECLARATION:
        return w != W_FIND_DEFINITION;
    case REQUEST_RENAME:
    case REQUEST_FIND_USAGES: /* prints its own list */
    case REQUEST_COMPLETE:
        return true;
    case REQUEST_REPORT_UNUSED:
        return w != W_UNUSED_FUNCTION && w != W_UNUSED_EXTERN_FUNCTION && w != W_UNUSED_MACRO &&
               w != W_UNUSED_ENUMERATOR && w != W_INFO;
    }
    return false;
}

static void print_option(const char* option, const char* description)
{
    const char* p = option;
    int count = 0;
    int first_colum = 28;



    printf(LIGHTCYAN " ");
    while (*p)
    {
        printf("%c", *p);
        count++;
        p++;
    }

    printf("%s", COLOR_RESET);


    for (; count < first_colum; count++)
        printf(" ");

    p = description;

    bool breakline = false;
    while (*p)
    {
        printf("%c", *p);
        count++;
        if (count > 70)
            breakline = true;

        if (breakline && *p == ' ')
        {
            breakline = false;
            printf("\n ");
            count = 0;
            for (; count < first_colum; count++)
                printf(" ");
        }
        p++;
    }

    printf("%s\n", COLOR_RESET);
}

void print_help()
{
    const char* sample =
        LIGHTGREEN "Usage : " COLOR_RESET "cake " LIGHTBLUE "[OPTIONS] source1.c source2.c ...\n" COLOR_RESET
        "\n"
        LIGHTGREEN "Samples:\n" COLOR_RESET
        "\n"
        WHITE "    cake source.c\n" COLOR_RESET
        "    Compiles source.c and outputs /out/source.c\n"
        "\n"
        WHITE "    cake file.c -o file.cc && cl file.cc\n" COLOR_RESET
        "    Compiles file.c and outputs file.cc then use cl to compile file.cc\n"
        "\n"
        LIGHTGREEN "Options:\n\n" COLOR_RESET;

    printf("%s", sample);

    print_option("-I", "Adds a directory to the list of directories searched for include files");
    print_option("-auto-config", "Generates cake.json with include directories");
    print_option("-no-includes", "Does not use cake.json's include directories; only -I ones");
    print_option("-no-output", "Cake will not generate output");
    print_option("-ignore-lint", "//lint comments are ignored (treated as plain comments)");
    print_option("-D", "Defines a preprocessing symbol for a source file");
    print_option("-E", "Copies preprocessor output to standard output");
    print_option("-o name", "Defines the output name when compiling one file");
    print_option("-no-discard", "Makes [[nodiscard]] default implicitly");
    print_option("-w -wd", "Enables or disable warning number");
    print_option("-wall", "Enables all warnings");
    print_option("-Werror", "Treats every enabled warning as an error");
    print_option("-flow", "Runs flow analysis, including null checks (same as #pragma flow enable)");
    print_option("-flow-limit=N", "Objects tracked per function before flow analysis stops (same as #pragma flow limit N)");
    print_option("-safety", "Checks Cake contracts: _Owner, _Opt, _Out..., parameters non-null by default; turns on -flow (same as #pragma safety enable)");
    print_option("-sarif ", "Generates sarif files");
    print_option("-H", "Print the name of each header file used");
    print_option("-sarif-path", "Set sarif output dir");
    print_option("-output-root=dir", "Output goes to dir/<platform>/<path relative to dir>");
    print_option("-find-definition line col", "Prints where the identifier at line col is defined");
    print_option("-find-declaration line col", "Prints where the identifier at line col is declared");
    print_option("-find-usages line col", "Prints where the identifier at line col is used");
    print_option("-rename line col newname", "Renames the identifier at line col in the files");
    print_option("-complete line col", "Prints the names that can be written at line col");

    print_option("-line-directives", "Emmits #line directives");
    print_option("-no-register", "temporaries are not declared register");
    print_option("-msvc-output", "Output is compatible with visual studio");
    print_option("-fdiagnostics-color=never", "Output will not use colors");
    print_option("-dump-tokens", "Output tokens before preprocessor");
    print_option("-dump-pp-tokens", "Output tokens after preprocessor");    
    print_option("-const-literal", "literal string becomes const");
    print_option("-no-bitfields", "Generated code stores bitfields in plain integer members");
    print_option("-flexible-array-member", "Generate flexible array members as a[] on any target (the C compiler must accept it); targets gcc, clang, msvc and tcc already do");
    print_option("-dont-generate-time-stamp", "Do not include the timestamp comment in the generated file");
    print_option("-keep-inactive-tokens", "Keep tokens from inactive preprocessor blocks (e.g. #if 0) in memory instead of discarding them");
    print_option("-preprocess-def-macro", "preprocess def macros after expansion");
    print_option("-style=name", "Set the style used in w011 style warnings. Options are `-style=cake`, `-style=gnu`, `-style=microsoft`");
    print_option("-format", "Reformats the file spacing/braces per -style (defaults to `cake`) and prints the result instead of compiling");
    print_option("-format-lines=first:last", "Restricts -format's changes to this inclusive line range");
    print_option("-selftest", "Runs Cake's internal tests. The code must be compiled with -DTEST.");
    print_option("-unused-extern-report", "Tracks non-static functions across all files given in this invocation and reports, at the end, which ones are never called in any of them");
    
    print_option("-const-literal", "Makes the compiler handle string literals as const char[] rather than char[].");

    printf("\n");
    printf("More details at http://cakecc.org/manual.html\n");

}

void options_set_error(struct options* options, enum diagnostic_id w, bool value)
{
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w, false);
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes, w, false);

    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].errors, w, value);
}

void options_set_warning(struct options* options, enum diagnostic_id w, bool value)
{
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].errors, w, false);
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes, w, false);

    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w, value);
}

void options_set_all_warnings(struct options* options)
{
    struct bitset* p_warnings = &options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings;

    /*
        -Wall must not interfere with W_INFO or W_STYLE in any way -- preserve
        whatever they were already configured as.
    */
    const int info_was_warning = bitset_get(p_warnings, W_INFO);
    const int style_was_warning = bitset_get(p_warnings, W_STYLE);

    bitset_setall(p_warnings);

    bitset_set(p_warnings, W_INFO, info_was_warning);
    bitset_set(p_warnings, W_STYLE, style_was_warning);
}

void options_set_clear_all_warnings(struct options* options)
{
    bitset_clear(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings);
    bitset_clear(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes);
    
}


void options_set_note(struct options* options, enum diagnostic_id w, bool value)
{
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].errors, w, false);
    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w, false);

    bitset_set(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes, w, value);
}

bool options_diagnostic_is_error(const struct options* options, enum diagnostic_id w)
{
    if (w == W_LOCATION)
        return false;

    if (w >= BITSET_SIZE)
        return true;

    if (bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].errors, w))
        return true;

    return options->warnings_as_errors &&
           bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w);
}

bool options_diagnostic_is_warning(const struct options* options, enum diagnostic_id w)
{
    if (w == W_LOCATION)
        return false;

    if (w >= BITSET_SIZE)
        return false;

    if (options->warnings_as_errors)
        return false; /*reported as error, see options_diagnostic_is_error*/

    return bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].warnings, w);

}

bool options_diagnostic_is_note(const struct options* options, enum diagnostic_id w)
{
    if (w == W_LOCATION)
        return false;

    if (w >= BITSET_SIZE)
        return false;

    return bitset_get(&options->diagnostic_stack.stack[options->diagnostic_stack.top_index].notes, w);
}


/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#include "options.h"
#include <string.h>

struct style_options style_options_cake(void)
{
    struct style_options s  = {0};
    s.open_brace_style = BRACE_STYLE_ALLMAN;
    s.func_open_brace_style = FUNC_BRACE_STYLE_ALLMAN;
    s.else_style = ELSE_STYLE_NEW_LINE;
    s.pointer_style = POINTER_STYLE_EAST;
    s.indent_style = INDENT_STYLE_SPACES;
    s.indent_width = 4;
    
    
    s.space_after_comma = true;
    s.no_space_before_semicolon = false;
    s.space_after_keyword = true;
    s.space_after_return = true;            /* one space between 'return' and expr */
    s.no_space_before_call_paren = true;    /* no space between callee and '('     */
    s.space_around_binary_operators = true; /* one space on each side of binary op */
    s.single_declarator_per_declaration = true; /* no "int i, j;" */

    s.struct_name_case = CASE_SNAKE;
    s.enum_name_case = CASE_SNAKE;
    s.function_name_case = CASE_SNAKE;
    s.global_name_case = CASE_SNAKE;
    s.local_name_case = CASE_SNAKE;
    s.enumerator_name_case = CASE_UPPERCASE;
    s.member_name_case = CASE_SNAKE;
    s.parameter_name_case = CASE_SNAKE;

    s.struct_name_case = CASE_SNAKE;
    s.enum_name_case = CASE_SNAKE;
    s.function_name_case = CASE_SNAKE;
    s.global_name_case = CASE_SNAKE;
    s.local_name_case = CASE_SNAKE;
    s.enumerator_name_case = CASE_UPPERCASE;
    s.member_name_case = CASE_SNAKE;
    s.parameter_name_case = CASE_SNAKE;

    return s;
}

struct style_options style_options_gnu(void)
{
    struct style_options s  = {0};
    s.open_brace_style = BRACE_STYLE_ALLMAN;
    s.func_open_brace_style = FUNC_BRACE_STYLE_ALLMAN;
    s.else_style = ELSE_STYLE_NEW_LINE;
    s.pointer_style = POINTER_STYLE_WEST;
    s.indent_style = INDENT_STYLE_TABS;
    s.indent_width = 0; /* N/A for tabs */

    s.struct_name_case = CASE_CAMELCASE;
    s.enum_name_case = CASE_CAMELCASE;
    s.function_name_case = CASE_CAMELCASE;
    s.global_name_case = CASE_SNAKE;
    s.local_name_case = CASE_SNAKE;
    s.enumerator_name_case = CASE_UPPERCASE;
    s.member_name_case = CASE_SNAKE;
    s.parameter_name_case = CASE_SNAKE;

    return s;
}

struct style_options style_options_microsoft(void)
{
    struct style_options s  = {0};
    s.open_brace_style = BRACE_STYLE_ALLMAN;
    s.func_open_brace_style = FUNC_BRACE_STYLE_ALLMAN;
    s.else_style = ELSE_STYLE_NEW_LINE;
    s.pointer_style = POINTER_STYLE_WEST;
    s.indent_style = INDENT_STYLE_SPACES;
    s.indent_width = 4;

    s.struct_name_case = CASE_PASCALCASE;
    s.enum_name_case = CASE_PASCALCASE;
    s.function_name_case = CASE_PASCALCASE;
    s.global_name_case = CASE_PASCALCASE;
    s.local_name_case = CASE_PASCALCASE;
    s.enumerator_name_case = CASE_UPPERCASE;
    s.member_name_case = CASE_PASCALCASE;
    s.parameter_name_case = CASE_PASCALCASE;

    return s;
}
