/*
*  This file is part of cake compiler
*  https://github.com/thradams/cake
*/

#pragma safety enable



#include "cake_compat.h"
#include "type.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <assert.h>
#include "tokenizer.h"
#include "hashmap.h"
#include "parser.h"
#include <string.h>
#include <stddef.h>
#include "osstream.h"
#include "console.h"
#include "fs.h"
#include <ctype.h>

#include "flow.h"

#include "defer.h"
#include <errno.h>

#ifdef _WIN32
#include <Windows.h>
#endif
#include "version.h"
#include "object.h"

#if defined _MSC_VER && !defined __POCC__
#include <crtdbg.h>
#include <debugapi.h>
#endif

#include "codegen.h"
#include <time.h>

#include <stddef.h>  // for NULL

/*
* Anonymous structs/unions receive a name
*/
#define CAKE_GENERATED_TAG_PREFIX  "__cake_tag"

NODISCARD
int initializer_init_new(struct parser_ctx* ctx,
    struct type* p_type, /* in (in/out for arrays []) */
    struct object* object, /* in (in/out for arrays []) */
    struct initializer* initializer, /* rtocar para initializer item?? */
    bool is_constant,
    bool requires_constant_initialization);

struct defer_statement* _Owner defer_statement(struct parser_ctx* ctx);

void defer_statement_delete(struct defer_statement* _Owner _Opt p)
{
    if (p)
    {
        unlabeled_statement_delete(p->unlabeled_statement);
        free(p);
    }
}

static struct asm_statement* _Owner gcc_asm(struct parser_ctx* ctx, bool statement);

void naming_convention_struct_tag(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_enum_tag(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_function(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_enumerator(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_struct_member(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_parameter(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_global_var(const struct parser_ctx* ctx, const struct token* token);
void naming_convention_local_var(const struct parser_ctx* ctx, const struct token* token);

static void check_knr_brace_space_style(const struct parser_ctx* ctx, const struct token* token);
static bool trying_to_use_vm_type_from_enclosing_function(const struct type* p_type, struct declarator* p_function);

static bool format_token_in_range(const struct parser_ctx* ctx, const struct token* token)
{
    if (ctx->options.format_first_line == 0 && ctx->options.format_last_line == 0)
        return true; /* 0:0 means the whole file */

    return token->line >= ctx->options.format_first_line &&
        token->line <= ctx->options.format_last_line;
}

bool format_active_for(const struct parser_ctx* ctx, const struct token* token)
{
    /*
        level==0: not from an #include - a header's own formatting isn't this
        file's to change. TK_FLAG_ACTIVE: not inside an inactive #if/#ifdef
        branch - one is never actually parsed (nothing in it reaches
        ctx->current), so nothing should try to mutate it either; it must
        print exactly as written. TK_FLAG_MACRO_EXPANDED: token text came
        from a macro body, not from this exact spot in the source - there is
        no "this line's indentation" to fix. Centralized here, not repeated
        per call site, specifically because the comment-fixers in
        parser_skip_blanks() once forgot the TK_FLAG_ACTIVE half of this and
        silently reformatted comments inside inactive branches.
    */
    return ctx->options.format &&
        token->level == 0 &&
        (token->flags & TK_FLAG_ACTIVE) &&
        !(token->flags & TK_FLAG_MACRO_EXPANDED) &&
        format_token_in_range(ctx, token);
}


struct token* format_next_real(struct token* t)
{
    if (t->next && t->next->type == TK_BLANKS)
        return t->next->next;
    return t->next;
}

void format_ensure_one_space_before(struct token* t)
{
    if (t->prev == NULL || t->prev->type == TK_NEWLINE)
        return;

    if (t->prev->type == TK_BLANKS)
    {
        if (t->prev->prev && t->prev->prev->type == TK_NEWLINE)
            return; /* indentation, not inter-token spacing */

        if (strcmp(t->prev->lexeme, " ") != 0)
        {
            char* _Owner copy = strdup(" ");
            if (copy != NULL)
            {
                free(t->prev->lexeme);
                t->prev->lexeme = copy;
            }
        }
        t->flags |= TK_FLAG_HAS_SPACE_BEFORE;
        return;
    }
}

void format_ensure_no_space_before(struct token* t)
{
    if (t->prev && t->prev->type == TK_BLANKS)
    {
        if (t->prev->lexeme[0] != '\0')
        {
            char* _Owner copy = strdup("");
            if (copy != NULL)
            {
                free(t->prev->lexeme);
                t->prev->lexeme = copy;
            }
        }
        t->flags &= ~TK_FLAG_HAS_SPACE_BEFORE;
    }
}


static const char* _Notnull format_line_indent_before(const struct token* t)
{
    const struct token* p = t->prev;
    while (p && (p->type == TK_BLANKS || p->type == TK_NEWLINE))
        p = p->prev;
    if (p == NULL)
        return "";

    const struct token* line_start = p;
    while (line_start->prev && line_start->prev->type != TK_NEWLINE)
        line_start = line_start->prev;

    return line_start->type == TK_BLANKS ? line_start->lexeme : "";
}

static void format_set_blanks_lexeme(struct token* blanks_token, const char* text)
{
    if (strcmp(blanks_token->lexeme, text) == 0)
        return;

    char* _Owner copy = strdup(text);
    if (copy == NULL)
        return;

    free(blanks_token->lexeme);
    blanks_token->lexeme = copy;
}

static void format_indent_string(const struct parser_ctx* ctx, int level, char* buf, size_t bufsize)
{
    if (level < 0)
        level = 0;

    int n;
    if (ctx->options.style.indent_style == INDENT_STYLE_TABS)
    {
        n = level < (int)bufsize - 1 ? level : (int)bufsize - 1;
        memset(buf, '\t', (size_t)n);
    }
    else
    {
        const int width = ctx->options.style.indent_width > 0 ? ctx->options.style.indent_width : 4;
        const int columns = level * width;
        n = columns < (int)bufsize - 1 ? columns : (int)bufsize - 1;
        memset(buf, ' ', (size_t)n);
    }
    buf[n] = '\0';
}

static void format_ensure_brace_own_line_indented(struct token* t, const char* indent)
{
    if (t->prev && t->prev->type == TK_BLANKS &&
        t->prev->prev && t->prev->prev->type == TK_NEWLINE)
    {
        format_set_blanks_lexeme(t->prev, indent);
        return;
    }

    if (t->prev && (t->prev->type == TK_NEWLINE || t->prev->type == TK_BLANKS))
    {
        char combined[300];
        snprintf(combined, sizeof combined, "\n%s", indent);
        format_set_blanks_lexeme(t->prev, combined);
        t->prev->type = TK_NEWLINE;
        t->prev->flags |= TK_FLAG_HAS_NEWLINE_BEFORE;
        t->flags &= ~TK_FLAG_HAS_SPACE_BEFORE;
    }
}

void format_align_if_already_wrapped(struct token* t, const char* indent)
{
    /*
        Unlike format_ensure_brace_own_line_indented(), this never forces a
        token onto its own line - it only re-indents a token that source
        already put on a new line. A plain space (TK_BLANKS whose previous
        token is not a newline) means the token is a same-line continuation,
        which must be left untouched.
    */
    if (t->prev && t->prev->type == TK_BLANKS &&
        t->prev->prev && t->prev->prev->type == TK_NEWLINE)
    {
        format_set_blanks_lexeme(t->prev, indent);
    }
    else if (t->prev && t->prev->type == TK_NEWLINE)
    {
        char combined[300] = { 0 };
        snprintf(combined, sizeof combined, "\n%s", indent);
        format_set_blanks_lexeme(t->prev, combined);
    }
}

void format_align_to_column_if_already_wrapped(struct token* t, int column)
{
    /*
        column is 1-based (struct token::col convention) - the number of
        leading spaces to reproduce is one less.
    */
    char indent[256] = { 0 };
    int spaces = column > 0 ? column - 1 : 0;
    if (spaces > (int)sizeof(indent) - 1)
        spaces = (int)sizeof(indent) - 1;
    memset(indent, ' ', (size_t)spaces);
    indent[spaces] = '\0';
    format_align_if_already_wrapped(t, indent);
}

static void format_ensure_brace_own_line(struct token* t)
{
    format_ensure_brace_own_line_indented(t, format_line_indent_before(t));
}

static void format_align_own_line_brace_if_present(const struct parser_ctx* ctx, struct token* t)
{
    if (!format_active_for(ctx, t))
        return;

    const bool already_own_line =
        (t->prev && t->prev->type == TK_BLANKS &&
            t->prev->prev && t->prev->prev->type == TK_NEWLINE) ||
        (t->prev && t->prev->type == TK_NEWLINE);

    if (!already_own_line)
        return;

    char indent[256] = { 0 };
    format_indent_string(ctx, ctx->format_indent_level, indent, sizeof indent);
    format_ensure_brace_own_line_indented(t, indent);
}

static void format_ensure_brace_same_line(struct token* t)
{
    if (t->prev && t->prev->type == TK_BLANKS &&
        !(t->prev->prev && t->prev->prev->type == TK_NEWLINE))
    {
        return; /* already: single-line space before the brace */
    }

    if (t->prev && t->prev->type == TK_BLANKS &&
        t->prev->prev && t->prev->prev->type == TK_NEWLINE)
    {
        format_set_blanks_lexeme(t->prev->prev, "");
        format_set_blanks_lexeme(t->prev, " ");
        t->flags |= TK_FLAG_HAS_SPACE_BEFORE;
        return;
    }
    if (t->prev && t->prev->type == TK_NEWLINE)
    {
        format_set_blanks_lexeme(t->prev, " ");
        t->prev->type = TK_BLANKS;
        t->flags |= TK_FLAG_HAS_SPACE_BEFORE;
        return;
    }
    /* nothing between the previous token and t at all - nothing to mutate */
}
static void type_set_current_function_for_own_params(struct type* p_type, struct declarator* p_new_owner);
static void scope_set_current_function_for_own_params(const struct scope* p_parameters_scope, struct declarator* p_new_owner);

static void check_open_brace_style(const struct parser_ctx* ctx, const struct token* token)
{
    /* token points to { */

    if (token->level == 0 &&
        !(token->flags & TK_FLAG_MACRO_EXPANDED) &&
        token->type == '{' &&
        token->prev &&
        is_diagnostic_enabled(&ctx->options, W_STYLE))
    {
        /*
        * Allman style: { must be on its own line, preceded by optional
        * indentation whitespace (TK_BLANKS) then a newline (TK_NEWLINE).
        */
        const bool allman_ok =
            (token->prev->type == TK_BLANKS &&
                token->prev->prev &&
                token->prev->prev->type == TK_NEWLINE) ||
            (token->prev->type == TK_NEWLINE);

        /*
        * K&R style: { must appear on the same line as the controlling
        * statement, preceded by a single space (TK_BLANKS) that is NOT
        * itself preceded by a newline.
        */
        const bool knr_ok =
            token->prev->type == TK_BLANKS &&
            !(token->prev->prev && token->prev->prev->type == TK_NEWLINE);

        if (format_active_for(ctx, token))
        {
            if (ctx->options.style.open_brace_style == BRACE_STYLE_ALLMAN)
            {
                /*
                    not gated on !allman_ok: that check only asks whether the
                    brace is on its own line, not whether its indentation
                    matches the statement that controls it
                */
                format_ensure_brace_own_line((struct token*)token);
            }
            else /* BRACE_STYLE_KNR */
            {
                if (!knr_ok)
                    format_ensure_brace_same_line((struct token*)token);
            }
            return;
        }

        if (ctx->options.style.open_brace_style == BRACE_STYLE_ALLMAN)
        {
            if (!allman_ok)
            {
                diagnostic(W_STYLE, ctx, token, NULL, "not following correct brace style {");
            }
        }
        else /* BRACE_STYLE_KNR */
        {
            if (!knr_ok)
            {
                diagnostic(W_STYLE, ctx, token, NULL, "not following correct brace style {");
            }
            else
            {
                check_knr_brace_space_style(ctx, token);
            }
        }
    }
}

static void check_close_brace_style(const struct parser_ctx* ctx, const struct token* token)
{
    /* token points to } */

    if (token->level == 0 &&
        !(token->flags & TK_FLAG_MACRO_EXPANDED) &&
        token->type == '}' &&
        token->prev &&
        token->prev->prev &&
        is_diagnostic_enabled(&ctx->options, W_STYLE))
    {
        /*
        * All styles require } on its own line, preceded by indentation
        * whitespace (TK_BLANKS) then a newline (TK_NEWLINE), or directly
        * preceded by a newline when at column 0.
        */
        const bool close_ok =
            (token->prev->type == TK_BLANKS &&
                token->prev->prev->type == TK_NEWLINE) ||
            (token->prev->type == TK_NEWLINE);

        if (!close_ok)
        {
            if (format_active_for(ctx, token))
                format_ensure_brace_own_line((struct token*)token);
            else
                diagnostic(W_STYLE, ctx, token, NULL, "not following correct close brace style }");
        }
    }
}

static void check_func_open_brace_style(const struct parser_ctx* ctx, const struct token* token)
{
    /* token points to { */

    if (token->level == 0 &&
        !(token->flags & TK_FLAG_MACRO_EXPANDED) &&
        token->type == '{' &&
        token->prev &&
        is_diagnostic_enabled(&ctx->options, W_STYLE))
    {
        /*
        * Allman style for function bodies: { must be at the start of a new
        * line (directly preceded by TK_NEWLINE, column 0).
        */
        const bool func_allman_ok = (token->prev->type == TK_NEWLINE);

        /*
        * K&R style for function bodies: { on the same line as the signature,
        * preceded by a space that is NOT itself preceded by a newline.
        */
        const bool func_knr_ok =
            token->prev->type == TK_BLANKS &&
            !(token->prev->prev && token->prev->prev->type == TK_NEWLINE);

        if (format_active_for(ctx, token))
        {
            if (ctx->options.style.func_open_brace_style == FUNC_BRACE_STYLE_ALLMAN)
            {
                if (!func_allman_ok)
                    format_ensure_brace_own_line((struct token*)token);
            }
            else /* FUNC_BRACE_STYLE_KNR */
            {
                if (!func_knr_ok)
                    format_ensure_brace_same_line((struct token*)token);
            }
            return;
        }

        if (ctx->options.style.func_open_brace_style == FUNC_BRACE_STYLE_ALLMAN)
        {
            if (!func_allman_ok)
            {
                diagnostic(W_STYLE, ctx, token, NULL, "not following correct brace style {");
            }
        }
        else /* FUNC_BRACE_STYLE_KNR */
        {
            if (!func_knr_ok)
            {
                diagnostic(W_STYLE, ctx, token, NULL, "not following correct brace style {");
            }
            else
            {
                check_knr_brace_space_style(ctx, token);
            }
        }
    }
}

static void check_keyword_space_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !ctx->options.style.space_after_keyword)
    {
        return;
    }

    if (format_active_for(ctx, token))
    {
        format_ensure_one_space_before((struct token*)token);
        return;
    }

    if (!token_is_one_space(token->prev))
    {
        diagnostic(W_STYLE, ctx, token, NULL, "expected one space between keyword and '('");
    }
}

static void check_indentation_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    /*
        Unlike the other format_active_for()-gated fixers, this one never
        rewrites `token` itself - only token->prev, the blanks/newline
        before it, which is always literal source text even when `token`
        is a macro's expansion (e.g. `bool`/`true`/`false` from
        stdbool.h). A line starting with one of those must still be
        reindented, so - unlike format_active_for() - TK_FLAG_MACRO_EXPANDED
        is not checked here.
    */
    if (token->level != 0)
    {
        return;
    }

    /*
        We only care about the first token on a line - either an indentation
        run (TK_BLANKS) right after a TK_NEWLINE, or the newline directly
        (a token sitting at column 0). Anything else is a continuation of the
        line above and is left alone.

        A macro-expanded token (e.g. `bool` expanding to `_Bool`) sits right
        after the original, non-final invocation token - kept in the list
        for tooling but never printed - instead of directly after the
        line's real TK_BLANKS/TK_NEWLINE. Skip over any such non-final,
        non-whitespace tokens to reach the genuine previous blanks/newline;
        TK_BLANKS/TK_NEWLINE themselves are excluded from the skip because
        they are never marked final (the compiler doesn't see whitespace),
        so stop at the first one found either way.
    */
    /* formatting rewrites the blanks of the previous token */
    struct token* prev = (struct token*)token->prev;
    while (prev != NULL &&
        prev->type != TK_BLANKS &&
        prev->type != TK_NEWLINE &&
        !(prev->flags & TK_FLAG_FINAL))
    {
        prev = prev->prev;
    }

    const bool has_indent_run =
        prev != NULL &&
        prev->type == TK_BLANKS &&
        prev->prev != NULL &&
        prev->prev->type == TK_NEWLINE;

    const bool at_column_zero =
        prev != NULL && prev->type == TK_NEWLINE;

    if (!has_indent_run && !at_column_zero)
        return;

    /*
        Same conditions as format_active_for(), minus the
        TK_FLAG_MACRO_EXPANDED check - see the comment above this
        function for why that check doesn't apply here.
    */
    const bool active =
        ctx->options.format &&
        token->level == 0 &&
        (token->flags & TK_FLAG_ACTIVE) &&
        format_token_in_range(ctx, token);

    if (active)
    {
        /*
            format_indent_level counts '{'/'}' nesting as the parser walks the
            file (see compound_statement()), which is exactly the depth a
            block-item's line should be indented to
        */
        char buf[256] = { 0 };
        format_indent_string(ctx, ctx->format_indent_level, buf, sizeof buf);

        if (has_indent_run)
        {
            if (prev)
                format_set_blanks_lexeme(prev, buf);
        }
        else if (buf[0] != '\0')
        {
            /*
                at_column_zero: prev is a bare newline (see the checks
                above) - fold the indent into ITS lexeme instead of inserting
                a separate token for it (see format_ensure_one_space_before()'s
                comment on why -format never inserts).
            */
            if (prev)
            {
                char combined[300] = { 0 };
                snprintf(combined, sizeof combined, "\n%s", buf);
                format_set_blanks_lexeme(prev, combined);
            }
        }

        return;
    }

    if (!has_indent_run)
        return; /* at column 0: nothing to diagnose, same as before */

    if (prev == NULL) return;

    const char* blanks = prev->lexeme;

    /* Count tabs and spaces in the indentation run. */
    int tab_count = 0;
    int space_count = 0;
    for (const char* p = blanks; *p != '\0'; p++)
    {
        if (*p == '\t')
            tab_count++;
        else if (*p == ' ')
            space_count++;
        else
            break; /* non-whitespace should not appear here */
    }

    if (ctx->options.style.indent_style == INDENT_STYLE_TABS)
    {
        if (tab_count == 0 && space_count > 0)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "style requires tab indentation, not spaces");
        }
    }
    else
    {
        /* Space indentation: no tabs allowed. */
        if (tab_count > 0)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "use spaces for indentation, not tabs");
        }
        else if (ctx->options.style.indent_width > 0 &&
            space_count % ctx->options.style.indent_width != 0)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "indentation should be a multiple of %d spaces",
                ctx->options.style.indent_width);
        }
    }
}

static void format_refix_preceding_comments(const struct parser_ctx* ctx, const struct token* _Opt boundary)
{
    /*
        -format only: outside it this is pure extra work, and worse than
        that, check_indentation_style() would diagnose the same comment a
        second time in plain -style mode (no -format), duplicating whatever
        warning it already produced during parser_skip_blanks()'s own pass
        over the same token.
    */
    if (!ctx->options.format)
        return;

    if (boundary == NULL)
        return;

    const struct token* p = boundary->prev;
    while (p != NULL)
    {
        if (p->type == TK_LINE_COMMENT || p->type == TK_COMMENT)
        {
            check_indentation_style(ctx, p);

            p = p->prev;
        }
        else if (p->type == TK_BLANKS || p->type == TK_NEWLINE)
        {
            p = p->prev;
        }
        else
        {
            break;
        }
    }
}

static void check_space_after_comma_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;
    assert(token->type == ',');

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !is_diagnostic_enabled(&ctx->options, W_STYLE) ||
        !ctx->options.style.space_after_comma)
    {
        return;
    }

    if (token->next == NULL)
        return;

    if (token_is_one_space(token->next))
    {
    }
    else if (token_is_newline(token->next))
    {
    }
    else
    {
        diagnostic(W_STYLE, ctx, token, NULL, "expected one space after ','");
    }
}

static void check_single_declarator_per_declaration_style(const struct parser_ctx* ctx, const struct token* comma_token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;
    assert(comma_token->type == ',');

    if (comma_token->level != 0 ||
        (comma_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !ctx->options.style.single_declarator_per_declaration)
    {
        return;
    }

    diagnostic(W_STYLE, ctx, comma_token, NULL, "multiple declarators in a declaration");
}

static void check_no_space_before_semicolon_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !ctx->options.style.no_space_before_semicolon)
    {
        return;
    }

    if (token_is_blank(token->prev))
    {
        diagnostic(W_STYLE, ctx, token, NULL, "no space before ';'");
    }
}

static void check_knr_brace_space_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 || (token->flags & TK_FLAG_MACRO_EXPANDED))
    {
        return;
    }

    if (!token_is_one_space(token->prev))
    {
        diagnostic(W_STYLE, ctx, token, NULL,
            "expected exactly one space before '{'");
    }
}

void scope_destroy(_Dtor struct scope* p)
{
    hashmap_destroy(&p->tags);
    hashmap_destroy(&p->variables);
}

void scope_swap(struct scope* a, struct scope* b)
{
    struct scope temp = *a;
    *a = *b;
    *b = temp;
}

static void check_pointer_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 || (token->flags & TK_FLAG_MACRO_EXPANDED))
    {
        return;
    }

    const bool space_before =
        token->prev != NULL &&
        token->prev->type == TK_BLANKS &&
        !(token->prev->prev != NULL &&
            token->prev->prev->type == TK_NEWLINE);

    const bool space_after =
        token->next != NULL &&
        (token->next->type == TK_BLANKS ||
            token->next->type == ')' ||
            token->next->type == '*');

    if (ctx->options.style.pointer_style == POINTER_STYLE_WEST)
    {
        /* West: space before *, no space after.  "int *p" */
        if (!space_before || space_after)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "pointer '*' should be adjacent to the name: 'type *name'");
        }
    }
    else /* POINTER_STYLE_EAST */
    {
        /* East: no space before *, space after.  "int* p" */
        if (space_before || !space_after)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "pointer '*' should be adjacent to the type: 'type* name'");
        }
    }
}

static void check_else_placement_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED))
    {
        return;
    }

    const bool else_on_new_line =
        (token->prev != NULL && token->prev->type == TK_NEWLINE) ||
        (token->prev != NULL && token->prev->type == TK_BLANKS &&
            token->prev->prev != NULL && token->prev->prev->type == TK_NEWLINE);

    if (format_active_for(ctx, token))
    {
        /*
            format_ensure_brace_own_line_indented()/_same_line() aren't
            brace-specific despite the name - they just put a token on its own
            line (at this exact indent) or on the previous line (with one
            space), which is exactly what 'else' needs too. ctx->format_indent_level
            is already back to the level of the controlling 'if' by the time
            we get here (the if-branch's compound_statement/secondary_block
            already closed and decremented it).
        */
        if (ctx->options.style.else_style == ELSE_STYLE_SAME_LINE)
        {
            format_ensure_brace_same_line((struct token*)token);
        }
        else
        {
            char indent[256] = { 0 };
            format_indent_string(ctx, ctx->format_indent_level, indent, sizeof indent);
            format_ensure_brace_own_line_indented((struct token*)token, indent);
        }
        return;
    }

    if (ctx->options.style.else_style == ELSE_STYLE_SAME_LINE)
    {
        if (else_on_new_line)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "'else' should be on the same line as '}': '} else'");
        }
    }
    else /* ELSE_STYLE_NEW_LINE */
    {
        if (!else_on_new_line)
        {
            diagnostic(W_STYLE, ctx, token, NULL,
                "'else' should be on a new line after '}'");
        }
    }
}

static void check_return_space_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !ctx->options.style.space_after_return)
    {
        return;
    }

    if (token->next == NULL)
        return;

    if (token->next->type == ';')
    {
    }
    else if (token_is_one_space(token->next))
    {
    }
    else
    {
        diagnostic(W_STYLE, ctx, token, NULL,
            "expected one space between 'return' and expression");
    }
}

static void check_no_space_before_paren_style(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE))
        return;

    if (token->level != 0 ||
        (token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !ctx->options.style.no_space_before_call_paren)
    {
        return;
    }

    if (token->type != '(')
        return;

    /* Skip if preceded by a keyword — those are handled by check_keyword_space_style */
    if (token->prev != NULL && token->prev->type == TK_BLANKS &&
        token->prev->prev != NULL)
    {
        const int prev_type = token->prev->prev->type;
        if (prev_type == TK_KEYWORD_IF ||
            prev_type == TK_KEYWORD_FOR ||
            prev_type == TK_KEYWORD_WHILE ||
            prev_type == TK_KEYWORD_SWITCH ||
            prev_type == TK_KEYWORD_RETURN)
        {
            return;
        }
    }

    if (token_is_blank(token->prev))
    {
        diagnostic(W_STYLE, ctx, token, NULL,
            "no space between function name and '('");
    }
}

void scope_list_push(struct scope_list* list, struct scope* pnew)
{
    if (list->tail)
        pnew->scope_level = list->tail->scope_level + 1;

    if (list->head == NULL)
    {
        list->head = pnew;
        list->tail = pnew;
        // pnew->prev = list->tail;
    }
    else
    {
        assert(list->tail != NULL);
        pnew->previous = list->tail;
        list->tail->next = pnew; //lint 33 assert line 958
        list->tail = pnew;
    }
}

void scope_list_pop(struct scope_list* list)
{

    if (list->head == NULL)
        return;
    assert(list->tail != NULL);
    struct scope* p = list->tail;
    if (list->head == list->tail)
    {
        list->head = NULL;
        list->tail = NULL;
    }
    else
    {
        list->tail = list->tail->previous; //lint 33 assert line 970
        if (list->tail == list->head)
        {
            assert(list->tail != NULL);
            list->tail->next = NULL;
            list->tail->previous = NULL;
        }
    }
    p->next = NULL; //lint 33 assert line 970
    p->previous = NULL; //lint 33 assert line 970
}

void parser_ctx_destroy(_Dtor struct parser_ctx* ctx)
{
    label_list_clear(&ctx->label_list);
    assert(ctx->label_list.head == NULL);
    assert(ctx->label_list.tail == NULL);

    block_item_list_destroy(&ctx->used_incomplete_enums);

    diagnostic_queue_destroy(&ctx->diagnostic_queue);

    if (ctx->sarif_file)
    {
        fclose(ctx->sarif_file);
    }
}

static void diagnostic_print(const struct diagnostic_item* e, struct parser_ctx* ctx)
{
    if (e->is_error)
        ctx->p_report->error_count++;
    else if (e->is_warning)
        ctx->p_report->warnings_count++;
    else if (e->is_note)
        ctx->p_report->info_count++;

    if (e->text)
        fputs(e->text, stdout);

    if (ctx->sarif_file && e->sarif_text)
    {
        if (ctx->sarif_entries > 0)
            fprintf(ctx->sarif_file, "   ,\n");
        ctx->sarif_entries++;
        fputs(e->sarif_text, ctx->sarif_file);
    }

    const struct diagnostic_item* child = e->children.head;
    while (child)
    {
        diagnostic_print(child, ctx);
        child = child->next;
    }
}

/* Free one entry and all its children. next must already be detached. */
static void diagnostic_free(struct diagnostic_item* _Owner _Opt e)
{
    if (e)
    {
        struct diagnostic_item* _Owner child = e->children.head;
        while (child)
        {
            struct diagnostic_item* _Owner next_child = child->next;
            child->next = NULL;
            diagnostic_free(child);
            child = next_child;
        }
        assert(e->next == NULL);
        free(e->text);
        free(e->sarif_text);
        free(e); //lint 29 assert line 1048
    }
}

void diagnostic_queue_add(struct diagnostic_queue* q, struct diagnostic_item* _Owner e)
{
    if (q->tail)
    {
        assert(q->tail->next == NULL);
        q->tail->next = e; //lint 26 assert line 1059
    }
    else
    {
        assert(q->head == NULL);
        q->head = e; //lint 26 assert line 1064
    }
    q->tail = e;
    q->count++;
}

void diagnostic_queue_flush(struct diagnostic_queue* db, struct parser_ctx* ctx)
{
    struct diagnostic_item* _Owner it = db->head;
    while (it)
    {
        diagnostic_print(it, ctx);

        struct diagnostic_item* _Owner next = it->next;
        it->next = NULL;
        diagnostic_free(it);
        it = next;
    }
    db->head = NULL;
    db->tail = NULL;
    db->count = 0;
}

/*
* A //lint belongs to the statement that just ended, so it removes the most
* recent queued diagnostic with that id, not the oldest: an unsuppressed one
* far above (same id) must stay reported.
*/
bool diagnostic_queue_remove(struct diagnostic_queue* q, enum diagnostic_id id)
{
    struct diagnostic_item* found = NULL;
    struct diagnostic_item* found_prev = NULL;

    struct diagnostic_item* prev = NULL;
    struct diagnostic_item* it = q->head;
    while (it)
    {
        if (it->id == id)
        {
            found = it;
            found_prev = prev;
        }
        prev = it;
        it = it->next;
    }

    if (found == NULL)
        return false;

    if (found_prev)
    {
        found_prev->next = found->next; //lint 26
    }
    else
    {
        q->head = found->next; //lint 26
    }

    if (q->tail == found)
        q->tail = found_prev;

    found->next = NULL;
    diagnostic_free(found); //lint 78
    q->count--;
    return true; //lint 31 q->tail was moved off found above
}

int parse_diagnostic_suppression(const char* p, int ids[], int ids_max)
{
    if (ids_max <= 0) return 0;

    /* skip comment delimiter */
    if (p[0] == '/' && p[1] == '/') p += 2;
    else if (p[0] == '/' && p[1] == '*') p += 2;

    /* skip spaces */
    while (*p == ' ' || *p == '\t') p++;

    /* must start with "lint" followed by a space or tab */
    if (strncmp(p, "lint", 4) != 0) return 0;
    if (p[4] != ' ' && p[4] != '\t') return 0;

    p += 4;

    int count = 0;
    while (*p && count < ids_max)
    {
        while (*p == ' ' || *p == '\t' || *p == ',') p++;

        if (*p >= '0' && *p <= '9')
        {
            unsigned int id = 0;
            while (*p >= '0' && *p <= '9')
            {
                if (id > ((unsigned int)INT_MAX - (*p - '0')) / 10)
                    return -1;
                id = id * 10 + (*p - '0');
                p++;
            }

            if (id > INT_MAX)
                return -1;

            ids[count++] = id;
        }
        else
        {
            break;
        }
    }
    return count;
}

void diagnostic_queue_destroy(_Dtor struct diagnostic_queue* db)
{
    struct diagnostic_item* _Owner it = db->head;
    while (it)
    {
        struct diagnostic_item* _Owner next = it->next;
        it->next = NULL;
        diagnostic_free(it);
        it = next;
    }
    db->head = NULL;
    db->tail = NULL;
}

static void stringfy(const char* input, char* json_str_message, int output_size)
{
    static const char* const hex = "0123456789abcdef";

    if (output_size <= 0)
        return;

    json_str_message[0] = '\0'; /* out */

    int k = 0;
    for (; *input != '\0'; input++)
    {
        const unsigned char c = (unsigned char)*input;

        char escape[6];
        int n = 0;

        switch (c)
        {
        case '\"': escape[0] = '\\'; escape[1] = '\"'; n = 2; break;
        case '\\': escape[0] = '\\'; escape[1] = '\\'; n = 2; break;
        case '\n': escape[0] = '\\'; escape[1] = 'n'; n = 2; break;
        case '\r': escape[0] = '\\'; escape[1] = 'r'; n = 2; break;
        case '\t': escape[0] = '\\'; escape[1] = 't'; n = 2; break;
        case '\b': escape[0] = '\\'; escape[1] = 'b'; n = 2; break;
        case '\f': escape[0] = '\\'; escape[1] = 'f'; n = 2; break;
        default:
            if (c < 0x20)
            {
                escape[0] = '\\';
                escape[1] = 'u';
                escape[2] = '0';
                escape[3] = '0';
                escape[4] = hex[(c >> 4) & 0x0F];
                escape[5] = hex[c & 0x0F];
                n = 6;
            }
            else
            {
                /* bytes >= 0x80 pass through: the message is already UTF-8 */
                escape[0] = (char)c;
                n = 1;
            }
            break;
        }

        if (k + n > output_size - 1)
            break;

        for (int i = 0; i < n; i++)
            json_str_message[k++] = escape[i];
    }

    json_str_message[k] = '\0';
}

static void ss_print_sarif_uri(struct osstream* ss, const char* _Opt path)
{
    static const char* const hex = "0123456789ABCDEF";

    char resolved[FS_MAX_PATH] = { 0 };
    const char* p = (path != NULL) ? path : "";

    if (p[0] != '\0' && realpath(p, resolved) != NULL && resolved[0] != '\0')
        p = resolved;

    ss_fprintf(ss, "file:///");

    /* the "///" above already carries the root separator */
    while (*p == '/' || *p == '\\')
        p++;

    for (; *p != '\0'; p++)
    {
        const unsigned char c = (unsigned char)*p;

        if (c == '/' || c == '\\')
            ss_putc('/', ss);
        else if ((c >= 'a' && c <= 'z') ||
                 (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') ||
                 c == '-' || c == '.' || c == '_' || c == '~' || c == ':')
            ss_putc((char)c, ss);
        else
            ss_fprintf(ss, "%%%c%c", hex[(c >> 4) & 0x0F], hex[c & 0x0F]);
    }
}


static void ss_append_indented(struct osstream* dest, const char* text)
{
    bool at_line_start = true;
    for (const char* p = text; *p != '\0'; p++)
    {
        /*
            Nothing to indent on an empty line -- and the text ends with '\n',
            so this also avoids indenting past the last line.
        */
        if (at_line_start && *p != '\n')
            ss_fprintf(dest, "  ");

        ss_putc(*p, dest);
        at_line_start = (*p == '\n');
    }
}

_Bool diagnostic(enum diagnostic_id w,
    const struct parser_ctx* ctx,
    const struct token* _Opt p_token_opt,
    const struct marker* _Opt p_marker_temp,
    const char* fmt, ...)
{
    if (options_diagnostic_is_muted(&ctx->options, w))
        return false;

    const bool color_enabled = !ctx->options.color_disabled;

    bool included_file_location = false;
    struct marker marker = { 0 };
    if (p_marker_temp == NULL)
    {
        if (p_token_opt == NULL) return false;

        marker.file = p_token_opt->token_origin ? p_token_opt->token_origin->lexeme : "";
        marker.line = p_token_opt->line;
        marker.start_col = p_token_opt->col;
        marker.end_col = p_token_opt->col;
        marker.p_token_caret = p_token_opt;
        included_file_location = p_token_opt->level > 0;
    }
    else
    {
        // _Assert(p_token_opt == NULL);
        marker = *p_marker_temp;
        if (marker.p_token_caret)
            p_token_opt = marker.p_token_caret;
        else if (marker.p_token_begin)
            p_token_opt = marker.p_token_begin;

        if (p_token_opt == NULL) return false;
        marker.file = p_token_opt->token_origin ? p_token_opt->token_origin->lexeme : "";
        included_file_location = p_token_opt->level > 0;

        marker.line = p_token_opt->line;
        marker.start_col = p_token_opt->col;
        marker.end_col = p_token_opt->col;
    }

    const bool is_error = options_diagnostic_is_error(&ctx->options, w);
    const bool is_warning = options_diagnostic_is_warning(&ctx->options, w);
    const bool is_note = options_diagnostic_is_note(&ctx->options, w);
    const bool is_location = (w == W_LOCATION);

    if (is_error)
    {
        /* counted at print time */
        ctx->p_report->has_errors = true;
    }
    else if (is_location)
    {
    }
    else if (is_warning)
    {
        /* warnings inside headers are ignored */
        if (included_file_location)
        {
            return false;
        }
    }
    else if (is_note)
    {
        /* notes inside headers are ignored, except the -find-definition result */
        if (included_file_location && w != W_FIND_DEFINITION)
        {
            return false;
        }
    }
    else
    {
        return false;
    }

    const char* func_name = "module";
    if (ctx->p_current_function_opt)
    {
        if (ctx->p_current_function_opt->name_opt)
            func_name = ctx->p_current_function_opt->name_opt->lexeme;
        else
            func_name = "unnamed";
    }

    /* format the user message */
    char buffer[200] = { 0 };
    va_list args = { 0 };
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    struct diagnostic_queue* db = &((struct parser_ctx*)ctx)->diagnostic_queue;

    /* bound only: a smaller limit flushes before a statement's //lint can remove its own diagnostics */
    if (db->count > 1000)
    {
        diagnostic_queue_flush(db, (struct parser_ctx*)ctx);
    }

    struct diagnostic_item* _Owner e = calloc(1, sizeof * e);
    if (e == NULL) return false;

    e->line = marker.line;
    e->id = w;
    e->is_error = is_error;
    e->is_warning = is_warning;
    e->is_note = is_note;
    e->is_location = is_location;
    e->next = NULL;

    /* build the complete formatted stdout text */
    struct osstream ss = { 0 };

    /* a report mode result can be in any file of the project: full path */
    ss_print_diagnostic_header(&ss, marker.file, marker.line, marker.start_col,
        ctx->options.diagnostic_ouput_format, color_enabled, included_file_location || options_is_report_mode(&ctx->options),
        w, is_error, is_warning, is_note, buffer);

    struct marker m = marker; /* ss_print_line_and_token writes start/end col back */

    if (ctx->options.diagnostic_ouput_format != DIAGNOSTIC_OUTPUT_FORMAT_MSVC)
    {
        ss_print_line_and_token(&ss, &m, color_enabled);
    }

    /*
    * Indent notes under the diagnostic they belong to. A note is always
    * subordinate to the error/warning above it, but printed flush left it
    * reads as a peer -- and a warning carrying a path of several notes
    * (each of which brings its own source line and caret) then runs
    * together with the next warning, leaving no visual break to show where
    * one finding ends and the next begins. Two spaces on every line of the
    * note's text, not just its first, so the quoted source line and caret
    * shift with the header they describe.
    */
    if ((is_note || is_location) && ss.c_str != NULL)
    {
        struct osstream indented = { 0 };
        ss_append_indented(&indented, ss.c_str);
        ss_swap(&ss, &indented);
        ss_close(&indented);
    }

    e->text = ss.c_str;
    ss.c_str = NULL;
    ss_close(&ss);

    /* build the complete SARIF entry text (separator + sarif_entries handled at flush) */
    if (ctx->sarif_file)
    {
        /*
        * `buffer` holds at most 200 bytes, but escaping can grow a byte to
        * six (\u00XX), so the destination has to allow for the worst case --
        * at 200 the message was silently clipped, and clipped mid-escape it
        * took the whole log down with it.
        */
        char sarif_message[200 * 6 + 1] = { 0 };
        stringfy(buffer, sarif_message, sizeof sarif_message);

        /*
            an identifier needs no escaping, but "module"/"unnamed" aside this
            is a lexeme straight from the source - route it through the same
            escape so a surprising one cannot break the log
        */
        char sarif_func_name[200 * 6 + 1] = { 0 };
        stringfy(func_name, sarif_func_name, sizeof sarif_func_name);

        struct osstream sarif_ss = { 0 };

        ss_fprintf(&sarif_ss, "   {\n");
        ss_fprintf(&sarif_ss, "     \"ruleId\":\"C%d\",\n", w);

        /*
            W_LOCATION carries no severity of its own - it annotates the
            diagnostic above it, so it reports as a note rather than
            inheriting SARIF's "warning" default for a missing level
        */
        if (is_error) ss_fprintf(&sarif_ss, "     \"level\":\"error\",\n");
        else if (is_warning) ss_fprintf(&sarif_ss, "     \"level\":\"warning\",\n");
        else ss_fprintf(&sarif_ss, "     \"level\":\"note\",\n");

        ss_fprintf(&sarif_ss, "     \"message\": {\n");
        ss_fprintf(&sarif_ss, "            \"text\": \"%s\"\n", sarif_message);
        ss_fprintf(&sarif_ss, "      },\n");
        ss_fprintf(&sarif_ss, "      \"locations\": [\n");
        ss_fprintf(&sarif_ss, "       {\n");
        ss_fprintf(&sarif_ss, "       \"physicalLocation\": {\n");
        ss_fprintf(&sarif_ss, "             \"artifactLocation\": {\n");
        ss_fprintf(&sarif_ss, "                 \"uri\": \"");
        ss_print_sarif_uri(&sarif_ss, m.file);
        ss_fprintf(&sarif_ss, "\"\n");
        ss_fprintf(&sarif_ss, "              },\n");
        ss_fprintf(&sarif_ss, "              \"region\": {\n");
        ss_fprintf(&sarif_ss, "                  \"startLine\": %d,\n", m.line);
        ss_fprintf(&sarif_ss, "                  \"startColumn\": %d,\n", m.start_col);
        ss_fprintf(&sarif_ss, "                  \"endLine\": %d,\n", m.line);
        ss_fprintf(&sarif_ss, "                  \"endColumn\": %d\n", m.end_col);
        ss_fprintf(&sarif_ss, "               }\n");
        ss_fprintf(&sarif_ss, "         },\n");
        ss_fprintf(&sarif_ss, "         \"logicalLocations\": [\n");
        ss_fprintf(&sarif_ss, "          {\n");
        ss_fprintf(&sarif_ss, "              \"fullyQualifiedName\": \"%s\",\n", sarif_func_name);
        ss_fprintf(&sarif_ss, "              \"decoratedName\": \"%s\",\n", sarif_func_name);
        ss_fprintf(&sarif_ss, "              \"kind\": \"%s\"\n", "function");
        ss_fprintf(&sarif_ss, "          }\n");
        ss_fprintf(&sarif_ss, "         ]\n");
        ss_fprintf(&sarif_ss, "       }\n");
        ss_fprintf(&sarif_ss, "     ]\n");
        ss_fprintf(&sarif_ss, "   }\n");

        e->sarif_text = sarif_ss.c_str;
        sarif_ss.c_str = NULL;
        ss_close(&sarif_ss);
    }

    if (is_location)
    {
        /*
        * W_LOCATION is a child of the previous diagnostic.
        * Attach it to the tail entry's child queue regardless of line.
        */
        if (db->tail)
        {
            diagnostic_queue_add(&db->tail->children, e);
        }
        else
        {
            /* no parent yet — treat as a top-level entry */
            diagnostic_queue_add(db, e);
        }
    }
    else
    {
        diagnostic_queue_add(db, e);
    }

    return is_error || is_warning || is_note;
}

void print_scope(struct scope_list* e)
{
    printf("--- begin of scope---\n");
    struct scope* p = e->head;
    int level = 0;
    while (p)
    {
        if (p->variables.table)
        {
            for (int i = 0; i < p->variables.capacity; i++)
            {
                if (p->variables.table[i])
                {
                    for (int k = 0; k < level; k++)
                        printf(" ");
                    printf("%s\n", p->variables.table[i]->key);
                }
            }

            for (int i = 0; i < p->tags.capacity; i++)
            {
                if (p->tags.table[i]) //lint 33
                {
                    for (int k = 0; k < level; k++)
                        printf(" ");
                    printf("tag %s\n", p->tags.table[i]->key); //lint 33
                }
            }
        }

        level++;
        p = p->next;
    }
    printf("--- end of scope---\n");
}

bool first_of_function_specifier(const struct parser_ctx* ctx)
{
    const struct token* token = ctx->current;

    if (token == NULL)
        return false;

    return token->type == TK_KEYWORD_INLINE ||
        token->type == TK_KEYWORD__NORETURN;
}

bool first_of_enum_specifier_token(const struct token* token)
{
    return token->type == TK_KEYWORD_ENUM;
}

bool first_of_enum_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return first_of_enum_specifier_token(ctx->current);
}

bool first_of_alignment_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;
    return ctx->current->type == TK_KEYWORD__ALIGNAS;
}

bool first_of_atomic_type_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    /*
    * If the _Atomic keyword is immediately followed by a left parenthesis, it is interpreted
    * as a type specifier (with a type name), not as a type qualifier.
    */

    if (ctx->current->type == TK_KEYWORD__ATOMIC)
    {
        struct token* ahead = parser_look_ahead(ctx);
        if (ahead != NULL)
        {
            return ahead->type == '(';
        }
    }
    return false;
}

bool first_of_storage_class_specifier_token(const struct token* p_token)
{

    return p_token->type == TK_KEYWORD_TYPEDEF ||
        p_token->type == TK_KEYWORD_CONSTEXPR ||
        p_token->type == TK_KEYWORD_EXTERN ||
        p_token->type == TK_KEYWORD_STATIC ||
        p_token->type == TK_KEYWORD__THREAD_LOCAL ||
        p_token->type == TK_KEYWORD_AUTO ||
        p_token->type == TK_KEYWORD_REGISTER;
}

bool first_of_storage_class_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return first_of_storage_class_specifier_token(ctx->current);
}

bool first_of_struct_or_union_token(const struct token* token)
{
    return token->type == TK_KEYWORD_STRUCT || token->type == TK_KEYWORD_UNION;
}

bool first_of_struct_or_union(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return first_of_struct_or_union_token(ctx->current);
}

bool first_of_type_qualifier_token(const struct token* p_token)
{

    return p_token->type == TK_KEYWORD_CONST ||
        p_token->type == TK_KEYWORD_RESTRICT ||
        p_token->type == TK_KEYWORD_VOLATILE ||
        p_token->type == TK_KEYWORD__ATOMIC ||

        // MSVC
        p_token->type == TK_KEYWORD_MSVC__PTR32 ||
        p_token->type == TK_KEYWORD_MSVC__PTR64 ||
        p_token->type == TK_KEYWORD_MSVC__UNALIGNED ||

        /* extensions */
        p_token->type == TK_KEYWORD_CAKE_OUT ||
        p_token->type == TK_KEYWORD_CAKE_OWNER ||
        p_token->type == TK_KEYWORD_CAKE_DTOR ||
        p_token->type == TK_KEYWORD_CAKE_UNINITIALIZED ||
        p_token->type == TK_KEYWORD_CAKE_CLEAR ||
        p_token->type == TK_KEYWORD_CAKE_VIEW ||
        p_token->type == TK_KEYWORD_CAKE_OPT ||
        p_token->type == TK_KEYWORD_CAKE_NONNULL;

    // __fastcall
    // __stdcall
}

bool first_of_type_qualifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return first_of_type_qualifier_token(ctx->current);
}

struct map_entry* find_tag(struct parser_ctx* ctx, const char* lexeme, struct scope** _Opt ppscope_opt)
{
    if (ppscope_opt != NULL)
        *ppscope_opt = NULL; // out

    struct scope* scope = ctx->scopes.tail;
    while (scope)
    {
        struct map_entry* p_entry = hashmap_find(&scope->tags, lexeme);
        if (p_entry)
        {
            if (ppscope_opt)
                *ppscope_opt = scope;
            return p_entry;
        }
        scope = scope->previous;
    }
    return NULL;
}

struct map_entry* find_variables(const struct parser_ctx* ctx, const char* lexeme, struct scope** _Opt ppscope_opt)
{
    if (ppscope_opt != NULL)
        *ppscope_opt = NULL; // out

    /* the scopes are the parser's state, not part of what const ctx promises */
    struct scope* scope = (struct scope*)ctx->scopes.tail;
    while (scope)
    {
        struct map_entry* p_entry = hashmap_find(&scope->variables, lexeme);
        if (p_entry)
        {
            if (ppscope_opt)
                *ppscope_opt = scope;
            return p_entry;
        }
        scope = scope->previous;
    }
    return NULL;
}

struct enum_specifier* find_enum_specifier(struct parser_ctx* ctx, const char* lexeme)
{
    struct enum_specifier* best = NULL;
    struct scope* scope = ctx->scopes.tail;
    while (scope)
    {
        struct map_entry* p_entry = hashmap_find(&scope->tags, lexeme);
        if (p_entry &&
            p_entry->type == TAG_TYPE_ENUM_SPECIFIER)
        {
            assert(p_entry->data.p_enum_specifier != NULL);

            best = p_entry->data.p_enum_specifier;
            if (best->enumerator_list.head != NULL) //lint 33 assert line 1748
                return best; // OK bem completo
            else
            {
                /* not complete, keep searching up the scope chain */
            }
        }
        scope = scope->previous;
    }
    return best; /* return even if not complete */
}

struct struct_or_union_specifier* find_struct_or_union_specifier(const struct parser_ctx* ctx, const char* lexeme)
{
    struct struct_or_union_specifier* p = NULL;
    /* the scopes are the parser's state, not part of what const ctx promises */
    struct scope* scope = (struct scope*)ctx->scopes.tail;
    while (scope)
    {
        struct map_entry* p_entry = hashmap_find(&scope->tags, lexeme);
        if (p_entry &&
            p_entry->type == TAG_TYPE_STRUCT_OR_UNION_SPECIFIER)
        {
            assert(p_entry->data.p_struct_or_union_specifier != NULL);
            p = p_entry->data.p_struct_or_union_specifier;
            break;
        }
        scope = scope->previous;
    }
    return p;
}

struct declarator* find_declarator(const struct parser_ctx* ctx, const char* lexeme, struct scope** _Opt ppscope_opt)
{
    struct map_entry* p_entry = find_variables(ctx, lexeme, ppscope_opt);

    if (p_entry)
    {
        if (p_entry->type == TAG_TYPE_INIT_DECLARATOR)
        {
            assert(p_entry->data.p_init_declarator != NULL);
            struct init_declarator* p_init_declarator = p_entry->data.p_init_declarator;
            return p_init_declarator->p_declarator; //lint 33 assert line 1790
        }
        else if (p_entry->type == TAG_TYPE_DECLARATOR)
        {
            return p_entry->data.p_declarator;
        }
    }

    return NULL;
}

struct enumerator* find_enumerator(const struct parser_ctx* ctx, const char* lexeme, struct scope** _Opt ppscope_opt)
{
    struct map_entry* p_entry = find_variables(ctx, lexeme, ppscope_opt);

    if (p_entry && p_entry->type == TAG_TYPE_ENUMERATOR)
        return p_entry->data.p_enumerator;

    return NULL;
}

bool first_of_typedef_name(const struct parser_ctx* ctx, struct token* p_token)
{

    if (p_token->type != TK_IDENTIFIER)
    {
        /* no need to check */
        return false;
    }
    if (p_token->flags & TK_FLAG_IDENTIFIER_IS_TYPEDEF)
    {
        /* already verified as a typedef */
        return true;
    }
    if (p_token->flags & TK_FLAG_IDENTIFIER_IS_NOT_TYPEDEF)
    {
        /* already verified as NOT a typedef */
        return false;
    }

    struct declarator* p_declarator = find_declarator(ctx, p_token->lexeme, NULL);

    if (p_declarator &&
        p_declarator->declaration_specifiers &&
        (p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF))
    {
        p_declarator->num_uses++;
        p_token->flags |= TK_FLAG_IDENTIFIER_IS_TYPEDEF;
        return true;
    }
    else
    {
        p_token->flags |= TK_FLAG_IDENTIFIER_IS_NOT_TYPEDEF;
    }
    return false;
}

bool first_of_type_specifier(const struct parser_ctx* ctx);
bool first_of_type_specifier_token(const struct parser_ctx* ctx, struct token* token);

bool first_of_type_name_ahead(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (ctx->current->type != '(')
        return false;

    struct token* token_ahead = parser_look_ahead(ctx);

    if (token_ahead == NULL)
        return false;

    return first_of_type_specifier_token(ctx, token_ahead) ||
        first_of_type_qualifier_token(token_ahead);
}

bool first_of_type_name_token(const struct parser_ctx* ctx, struct token* p_token)
{
    return first_of_type_specifier_token(ctx, p_token) || first_of_type_qualifier_token(p_token);
}

bool first_of_type_name(const struct parser_ctx* ctx)
{
    return first_of_type_specifier(ctx) || first_of_type_qualifier(ctx);
}

bool first_of_type_specifier_token(const struct parser_ctx* ctx, struct token* p_token)
{
    return p_token->type == TK_KEYWORD_VOID ||
        p_token->type == TK_KEYWORD_CHAR ||
        p_token->type == TK_KEYWORD_SHORT ||
        p_token->type == TK_KEYWORD_INT ||
        p_token->type == TK_KEYWORD_LONG ||
        p_token->type == TK_KEYWORD_FLOAT ||
        p_token->type == TK_KEYWORD_DOUBLE ||
        p_token->type == TK_KEYWORD_SIGNED ||
        p_token->type == TK_KEYWORD_UNSIGNED ||
        p_token->type == TK_KEYWORD__BITINT ||
        p_token->type == TK_KEYWORD__BOOL ||
        p_token->type == TK_KEYWORD__COMPLEX ||
        p_token->type == TK_KEYWORD__DECIMAL32 ||
        p_token->type == TK_KEYWORD__DECIMAL64 ||
        p_token->type == TK_KEYWORD__DECIMAL128 ||
        p_token->type == TK_KEYWORD_TYPEOF || // C23
        p_token->type == TK_KEYWORD_TYPEOF_UNQUAL || // C23

        p_token->type == TK_KEYWORD_GCC__BUILTIN_VA_LIST ||

        p_token->type == TK_KEYWORD_MSVC__INT8 ||
        p_token->type == TK_KEYWORD_MSVC__INT16 ||
        p_token->type == TK_KEYWORD_MSVC__INT32 ||
        p_token->type == TK_KEYWORD_MSVC__INT64 ||
        p_token->type == TK_KEYWORD_GCC__INT128 ||

        first_of_atomic_type_specifier(ctx) ||
        first_of_struct_or_union_token(p_token) ||
        first_of_enum_specifier_token(p_token) ||
        first_of_typedef_name(ctx, p_token);
}

bool first_of_type_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;
    return first_of_type_specifier_token(ctx, ctx->current);
}

bool first_of_type_specifier_qualifier(const struct parser_ctx* ctx)
{
    return first_of_type_specifier(ctx) ||
        first_of_type_qualifier(ctx) ||
        first_of_alignment_specifier(ctx);
}

bool first_of_compound_statement(const struct parser_ctx* ctx)
{
    return ctx->current != NULL && ctx->current->type == '{';
}

bool first_of_jump_statement(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_GOTO ||
        ctx->current->type == TK_KEYWORD_CONTINUE ||
        ctx->current->type == TK_KEYWORD_BREAK ||
        ctx->current->type == TK_KEYWORD_RETURN ||
        ctx->current->type == TK_KEYWORD_CAKE_THROW /* extension */;
}

bool first_of_selection_statement(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_IF ||
        ctx->current->type == TK_KEYWORD_SWITCH;
}

bool first_of_iteration_statement(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_WHILE ||
        ctx->current->type == TK_KEYWORD_DO ||
        ctx->current->type == TK_KEYWORD_FOR;
}

bool first_of_label(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (ctx->current->type == TK_IDENTIFIER)
    {
        struct token* next = parser_look_ahead(ctx);
        return next && next->type == ':';
    }
    else if (ctx->current->type == TK_KEYWORD_CASE)
    {
        return true;
    }
    else if (ctx->current->type == TK_KEYWORD_DEFAULT)
    {
        return true;
    }

    return false;
}

bool first_of_declaration_specifier(const struct parser_ctx* ctx)
{
    /*
    * declaration-specifier:
    * storage-class-specifier
    * type-specifier-qualifier
    * function-specifier
    */
    return first_of_storage_class_specifier(ctx) ||
        first_of_function_specifier(ctx) ||
        first_of_type_specifier_qualifier(ctx);
}

bool first_of_pragma_declaration(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_PRAGMA;
}

bool first_of_static_assertion_declaration(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;
    /*
    * https://open-std.org/jtc1/sc22/wg14/www/docs/n3715.pdf
    * I am doing this to avoid complicate the parser.
    * It is hard to decide if it is a declaration or expression all static_assert is ambuigous
    */
    if (!first_of_static_assertion(ctx))
        return false;

    const struct token* p = ctx->current;
    p = p->next; // skip 'static_assert'
    while (p && !token_is_final(p)) p = p->next;

    // skip '('
    if (p)
    {
        if (p->type != '(') return false;
        p = p->next;
    }

    while (p && !token_is_final(p)) p = p->next;

    // scan expression using balanced parens to find end
    int depth = 1; // we already consumed the opening '('

    while (p && depth > 0)
    {
        while (p && !token_is_final(p)) p = p->next;

        if (p == NULL)
            break;

        if (p->type == '(') depth++;
        else if (p->type == ')')
        {
            depth--;
            if (depth == 0) break; // this is the closing ')'
        }
        else if (p->type == ',' && depth == 1)
        {
            // found the comma separator — optional message follows
            break;
        }
        p = p->next;
    }

    // p is now at ',' or ')' (depth==0)
    if (p && p->type == ',')
    {
        // has optional message: static_assert(expr, "msg")
        p = p->next; // skip ','
        while (p && !token_is_final(p)) p = p->next;

        // p should now point to the string literal
        if (p && p->type == TK_STRING_LITERAL)
        {
        }
        else
        {
        }
        if (p) p = p->next; // skip "message"

        // advance past the string, find closing ')'
        while (p && p->type != ')') p = p->next;
        // p is now at ')'
    }
    // else p->type == ')': no message, single-arg form

    // skip closing ')'
    if (p) p = p->next;
    while (p && !token_is_final(p)) p = p->next;

    if (p == NULL)
        return false;

    // p should now be at ';'
    return p->type == ';';
}

bool first_of_static_assertion(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD__STATIC_ASSERT ||
        ctx->current->type == TK_KEYWORD__COMPILE_ASSERT ||
        ctx->current->type == TK_KEYWORD_RUNTIME_ASSERT ||
        ctx->current->type == TK_KEYWORD_CAKE_STATIC_DEBUG ||
        ctx->current->type == TK_KEYWORD_CAKE_STATIC_DEBUG_EX ||
        ctx->current->type == TK_KEYWORD_STATIC_STATE;
}

bool first_of_attribute_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (ctx->options.platform.dialect_gcc_like_asm_label &&
        ctx->current->type == TK_KEYWORD__ASM)
    {
        return true;
    }

    if (ctx->current->type == TK_KEYWORD_MSVC__DECLSPEC)
        return true;

    if (ctx->current->type == TK_KEYWORD_GCC__ATTRIBUTE)
        return true;

    if (ctx->current->type != '[')
    {
        return false;
    }
    struct token* p_token = parser_look_ahead(ctx);
    return p_token != NULL && p_token->type == '[';
}

bool first_of_labeled_statement(const struct parser_ctx* ctx)
{
    return first_of_label(ctx);
}

bool first_of_designator(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == '[' || ctx->current->type == '.';
}

const struct token* _Notnull previous_parser_token_const(const struct token* token)
{
    if (token->prev == NULL)
    {
        return token;
    }

    const struct token* prev = token->prev;
    while (prev && !(prev->flags & TK_FLAG_FINAL))
    {
        prev = prev->prev;
    }

    return prev;
}

struct token* _Notnull previous_parser_token(const struct token* token)
{
    return (struct token*)previous_parser_token_const(token);
}


enum token_type is_keyword(const char* text, const struct platform* target)
{
    switch (text[0])
    {
    case 'a':
        if (strcmp("alignof", text) == 0)
            return TK_KEYWORD__ALIGNOF;
        if (strcmp("auto", text) == 0)
            return TK_KEYWORD_AUTO;
        if (strcmp("alignas", text) == 0)
            return TK_KEYWORD__ALIGNAS; /* C23 alternate spelling for _Alignas */
        if (strcmp("alignof", text) == 0)
            return TK_KEYWORD__ALIGNAS; /* C23 alternate spelling for _Alignof */
        if (strcmp("asm", text) == 0)
            return TK_KEYWORD__ASM;
        if (strcmp("assert_state", text) == 0)
            return TK_KEYWORD_STATIC_STATE;
        break;

    case 'b':
        if (strcmp("break", text) == 0)
            return TK_KEYWORD_BREAK;
        if (strcmp("bool", text) == 0)
            return TK_KEYWORD__BOOL; /* C23 alternate spelling for _Bool */
        break;

    case 'c':
        if (strcmp("case", text) == 0)
            return TK_KEYWORD_CASE;
        if (strcmp("char", text) == 0)
            return TK_KEYWORD_CHAR;
        if (strcmp("const", text) == 0)
            return TK_KEYWORD_CONST;
        if (strcmp("constexpr", text) == 0)
            return TK_KEYWORD_CONSTEXPR;
        if (strcmp("continue", text) == 0)
            return TK_KEYWORD_CONTINUE;
        if (strcmp("catch", text) == 0)
            return TK_KEYWORD_CAKE_CATCH;
        if (strcmp("compile_assert", text) == 0)
            return TK_KEYWORD__COMPILE_ASSERT;
        break;

    case 'd':
        if (strcmp("default", text) == 0)
            return TK_KEYWORD_DEFAULT;
        if (strcmp("do", text) == 0)
            return TK_KEYWORD_DO;
        if (strcmp("defer", text) == 0)
            return TK_KEYWORD_DEFER;
        if (strcmp("double", text) == 0)
            return TK_KEYWORD_DOUBLE;
        break;

    case 'e':
        if (strcmp("else", text) == 0)
            return TK_KEYWORD_ELSE;
        if (strcmp("enum", text) == 0)
            return TK_KEYWORD_ENUM;
        if (strcmp("extern", text) == 0)
            return TK_KEYWORD_EXTERN;
        break;

    case 'f':
        if (strcmp("float", text) == 0)
            return TK_KEYWORD_FLOAT;
        if (strcmp("for", text) == 0)
            return TK_KEYWORD_FOR;
        if (strcmp("false", text) == 0)
            return TK_KEYWORD_FALSE;
        break;

    case 'g':
        if (strcmp("goto", text) == 0)
            return TK_KEYWORD_GOTO;
        break;

    case 'i':
        if (strcmp("if", text) == 0)
            return TK_KEYWORD_IF;
        if (strcmp("inline", text) == 0)
            return TK_KEYWORD_INLINE;
        if (strcmp("int", text) == 0)
            return TK_KEYWORD_INT;
        break;

    case 'n':
        if (strcmp("nullptr", text) == 0)
            return TK_KEYWORD_NULLPTR;
        break;

    case 'o':
        if (strcmp("offsetof", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_OFFSETOF;
        break;

    case 'l':
        if (strcmp("long", text) == 0)
            return TK_KEYWORD_LONG;
        break;

    case 'r':
        if (strcmp("register", text) == 0)
            return TK_KEYWORD_REGISTER;
        if (strcmp("restrict", text) == 0)
            return TK_KEYWORD_RESTRICT;
        if (strcmp("return", text) == 0)
            return TK_KEYWORD_RETURN;
        if (strcmp("runtime_assert", text) == 0)
            return TK_KEYWORD_RUNTIME_ASSERT;
        break;

    case 's':
        if (strcmp("short", text) == 0)
            return TK_KEYWORD_SHORT;
        if (strcmp("signed", text) == 0)
            return TK_KEYWORD_SIGNED;
        if (strcmp("sizeof", text) == 0)
            return TK_KEYWORD_SIZEOF;
        if (strcmp("static", text) == 0)
            return TK_KEYWORD_STATIC;
        if (strcmp("struct", text) == 0)
            return TK_KEYWORD_STRUCT;
        if (strcmp("switch", text) == 0)
            return TK_KEYWORD_SWITCH;
        if (strcmp("static_assert", text) == 0)
            return TK_KEYWORD__STATIC_ASSERT; /* C23 alternate spelling for _Static_assert */
        if (strcmp("static_debug", text) == 0)
            return TK_KEYWORD_CAKE_STATIC_DEBUG;
        if (strcmp("static_debug_ex", text) == 0)
            return TK_KEYWORD_CAKE_STATIC_DEBUG_EX;
        break;

    case 't':
        if (strcmp("typedef", text) == 0)
            return TK_KEYWORD_TYPEDEF;
        if (strcmp("typeof", text) == 0)
            return TK_KEYWORD_TYPEOF; /* C23 */
        if (strcmp("typeof_unqual", text) == 0)
            return TK_KEYWORD_TYPEOF_UNQUAL; /* C23 */
        if (strcmp("true", text) == 0)
            return TK_KEYWORD_TRUE; /* C23 */
        if (strcmp("thread_local", text) == 0)
            return TK_KEYWORD__THREAD_LOCAL; /* C23 alternate spelling for _Thread_local */
        if (strcmp("try", text) == 0)
            return TK_KEYWORD_CAKE_TRY;
        if (strcmp("throw", text) == 0)
            return TK_KEYWORD_CAKE_THROW;
        break;

    case 'u':
        if (strcmp("union", text) == 0)
            return TK_KEYWORD_UNION;
        if (strcmp("unsigned", text) == 0)
            return TK_KEYWORD_UNSIGNED;
        break;

    case 'v':
        if (strcmp("void", text) == 0)
            return TK_KEYWORD_VOID;
        if (strcmp("volatile", text) == 0)
            return TK_KEYWORD_VOLATILE;
        break;

    case 'w':
        if (strcmp("while", text) == 0)
            return TK_KEYWORD_WHILE;
        break;
    case '_':

        /* ownership */
        if (strcmp("_Out", text) == 0)
            return TK_KEYWORD_CAKE_OUT; /* extension */
        if (strcmp("_Owner", text) == 0)
            return TK_KEYWORD_CAKE_OWNER; /* extension */
        if (strcmp("_Dtor", text) == 0)
            return TK_KEYWORD_CAKE_DTOR; /* extension */

        if (strcmp("_Uninitialized", text) == 0)
            return TK_KEYWORD_CAKE_UNINITIALIZED; /* extension: return/pointee uninitialized */

        if (strcmp("_Clear", text) == 0)
            return TK_KEYWORD_CAKE_CLEAR; /* extension: param zeroes pointee / return pointee all-zero */

        if (strcmp("_Opt", text) == 0)
            return TK_KEYWORD_CAKE_OPT; /* extension */

        if (strcmp("_Notnull", text) == 0)
            return TK_KEYWORD_CAKE_NONNULL; /* extension: return never null */

        if (strcmp("_Defer", text) == 0)
            return TK_KEYWORD_DEFER;

        if (strcmp("_View", text) == 0)
            return TK_KEYWORD_CAKE_VIEW; /* extension */

        if (strcmp("_Countof", text) == 0)
            return TK_KEYWORD__COUNTOF; /* C2Y */

        if (strcmp("_Assert", text) == 0)
            return TK_KEYWORD_RUNTIME_ASSERT; /* extension, runtime_assert is an alias */

        /* TRAITS EXTENSION */
        if (strcmp("_is_lvalue", text) == 0)
            return TK_KEYWORD_IS_LVALUE;
        if (strcmp("_is_const", text) == 0)
            return TK_KEYWORD_IS_CONST;
        if (strcmp("_is_owner", text) == 0)
            return TK_KEYWORD_IS_OWNER;
        if (strcmp("_is_pointer", text) == 0)
            return TK_KEYWORD_IS_POINTER;
        if (strcmp("_is_array", text) == 0)
            return TK_KEYWORD_IS_ARRAY;
        if (strcmp("_is_function", text) == 0)
            return TK_KEYWORD_IS_FUNCTION;
        if (strcmp("_is_arithmetic", text) == 0)
            return TK_KEYWORD_IS_ARITHMETIC;
        if (strcmp("_is_floating_point", text) == 0)
            return TK_KEYWORD_IS_FLOATING_POINT;
        if (strcmp("_is_integral", text) == 0)
            return TK_KEYWORD_IS_INTEGRAL;
        if (strcmp("_is_scalar", text) == 0)
            return TK_KEYWORD_IS_SCALAR;
        /* TRAITS EXTENSION */

        if (strcmp("_Alignof", text) == 0)
            return TK_KEYWORD__ALIGNOF;
        if (strcmp("_Alignas", text) == 0)
            return TK_KEYWORD__ALIGNAS;
        if (strcmp("_Atomic", text) == 0)
            return TK_KEYWORD__ATOMIC;

        if (strcmp("__builtin_va_list", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_VA_LIST;

        if (strcmp("__attribute__", text) == 0)
            return TK_KEYWORD_GCC__ATTRIBUTE;

        if (strcmp("__builtin_offsetof", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_OFFSETOF;

        if (strcmp("__builtin_va_end", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_VA_END;

        if (strcmp("__builtin_va_arg", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_VA_ARG;

        if (strcmp("__builtin_c23_va_start", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_C23_VA_START;

        if (strcmp("__builtin_va_start", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_C23_VA_START;

        if (strcmp("__builtin_va_copy", text) == 0)
            return TK_KEYWORD_GCC__BUILTIN_VA_COPY;

        if (strstr(text, "__volatile__") != NULL || strcmp("__volatile", text) == 0) // GCC
            return TK_KEYWORD_VOLATILE;

        if (strcmp("_Bool", text) == 0)
            return TK_KEYWORD__BOOL;
        if (strcmp("_Complex", text) == 0)
            return TK_KEYWORD__COMPLEX;
        if (strcmp("_Decimal32", text) == 0)
            return TK_KEYWORD__DECIMAL32;
        if (strcmp("_Decimal64", text) == 0)
            return TK_KEYWORD__DECIMAL64;
        if (strcmp("_Decimal128", text) == 0)
            return TK_KEYWORD__DECIMAL128;
        if (strcmp("_Generic", text) == 0)
            return TK_KEYWORD__GENERIC;

        if (strcmp("_Imaginary", text) == 0)
            return TK_KEYWORD__IMAGINARY;

        if (strcmp("_Noreturn", text) == 0)
            return TK_KEYWORD__NORETURN; /* _Noreturn is deprecated in C23 */

        if (strcmp("_Static_assert", text) == 0)
            return TK_KEYWORD__STATIC_ASSERT;

        if (strcmp("_Thread_local", text) == 0)
            return TK_KEYWORD__THREAD_LOCAL;

        /*
          __int128, the 128-bit integer of gcc and clang. Like gcc, it is an
          error on targets without 128-bit integers (__SIZEOF_INT128__ tells).
        */
        if (strcmp("__int128", text) == 0)
            return TK_KEYWORD_GCC__INT128;

        if (strcmp("_BitInt", text) == 0)
            return TK_KEYWORD__BITINT; /* C23 */

        if (strcmp("__typeof__", text) == 0)
            return TK_KEYWORD_TYPEOF; /* C23 */

        if (strcmp("__asm__", text) == 0 || strcmp("_asm", text) == 0 || strcmp("__asm", text) == 0)
            return TK_KEYWORD__ASM;

        if (strcmp("__restrict", text) == 0 || strcmp("__restrict__", text) == 0)
            return TK_KEYWORD_RESTRICT;

        if (strcmp("__inline", text) == 0 || strcmp("__inline__", text) == 0)
            return TK_KEYWORD_INLINE;

        if (strcmp("__signed", text) == 0 || strcmp("__signed__", text) == 0)
            return TK_KEYWORD_SIGNED;

        if (strcmp("__alignof__", text) == 0)
            return TK_KEYWORD__ALIGNOF;

        if (target->dialect_msvc_like_keywords)
        {
            if (strcmp("__ptr32", text) == 0)
                return TK_KEYWORD_MSVC__PTR32;

            if (strcmp("__ptr64", text) == 0)
                return TK_KEYWORD_MSVC__PTR64;

            if (strcmp("__unaligned", text) == 0)
                return TK_KEYWORD_MSVC__UNALIGNED;

            if (strcmp("__try", text) == 0)
                return TK_KEYWORD_MSVC__TRY;

            if (strcmp("__except", text) == 0)
                return TK_KEYWORD_MSVC__EXCEPT;

            if (strcmp("__finally", text) == 0)
                return TK_KEYWORD_MSVC__FINALLY;

            if (strcmp("__leave", text) == 0)
                return TK_KEYWORD_MSVC__LEAVE;

            // begin microsoft
            if (strcmp("__int8", text) == 0)
                return TK_KEYWORD_MSVC__INT8;

            if (strcmp("__int16", text) == 0)
                return TK_KEYWORD_MSVC__INT16;

            if (strcmp("__int32", text) == 0)
                return TK_KEYWORD_MSVC__INT32;

            if (strcmp("__int64", text) == 0)
                return TK_KEYWORD_MSVC__INT64;

            if (strcmp("__forceinline", text) == 0)
                return TK_KEYWORD_INLINE;

            if (strcmp("__stdcall", text) == 0 || strcmp("_stdcall", text) == 0)
                return TK_KEYWORD_MSVC__STDCALL;

            if (strcmp("__cdecl", text) == 0)
                return TK_KEYWORD_MSVC__CDECL;

            if (strcmp("__fastcall", text) == 0)
                return TK_KEYWORD_MSVC__FASTCALL;

            if (strcmp("__alignof", text) == 0)
                return TK_KEYWORD__ALIGNOF;

            if (strcmp("__declspec", text) == 0)
                return TK_KEYWORD_MSVC__DECLSPEC;
        }
        break;
    default:
        break;
    }

    return TK_NONE;
}

static void token_promote(const struct parser_ctx* ctx, struct token* token)
{
    if (token->type == TK_IDENTIFIER_RECURSIVE_MACRO)
    {
        // talvez desse para remover antesisso..
        // assim que sai do tetris
        // virou passado
        token->type = TK_IDENTIFIER; /* nao precisamos mais disso */
    }

    if (token->type == TK_IDENTIFIER)
    {
        enum token_type t = is_keyword(token->lexeme, &ctx->options.platform);
        if (t != TK_NONE)
            token->type = t;
    }
    else if (token->type == TK_PPNUMBER)
    {
        char errormsg[100] = { 0 };
        char suffix[4] = { 0 };
        token->type = parse_number(token->lexeme, suffix, errormsg);
        if (token->type == TK_NONE)
        {
            diagnostic(C_INVALID_TOKEN, ctx, token, NULL, errormsg);
        }
    }
}

struct token* parser_look_ahead(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return NULL;

    /* look-ahead promotes tokens of the stream; ctx is const for the parser position only */
    struct token* p = (struct token*)ctx->current->next;
    while (p && !(p->flags & TK_FLAG_FINAL))
    {
        p = p->next;
    }

    if (p)
    {
        token_promote(ctx, p);
    }

    return p;
}

static const struct token* pragma_declaration_match_const(const struct token* p_current)
{
    const struct token* p_token = p_current->next;
    while (p_token && p_token->type == TK_BLANKS)
    {
        p_token = p_token->next;
    }
    return p_token;
}

static struct token* pragma_declaration_match(const struct token* p_current)
{
    return (struct token*)pragma_declaration_match_const(p_current);
}

/*
  diagnostic() without a parser context: for findings that have a position
  but no token behind them, such as the cross-file unused-function report.
  Same severity rules, same header text (ss_print_diagnostic_header), same
  note indentation and the same report counters as diagnostic(), minus the
  source line quote, the queue and the SARIF entry. Prints immediately.
*/
bool pos_diagnostic(enum diagnostic_id w,
    const struct options* options,
    struct report* report,
    const char* file,
    int line,
    int col,
    const char* fmt, ...)
{
    bool printed = false;

    if (options_diagnostic_is_muted(options, w))
        return false;

    const bool color_enabled = !options->color_disabled;
    const bool is_error = options_diagnostic_is_error(options, w);
    const bool is_warning = options_diagnostic_is_warning(options, w);
    const bool is_note = options_diagnostic_is_note(options, w);

    if (is_error || is_warning || is_note)
    {
        /* format the user message */
        char buffer[200] = { 0 };
        va_list args = { 0 };
        va_start(args, fmt);
        vsnprintf(buffer, sizeof(buffer), fmt, args);
        va_end(args);

        struct osstream ss = { 0 };
        ss_print_diagnostic_header(&ss, file, line, col,
            options->diagnostic_ouput_format, color_enabled, options_is_report_mode(options),
            w, is_error, is_warning, is_note, buffer);

        if (is_note && ss.c_str != NULL)
        {
            /* indented under the diagnostic it belongs to, as diagnostic() does */
            struct osstream indented = { 0 };
            ss_append_indented(&indented, ss.c_str);
            ss_swap(&ss, &indented);
            ss_close(&indented);
        }

        if (ss.c_str != NULL)
        {
            fputs(ss.c_str, stdout);
        }
        ss_close(&ss);

        if (is_error)
        {
            report->error_count++;
            report->has_errors = true;
        }
        else if (is_warning)
        {
            report->warnings_count++;
        }
        else
        {
            report->info_count++;
        }

        printed = true;
    }

    return printed;
}

void check_dianostic_suppression_phase(struct parser_ctx* ctx, const struct token* p_token, int phase)
{
    if (p_token->type == TK_LINE_COMMENT || p_token->type == TK_COMMENT)
    {
        int ids[32] = { 0 };
        int count = parse_diagnostic_suppression(p_token->lexeme, ids, sizeof ids / sizeof ids[0]);

        for (int i = 0; i < count; i++)
        {
            if (get_diagnostic_phase(ids[i]) == phase)
            {
                if (!diagnostic_queue_remove(&ctx->diagnostic_queue, (enum diagnostic_id)ids[i]) &&
                    diagnostic_can_happen(&ctx->options, (enum diagnostic_id)ids[i]))
                {
                    ids[i] = -ids[i];
                }
            }
        }

        for (int i = 0; i < count; i++)
        {
            if (ids[i] < 0)
            {
                diagnostic(W_WARNING_DID_NOT_HAPPEN,
                    ctx,
                    p_token,
                    NULL,
                    "lint %d expects warning %d on this line, but it is not reported here",
                    -ids[i], -ids[i]);
            }
        }
    }
}

void check_compiler_dianostic_suppression(struct parser_ctx* ctx, const struct token* p_token)
{
    check_dianostic_suppression_phase(ctx, p_token, 0);
}

static void check_dianostic_suppression_after(struct parser_ctx* ctx, const struct token* p_token)
{
    check_dianostic_suppression_phase(ctx, p_token, 1);
}

static void parser_skip_blanks(struct parser_ctx* ctx, struct token** _Opt pp_token_lint)
{
    while (ctx->current && !(ctx->current->flags & TK_FLAG_FINAL))
    {
        /*
            Comments are never ctx->current for the rest of the parser - this
            skip loop is the only place that ever sees one - so this is the
            only place that can fix a comment sitting alone on its own line
            to ctx->format_indent_level, the same way check_indentation_style()
            fixes a real statement's line.

            TK_FLAG_ACTIVE (not just level==0): an inactive #if/#ifdef branch
            is never actually parsed - nothing in it reaches ctx->current, so
            none of the token-mutating fixers ever run there - but its
            comments and blanks still get walked by *this* loop on the way to
            the next real token, same file, same level 0. Skipping them here
            is what keeps an inactive branch printed exactly as written
            (see the lint-suppression check right below, which already gates
            on this same flag for the same reason).
        */
        if (ctx->current->level == 0 &&
            (ctx->current->flags & TK_FLAG_ACTIVE) &&
            (ctx->current->type == TK_LINE_COMMENT || ctx->current->type == TK_COMMENT))
        {
            check_indentation_style(ctx, ctx->current);
        }

        if (!ctx->options.ignore_lint &&
            (ctx->current->flags & TK_FLAG_ACTIVE) &&
            (ctx->current->type == TK_LINE_COMMENT || ctx->current->type == TK_COMMENT))
        {
            /*
                Accept "//lint N", "// lint N" and block-comment "lint N" forms -- matches
                the prefix skipping done in parse_diagnostic_suppression.
            */
            const char* p_lint = ctx->current->lexeme;
            if (p_lint[0] == '/' && (p_lint[1] == '/' || p_lint[1] == '*'))
                p_lint += 2;
            while (*p_lint == ' ' || *p_lint == '\t')
                p_lint++;

            bool lint =
                strncmp(p_lint, "lint", 4) == 0 &&
                (p_lint[4] == ' ' || p_lint[4] == '\t');
            if (lint)
            {
                if (pp_token_lint)
                {

                    /* it will not be executated right now, we will keep to execute later */
                    *pp_token_lint = ctx->current;
                    if (ctx->current)
                        ctx->current = ctx->current->next;
                    continue;
                }
                else
                {
                    /* execute now */
                    check_dianostic_suppression_phase(ctx, ctx->current, 0);
                }
            }
        }

        if (ctx->current)
            ctx->current = ctx->current->next;
    }

    if (ctx->current)
    {
        token_promote(ctx, ctx->current); // transform to parser token
    }
}

void parser_match(struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return;
    ctx->current = ctx->current->next;
    parser_skip_blanks(ctx, NULL);
}

/* -find-definition: true when p_token covers the cursor line:col */
bool find_definition_is_cursor(const struct parser_ctx* ctx, const struct token* p_token)
{
    return token_is_find_definition_cursor(p_token, &ctx->options);
}

/* -find-definition: reports what was found (W_FIND_DEFINITION, the only diagnostic of this mode) */
void find_definition_report(const struct parser_ctx* ctx)
{
    if (ctx->p_find_definition == NULL)
        return;

    /* -find-definition: only the definition is shown (see find_definition_run) */
    if (ctx->find_definition_is_declaration && ctx->options.find_definition_hide_declaration)
        return;

    diagnostic(W_FIND_DEFINITION, ctx, ctx->p_find_definition, NULL, "%s of '%s'",
        ctx->find_definition_is_declaration ? "declaration" : "definition",
        ctx->p_find_definition->lexeme);
}

void find_definition_set(struct parser_ctx* ctx, const struct token* _Opt p_definition)
{
    if (ctx->p_find_definition == NULL)
        ctx->p_find_definition = p_definition;
}

/* -find-definition: the identifier under the cursor refers to p_declarator */
void find_definition_set_declarator(struct parser_ctx* ctx, const struct declarator* p_declarator)
{
    if (ctx->p_find_definition != NULL)
        return;

    const enum storage_class_specifier_flags flags = p_declarator->object.type.storage_class_specifier_flags;

    if (options_find_wants_declaration(&ctx->options))
    {
        /* -find-declaration, -rename: the declaration is the identity of the symbol, not the definition */
        ctx->find_definition_is_declaration = true;
        ctx->find_definition_is_local = (flags & (STORAGE_SPECIFIER_BLOCK_SCOPE | STORAGE_SPECIFIER_PARAMETER)) != 0 &&
            !(flags & STORAGE_SPECIFIER_EXTERN);
    }
    else if (type_is_function(&p_declarator->object.type))
    {
        const struct declarator* p_function_definition = declarator_get_function_definition_const(p_declarator);
        if (p_function_definition)
        {
            ctx->p_find_definition = p_function_definition->name_opt;
            return;
        }
        ctx->find_definition_is_declaration = true;
    }
    else if (flags & STORAGE_SPECIFIER_EXTERN)
    {
        ctx->find_definition_is_declaration = true;
    }

    ctx->find_definition_is_static = (flags & STORAGE_SPECIFIER_STATIC) != 0;
    ctx->p_find_definition = p_declarator->name_opt;
}

void ctx_print(const struct parser_ctx* ctx, const char* fmt, ...)
{
    (void)ctx;
    va_list args = { 0 };
    va_start(args, fmt);
    vprintf(fmt, args);
    va_end(args);
}

bool complete_is_cursor(const struct parser_ctx* ctx, const struct token* _Opt p_token)
{
    if (ctx->options.request != REQUEST_COMPLETE || p_token == NULL ||
        (p_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        !token_is_in_find_definition_file(p_token, &ctx->options))
    {
        return false;
    }

    /* the caret is at the end of the prefix being typed, so the token ending at it counts */
    return p_token->line > ctx->options.find_definition_line ||
        (p_token->line == ctx->options.find_definition_line &&
         p_token->col + (int)strlen(p_token->lexeme) >= ctx->options.find_definition_col);
}

/* -complete: one line of the answer - name<TAB>kind<TAB>type */
static void complete_print_declarator(const struct parser_ctx* ctx, const char* name, const char* kind, const struct type* p_type)
{
    struct osstream ss = { 0 };
    print_type_no_names(&ss, p_type, &ctx->options.platform);
    ctx_print(ctx, "%s\t%s\t%s\n", name, kind, ss.c_str ? ss.c_str : "");
    ss_close(&ss);
}

void complete_print_scopes(const struct parser_ctx* ctx)
{
    for (const struct scope* p_scope = ctx->scopes.tail; p_scope; p_scope = p_scope->previous)
    {
        if (p_scope->variables.table == NULL)
            continue;

        for (int i = 0; i < p_scope->variables.capacity; i++)
        {
            for (const struct map_entry* p_entry = p_scope->variables.table[i]; p_entry; p_entry = p_entry->next)
            {
                /* hidden by the same name in an inner scope */
                bool hidden = false;
                for (const struct scope* p_inner = ctx->scopes.tail; p_inner != NULL && p_inner != p_scope; p_inner = p_inner->previous)
                {
                    assert(p_inner != NULL);
                    if (hashmap_find_const(&p_inner->variables, p_entry->key))
                    {
                        hidden = true;
                        break;
                    }
                }
                if (hidden)
                    continue;

                if (p_entry->type == TAG_TYPE_ENUMERATOR)
                {
                    ctx_print(ctx, "%s\tenum\t\n", p_entry->key);
                    continue;
                }

                const struct declarator* p_declarator = NULL;
                if (p_entry->type == TAG_TYPE_DECLARATOR)
                    p_declarator = p_entry->data.p_declarator;
                else if (p_entry->type == TAG_TYPE_INIT_DECLARATOR && p_entry->data.p_init_declarator)
                    p_declarator = p_entry->data.p_init_declarator->p_declarator;
                if (p_declarator == NULL)
                    continue;

                const enum storage_class_specifier_flags flags = p_declarator->object.type.storage_class_specifier_flags;
                const char* kind =
                    (flags & STORAGE_SPECIFIER_TYPEDEF) ? "type" :
                    type_is_function(&p_declarator->object.type) ? "func" :
                    (flags & STORAGE_SPECIFIER_PARAMETER) ? "param" :
                    "var";
                complete_print_declarator(ctx, p_entry->key, kind, &p_declarator->object.type);
            }
        }
    }
}

void complete_print_members(const struct parser_ctx* ctx, struct struct_or_union_specifier* p_complete)
{
    for (struct member_declaration* p_member_declaration = p_complete->member_declaration_list.head;
         p_member_declaration;
         p_member_declaration = p_member_declaration->next)
    {
        if (p_member_declaration->member_declarator_list_opt)
        {
            for (struct member_declarator* p_member_declarator = p_member_declaration->member_declarator_list_opt->head;
                 p_member_declarator;
                 p_member_declarator = p_member_declarator->next)
            {
                if (p_member_declarator->declarator && p_member_declarator->declarator->name_opt)
                {
                    complete_print_declarator(ctx, p_member_declarator->declarator->name_opt->lexeme, "member",
                        &p_member_declarator->declarator->object.type);
                }
            }
        }
        else if (p_member_declaration->specifier_qualifier_list &&
                 p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
        {
            /* anonymous struct or union: its members are accessed directly */
            struct struct_or_union_specifier* p_anonymous =
                get_complete_struct_or_union_specifier(p_member_declaration->specifier_qualifier_list->struct_or_union_specifier);
            if (p_anonymous)
                complete_print_members(ctx, p_anonymous);
        }
    }
}

/* -find-definition, searching by name: p defines options.find_definition_name at file scope */
static void find_definition_by_name(struct parser_ctx* ctx, const struct declaration* p)
{
    if (p->declaration_specifiers == NULL || ctx->options.find_definition_name_is_tag)
        return;

    const enum storage_class_specifier_flags flags = p->declaration_specifiers->storage_class_specifier_flags;
    if (flags & STORAGE_SPECIFIER_TYPEDEF)
        return;

    if (((flags & STORAGE_SPECIFIER_STATIC) != 0) != ctx->options.find_definition_name_static)
        return;

    for (const struct init_declarator* it = p->init_declarator_list.head; it; it = it->next)
    {
        const struct token* name = it->p_declarator->name_opt;
        if (name == NULL || strcmp(name->lexeme, ctx->options.find_definition_name) != 0)
            continue;

        const bool is_definition = type_is_function(&it->p_declarator->object.type) ?
            p->function_body != NULL :
            !(flags & STORAGE_SPECIFIER_EXTERN);

        if (is_definition)
        {
            ctx->p_find_definition = name;
            return;
        }
    }
}

/* -find-definition: the parser already went past the cursor */
static bool find_definition_passed_cursor(const struct parser_ctx* ctx)
{
    const struct token* p = ctx->current;
    if (p == NULL || ctx->options.find_definition_line == 0 || !token_is_in_find_definition_file(p, &ctx->options))
        return false;

    return p->line > ctx->options.find_definition_line ||
        (p->line == ctx->options.find_definition_line && p->col > ctx->options.find_definition_col);
}

void unexpected_end_of_file(const struct parser_ctx* ctx)
{
    diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->p_input_list->tail, NULL, "unexpected end of file");
}

NODISCARD
static int parser_match_tk_core(struct parser_ctx* ctx, enum token_type type, struct token** _Opt pp_token_lint)
{
    int error = 0;
    if (ctx->current != NULL)
    {
        if (ctx->current->type != type)
        {
            diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                ctx,
                ctx->current,
                NULL,
                type == TK_IDENTIFIER || type == TK_NEWLINE ? "expected %s, got '%s'" : "expected '%s', got '%s'",
                get_diagnostic_friendly_token_name(type),
                get_diagnostic_token_text(ctx->current)
            );

            error = 1;
        }
        ctx->current = ctx->current->next;
        parser_skip_blanks(ctx, pp_token_lint);
    }
    else
    {
        diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->p_input_list->tail, NULL, "unexpected end of file");
        error = 1;
    }

    return error;
}

NODISCARD
int parser_match_tk(struct parser_ctx* ctx, enum token_type type)
{
    return parser_match_tk_core(ctx, type, NULL);
}

NODISCARD
int parser_match_tk_lint(struct parser_ctx* ctx, enum token_type type, struct token** pp_token_lint)
{
    return parser_match_tk_core(ctx, type, pp_token_lint);
}

void print_declaration_specifiers(struct osstream* ss, const struct declaration_specifiers* p_declaration_specifiers)
{
    bool first = true;
    print_type_qualifier_flags(ss, &first, p_declaration_specifiers->type_qualifier_flags);

    if (p_declaration_specifiers->enum_specifier)
    {

        if (p_declaration_specifiers->enum_specifier->tag_token)
        {
            ss_fprintf(ss, "enum %s", p_declaration_specifiers->enum_specifier->tag_token->lexeme);
        }
        else
        {
            assert(false);
        }
    }
    else if (p_declaration_specifiers->struct_or_union_specifier)
    {
        ss_fprintf(ss, "struct %s", p_declaration_specifiers->struct_or_union_specifier->tag_name);
    }
    else if (p_declaration_specifiers->typedef_declarator)
    {
        if (p_declaration_specifiers->typedef_declarator->name_opt)
            print_item(ss, &first, p_declaration_specifiers->typedef_declarator->name_opt->lexeme);
    }
    else
    {
        print_type_specifier_flags(ss, &first, p_declaration_specifiers->type_specifier_flags, p_declaration_specifiers->bitint_width);
    }
}

bool type_specifier_is_integer(enum type_specifier_flags flags)
{
    if ((flags & TYPE_SPECIFIER_CHAR) ||
        (flags & TYPE_SPECIFIER_SHORT) ||
        (flags & TYPE_SPECIFIER_INT) ||
        (flags & TYPE_SPECIFIER_LONG) ||
        (flags & TYPE_SPECIFIER_INT) ||
        (flags & TYPE_SPECIFIER_BITINT) ||
        (flags & TYPE_SPECIFIER_LONG_LONG) ||
        (flags & TYPE_SPECIFIER_INT128))
    {
        return true;
    }
    return false;
}

int final_specifier(enum type_specifier_flags* flags)
{
    if (((*flags) & TYPE_SPECIFIER_UNSIGNED) ||
        ((*flags) & TYPE_SPECIFIER_SIGNED))
    {
        /* TODO: leave as-is and check at comparison */
        if (!type_specifier_is_integer(*flags))
        {
            // if you didn't specify anything, it becomes integer
            (*flags) |= TYPE_SPECIFIER_INT;
        }
    }

    return 0;
}

int add_specifier(const struct parser_ctx* ctx,
    enum type_specifier_flags* flags,
    enum type_specifier_flags new_flag)
{
    const enum type_specifier_flags old_flags = *flags;
    /*
    * transform the sequence of two longs
    * in
    * TYPE_SPECIFIER_LONG_LONG
    */
    if (new_flag & TYPE_SPECIFIER_LONG) /* adding a long */
    {
        if ((*flags) & TYPE_SPECIFIER_LONG_LONG) /* already had long long */
        {
            diagnostic(C_ERROR_CANNOT_COMBINE_WITH_PREVIOUS_LONG_LONG, ctx, ctx->current, NULL, "cannot combine with previous 'long long' declaration specifier");
            return 1;
        }
        else if ((*flags) & TYPE_SPECIFIER_LONG) /* already had one long */
        {
            (*flags) = (*flags) & ~TYPE_SPECIFIER_LONG;
            (*flags) |= TYPE_SPECIFIER_LONG_LONG;
        }
        else /* no long yet */
        {
            (*flags) = (*flags) & ~TYPE_SPECIFIER_INT;
            (*flags) |= TYPE_SPECIFIER_LONG;
        }
    }
    else
    {
        (*flags) |= new_flag;
    }

    /* following C standard 6.7.2, check valid combinations */
    switch ((unsigned int)*flags)
    {
    case TYPE_SPECIFIER_NONE: // void
    case TYPE_SPECIFIER_VOID: // void
    case TYPE_SPECIFIER_GCC__BUILTIN_VA_LIST:
    case TYPE_SPECIFIER_CHAR: // char
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_CHAR: // signed char
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_CHAR: // unsigned char
    case TYPE_SPECIFIER_SHORT: // short
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_SHORT: // signed short
    case TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_INT: // short int
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_INT: // signed short int
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_SHORT: // unsigned short
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_SHORT | TYPE_SPECIFIER_INT: // unsigned short int
    case TYPE_SPECIFIER_INT: // int
    case TYPE_SPECIFIER_SIGNED: // signed
    case TYPE_SPECIFIER_INT | TYPE_SPECIFIER_SIGNED: // int signed
    case TYPE_SPECIFIER_UNSIGNED: // signed
    case TYPE_SPECIFIER_INT | TYPE_SPECIFIER_UNSIGNED: // int unsigned
    case TYPE_SPECIFIER_LONG: // long
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_LONG: // signed long
    case TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_INT: // long int
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_INT: // signed long int
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG: // unsigned long
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_INT: // unsigned long int
    case TYPE_SPECIFIER_LONG_LONG: // long long
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_LONG_LONG: // signed long long
    case TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT: // long long int
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT: // signed long long
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG: // unsigned long long
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_LONG_LONG | TYPE_SPECIFIER_INT: // unsigned long long int
    case TYPE_SPECIFIER_INT128: // __int128
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_INT128: // signed __int128
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_INT128: // unsigned __int128
    case TYPE_SPECIFIER_BITINT: // _BitInt(N)
    case TYPE_SPECIFIER_SIGNED | TYPE_SPECIFIER_BITINT: // signed _BitInt(N)
    case TYPE_SPECIFIER_UNSIGNED | TYPE_SPECIFIER_BITINT: // unsigned _BitInt(N)
    case TYPE_SPECIFIER_FLOAT: // float
    case TYPE_SPECIFIER_DOUBLE: // double
    case TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_DOUBLE: // long double
    case TYPE_SPECIFIER_DECIMAL32: // _Decimal32
    case TYPE_SPECIFIER_DECIMAL64: // _Decimal64
    case TYPE_SPECIFIER_DECIMAL128: // _Decimal128
    case TYPE_SPECIFIER_BOOL: // bool
    case TYPE_SPECIFIER_COMPLEX | TYPE_SPECIFIER_FLOAT: // complex float
    case TYPE_SPECIFIER_COMPLEX | TYPE_SPECIFIER_DOUBLE: // complex double
    case TYPE_SPECIFIER_LONG | TYPE_SPECIFIER_COMPLEX | TYPE_SPECIFIER_DOUBLE: // complex long double
    case TYPE_SPECIFIER_ATOMIC: // complex long double
    case TYPE_SPECIFIER_STRUCT_OR_UNION: // complex long double
    case TYPE_SPECIFIER_ENUM: // complex long double
    case TYPE_SPECIFIER_TYPEOF: // typeof
    case TYPE_SPECIFIER_TYPEDEF:
        break;
    default:
    {
        struct osstream ss_old = { 0 };
        struct osstream ss_new = { 0 };
        bool first = true;
        print_type_specifier_flags(&ss_old, &first, old_flags, 0);
        first = true;
        print_type_specifier_flags(&ss_new, &first, new_flag, 0);
        const char* new_name =
            ss_new.c_str ? ss_new.c_str :
            new_flag == TYPE_SPECIFIER_STRUCT_OR_UNION ? "struct or union" :
            new_flag == TYPE_SPECIFIER_ENUM ? "enum" :
            new_flag == TYPE_SPECIFIER_TYPEDEF ? "typedef name" : "type specifier";
        const char* old_name =
            ss_old.c_str ? ss_old.c_str :
            (old_flags & TYPE_SPECIFIER_STRUCT_OR_UNION) ? "struct or union" :
            (old_flags & TYPE_SPECIFIER_ENUM) ? "enum" :
            (old_flags & TYPE_SPECIFIER_TYPEDEF) ? "typedef name" : "type specifier";
        if (old_flags & new_flag)
            diagnostic(C_ERROR_TWO_OR_MORE_SPECIFIERS, ctx, ctx->current, NULL, "duplicate type specifier '%s'", new_name);
        else
            diagnostic(C_ERROR_TWO_OR_MORE_SPECIFIERS, ctx, ctx->current, NULL, "'%s' cannot be combined with '%s'", new_name, old_name);
        ss_close(&ss_old);
        ss_close(&ss_new);
    }
    return 1;
    }

    return 0;
}

void declaration_specifiers_delete(_Dtor struct declaration_specifiers* _Owner _Opt p)
{
    if (p)
    {
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);

        struct declaration_specifier* _Owner item = p->head;
        while (item)
        {
            struct declaration_specifier* _Owner next = item->next;
            item->next = NULL;
            declaration_specifier_delete(item);
            item = next;
        }
        free(p);
    }
}

void declaration_specifiers_add(struct declaration_specifiers* list, struct declaration_specifier* _Owner p_item)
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

static void apply_gcc_struct_attributes(struct struct_or_union_specifier* p_struct,
                                        const struct attribute_specifier_sequence* _Opt p_attributes);

struct declaration_specifiers* _Owner declaration_specifiers(struct parser_ctx* ctx,
    enum storage_class_specifier_flags default_storage_flag)
{
    /*
    * declaration-specifiers:
    * declaration-specifier attribute-specifier-sequence_opt
    * declaration-specifier declaration-specifiers
    */

    /*
    * Ao fazer parser do segundo o X ja existe mas ele nao deve ser usado
    * typedef char X;
    * typedef char X;
    */

    if (ctx->current == NULL)
        return NULL;

    struct declaration_specifiers* _Owner p_declaration_specifiers = calloc(1, sizeof(struct declaration_specifiers));

    try
    {
        if (p_declaration_specifiers == NULL)
            throw;

        p_declaration_specifiers->first_token = ctx->current;

        while (first_of_declaration_specifier(ctx))
        {
            if (ctx->current->flags & TK_FLAG_IDENTIFIER_IS_TYPEDEF)
            {
                if (p_declaration_specifiers->type_specifier_flags != TYPE_SPECIFIER_NONE)
                {
                    // typedef tem que aparecer sozinho
                    // exemplo Socket eh nome e nao typdef
                    // typedef int Socket;
                    // struct X {int Socket;};
                    break;
                }
            }

            struct declaration_specifier* _Owner p_declaration_specifier = declaration_specifier(ctx);
            if (p_declaration_specifier == NULL) throw;

            if (p_declaration_specifier->type_specifier_qualifier)
            {
                if (p_declaration_specifier->type_specifier_qualifier->type_specifier)
                {
                    if (add_specifier(ctx,
                        &p_declaration_specifiers->type_specifier_flags,
                        p_declaration_specifier->type_specifier_qualifier->type_specifier->flags) != 0)
                    {
                        /* not a fatal error */
                    }

                    if (p_declaration_specifier->type_specifier_qualifier->type_specifier->flags & TYPE_SPECIFIER_BITINT)
                    {
                        p_declaration_specifiers->bitint_width =
                            p_declaration_specifier->type_specifier_qualifier->type_specifier->bitint_width;
                    }

                    if (p_declaration_specifier->type_specifier_qualifier->type_specifier->struct_or_union_specifier)
                    {
                        p_declaration_specifiers->struct_or_union_specifier = p_declaration_specifier->type_specifier_qualifier->type_specifier->struct_or_union_specifier;
                    }
                    else if (p_declaration_specifier->type_specifier_qualifier->type_specifier->enum_specifier)
                    {
                        p_declaration_specifiers->enum_specifier = p_declaration_specifier->type_specifier_qualifier->type_specifier->enum_specifier;
                    }
                    else if (p_declaration_specifier->type_specifier_qualifier->type_specifier->typeof_specifier)
                    {
                        p_declaration_specifiers->typeof_specifier = p_declaration_specifier->type_specifier_qualifier->type_specifier->typeof_specifier;
                    }
                    else if (p_declaration_specifier->type_specifier_qualifier->type_specifier->atomic_type_specifier)
                    {
                        p_declaration_specifiers->atomic_type_specifier = p_declaration_specifier->type_specifier_qualifier->type_specifier->atomic_type_specifier;
                    }
                    else if (p_declaration_specifier->type_specifier_qualifier->type_specifier->token->type == TK_IDENTIFIER)
                    {
                        p_declaration_specifiers->typedef_declarator =
                            find_declarator(ctx,
                                p_declaration_specifier->type_specifier_qualifier->type_specifier->token->lexeme,
                                NULL);

                        // p_declaration_specifiers->typedef_declarator = p_declaration_specifier->type_specifier_qualifier->pType_specifier->token->lexeme;
                    }
                }
                else if (p_declaration_specifier->type_specifier_qualifier->alignment_specifier)
                {
                    p_declaration_specifiers->alignment_specifier_flags =
                        p_declaration_specifier->type_specifier_qualifier->alignment_specifier->flags;

                }
                else if (p_declaration_specifier->type_specifier_qualifier->type_qualifier)
                {
                    if (p_declaration_specifiers->type_qualifier_flags &
                        p_declaration_specifier->type_specifier_qualifier->type_qualifier->flags)
                    {
                        diagnostic(C_ERROR_DUPLICATE_TYPE_QUALIFIER,
                            ctx,
                            p_declaration_specifier->type_specifier_qualifier->type_qualifier->token,
                            NULL,
                            "duplicate type qualifier '%s'", p_declaration_specifier->type_specifier_qualifier->type_qualifier->token->lexeme);
                    }

                    p_declaration_specifiers->type_qualifier_flags |= p_declaration_specifier->type_specifier_qualifier->type_qualifier->flags;
                }
            }
            else if (p_declaration_specifier->storage_class_specifier)
            {
                const enum storage_class_specifier_flags old_flags =
                    p_declaration_specifiers->storage_class_specifier_flags;

                const enum storage_class_specifier_flags new_flags =
                    p_declaration_specifier->storage_class_specifier->flags;

                /*
                    6.7.1p2: at most one storage-class specifier may be given in the
                    declaration specifiers in a declaration, except that:
                    - thread_local may appear with static or extern,
                    - auto may appear with all the others except typedef,
                    - constexpr may appear with auto, register, or static.
                */
                const enum storage_class_specifier_flags specifier_mask =
                    STORAGE_SPECIFIER_TYPEDEF | STORAGE_SPECIFIER_EXTERN | STORAGE_SPECIFIER_STATIC |
                    STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_AUTO | STORAGE_SPECIFIER_REGISTER |
                    STORAGE_SPECIFIER_CONSTEXPR;

                const enum storage_class_specifier_flags old_specifiers = old_flags & specifier_mask;
                const enum storage_class_specifier_flags new_specifiers = new_flags & specifier_mask;

                if (old_specifiers != STORAGE_SPECIFIER_NONE && old_specifiers != new_specifiers)
                {
                    const enum storage_class_specifier_flags combined = old_specifiers | new_specifiers;
                    bool is_allowed_combo;

                    if (combined & STORAGE_SPECIFIER_AUTO)
                    {
                        /* auto may appear with all the others except typedef */
                        is_allowed_combo = !(combined & STORAGE_SPECIFIER_TYPEDEF);
                        if (is_allowed_combo)
                        {
                            /* the others must still form a valid set */
                            const enum storage_class_specifier_flags rest = combined & ~STORAGE_SPECIFIER_AUTO;
                            is_allowed_combo =
                                (rest & (rest - 1)) == 0 ||
                                rest == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_STATIC) ||
                                rest == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_EXTERN) ||
                                rest == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_CONSTEXPR | STORAGE_SPECIFIER_REGISTER) ||
                                rest == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_CONSTEXPR | STORAGE_SPECIFIER_STATIC);
                        }
                    }
                    else
                    {
                        is_allowed_combo =
                            combined == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_STATIC) ||
                            combined == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_EXTERN) ||
                            combined == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_CONSTEXPR | STORAGE_SPECIFIER_REGISTER) ||
                            combined == (enum storage_class_specifier_flags)(STORAGE_SPECIFIER_CONSTEXPR | STORAGE_SPECIFIER_STATIC);
                    }

                    if (!is_allowed_combo)
                    {
                        diagnostic(C_ERROR_TOO_MANY_STORAGE_CLASS_SPECIFIERS,
                            ctx,
                            p_declaration_specifier->storage_class_specifier->token,
                            NULL,
                            "at most one storage-class specifier is allowed, except that 'thread_local' may appear with 'static' or 'extern', 'auto' with any other except 'typedef', and 'constexpr' with 'auto', 'register' or 'static'");
                    }
                }
                p_declaration_specifiers->storage_class_specifier_flags |= p_declaration_specifier->storage_class_specifier->flags;
            }
            else if (p_declaration_specifier->function_specifier)
            {
                p_declaration_specifiers->function_specifier_flags |= p_declaration_specifier->function_specifier->flags;
                /* _Noreturn means the same as [[noreturn]] */
                if (p_declaration_specifier->function_specifier->flags & FUNCTION_SPECIFIER_NORETURN)
                    p_declaration_specifiers->attributes_flags |= STD_ATTRIBUTE_NORETURN;
            }
            else if (p_declaration_specifier->alignment_specifier)
            {
                p_declaration_specifiers->alignment_specifier_flags |= p_declaration_specifier->alignment_specifier->flags;
            }

            struct struct_or_union_specifier* p_struct_or_union_specifier =
                p_declaration_specifier->type_specifier_qualifier &&
                p_declaration_specifier->type_specifier_qualifier->type_specifier ?
                p_declaration_specifier->type_specifier_qualifier->type_specifier->struct_or_union_specifier : NULL;

            declaration_specifiers_add(p_declaration_specifiers, p_declaration_specifier);

            if (p_declaration_specifiers->p_attribute_specifier_sequence == NULL)
            {
                attribute_specifier_sequence_delete(p_declaration_specifiers->p_attribute_specifier_sequence);
                p_declaration_specifiers->p_attribute_specifier_sequence = NULL; // 
            }

            attribute_specifier_sequence_delete(p_declaration_specifiers->p_attribute_specifier_sequence);
            p_declaration_specifiers->p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);

            /* struct X {...} __attribute__((packed)) */
            if (p_struct_or_union_specifier)
            {
                apply_gcc_struct_attributes(
                    p_struct_or_union_specifier,
                    p_declaration_specifiers->p_attribute_specifier_sequence);
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == TK_IDENTIFIER &&
                p_declaration_specifiers->type_specifier_flags != TYPE_SPECIFIER_NONE)
            {
                // typedef nao pode aparecer com outro especifier
                // entao ja tem tem algo e vier identifier signfica que acabou
                // exemplo
                /*
                * typedef char X;
                * typedef char X;
                */
                break;
            }
        }



        p_declaration_specifiers->last_token = previous_parser_token(ctx->current);
        /* int main() { static int i; } -- i is not automatic */
        final_specifier(&p_declaration_specifiers->type_specifier_flags);

        /* 6.7.2: signed _BitInt needs a sign bit and a value bit */
        if ((p_declaration_specifiers->type_specifier_flags & TYPE_SPECIFIER_BITINT) &&
            !(p_declaration_specifiers->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED) &&
            p_declaration_specifiers->bitint_width == 1)
        {
            diagnostic(C_ERROR_INVALID_BITINT_WIDTH, ctx, p_declaration_specifiers->first_token, NULL, "signed _BitInt must have a width of at least 2");
        }

        p_declaration_specifiers->storage_class_specifier_flags |= default_storage_flag;

        if ((default_storage_flag & STORAGE_SPECIFIER_BLOCK_SCOPE) &&
            (p_declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL) &&
            !(p_declaration_specifiers->storage_class_specifier_flags & (STORAGE_SPECIFIER_STATIC | STORAGE_SPECIFIER_EXTERN)))
        {
            diagnostic(C_ERROR_CANNOT_COMBINE_WITH_PREVIOUS_LONG_LONG,
                ctx,
                p_declaration_specifiers->first_token,
                NULL,
                "thread_local without static or extern in block scope");
        }
    }
    catch
    {
        declaration_specifiers_delete(p_declaration_specifiers);
        p_declaration_specifiers = NULL;
    }
    return p_declaration_specifiers;
}

static void report_misplaced_opt(struct parser_ctx* ctx, struct token* _Opt p_first);

struct declaration* _Owner declaration_core(struct parser_ctx* ctx,
    struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence /* SINK */,
    bool can_be_function_definition,
    bool* is_function_definition,
    enum storage_class_specifier_flags default_storage_class_specifier_flags,
    bool without_semicolon)
{
    /*
     declaration-specifiers init-declarator-list_opt ;
     attribute-specifier-sequence declaration-specifiers init-declarator-list ;
     static_assert-declaration
     attribute-declaration
    */

    struct declaration* _Owner p_declaration = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_declaration = calloc(1, sizeof(struct declaration));
        if (p_declaration == NULL)
        {
            throw;
        }

        p_declaration->p_attribute_specifier_sequence = p_attribute_specifier_sequence;
        p_attribute_specifier_sequence = NULL; /* MOVED */

        p_declaration->first_token = ctx->current;

        if (ctx->current->type == ';')
        {
            p_declaration->last_token = ctx->current;
            parser_match(ctx);
            /* empty declaration */

            return p_declaration;
        }

        if (first_of_static_assertion_declaration(ctx))
        {
            p_declaration->static_assertion = static_assertion(ctx);

            if (p_declaration->static_assertion == NULL)
            {
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_declaration->last_token = ctx->current;

            if (parser_match_tk_lint(ctx, ';', &p_declaration->static_assertion->p_lint_token) != 0)
            {
                throw;
            }

            if (p_declaration->static_assertion->p_lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_declaration->static_assertion->p_lint_token);
            }
        }
        else if (first_of_pragma_declaration(ctx))
        {
            p_declaration->pragma_declaration = pragma_declaration(ctx);
        }
        else
        {

            if (first_of_declaration_specifier(ctx))
            {
                p_declaration->declaration_specifiers = declaration_specifiers(ctx, default_storage_class_specifier_flags);
                if (p_declaration->declaration_specifiers == NULL) throw;

                if (p_declaration->p_attribute_specifier_sequence)
                {
                    p_declaration->declaration_specifiers->attributes_flags |=
                        p_declaration->p_attribute_specifier_sequence->attributes_flags;

                    p_declaration->declaration_specifiers->msvc_declspec_flags =
                        p_declaration->p_attribute_specifier_sequence->msvc_declspec_flags;
                }

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                if (first_of_pragma_declaration(ctx))
                {
                    /* clang header is doing this ... */
                    /*
                       struct X { int i; }
                       #pragma anything
                       ;
                    */
                    assert(p_declaration->pragma_declaration == NULL);
                    pragma_declaration_delete(p_declaration->pragma_declaration);
                    p_declaration->pragma_declaration = pragma_declaration(ctx);
                }

                if (ctx->current->type != ';')
                {
                    p_declaration->init_declarator_list = init_declarator_list(ctx, p_declaration->declaration_specifiers);

                    if (p_declaration->init_declarator_list.head == NULL)
                    {
                        throw;
                    }
                }
                else if (p_declaration->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF)
                {
                    diagnostic(C_ERROR_TYPEDEF_MISSING_TAG_NAME,
                        ctx,
                        p_declaration->declaration_specifiers->first_token ?
                            p_declaration->declaration_specifiers->first_token :
                            ctx->current,
                        NULL,
                        "'typedef': missing tag name");
                }
                else if (p_declaration->declaration_specifiers->struct_or_union_specifier == NULL &&
                         p_declaration->declaration_specifiers->enum_specifier == NULL)
                {
                    diagnostic(C_ERROR_DECLARATION_DOES_NOT_DECLARE_ANYTHING,
                        ctx,
                        p_declaration->declaration_specifiers->first_token ?
                            p_declaration->declaration_specifiers->first_token :
                            ctx->current,
                        NULL,
                        "declaration does not declare anything");
                }

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                p_declaration->last_token = ctx->current;

                report_misplaced_opt(ctx, p_declaration->first_token);

                if (ctx->current->type == '{')
                {
                    if (can_be_function_definition)
                        *is_function_definition = true;

                    if (p_declaration->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF)
                    {
                        diagnostic(C_ERROR_TYPEDEF_CANNOT_BE_USED_FOR_FUNCTION_DEFINITION,
                            ctx,
                            p_declaration->init_declarator_list.head ?
                                p_declaration->init_declarator_list.head->p_declarator->first_token_opt :
                                ctx->current,
                            NULL,
                            "typedef cannot be used for function definition");
                    }
                }
                else
                {
                    check_no_space_before_semicolon_style(ctx, ctx->current);
                    if (!without_semicolon && parser_match_tk_lint(ctx, ';', &p_declaration->lint_token) != 0)
                        throw;
                }
            }
            else if (ctx->current->type == '{' &&
                !(default_storage_class_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE))
            {
                diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                    ctx,
                    ctx->current,
                    NULL,
                    "found '{' at file scope (missing function header?)");
                throw;
            }
            else
            {
                if (ctx->current->type == TK_IDENTIFIER)
                {
                    diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "unknown type name '%s'", ctx->current->lexeme);
                }
                else
                {
                    diagnostic(C_ERROR_EXPECTED_DECLARATION,
                        ctx,
                        ctx->current,
                        NULL,
                        "expected a declaration, got '%s'", get_diagnostic_token_text(ctx->current));
                }
                parser_match(ctx); // we need to go ahead
            }
        }

        if (p_declaration->last_token == NULL)
        {
            if (ctx->current == NULL)
            {
                //TODO
            }
            else
            {
                p_declaration->last_token = previous_parser_token(ctx->current);
            }
        }

        if (p_declaration->lint_token)
        {
            check_compiler_dianostic_suppression(ctx, p_declaration->lint_token);
        }
    }
    catch
    {
        declaration_delete(p_declaration);
        p_declaration = NULL;
    }

    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);

    return p_declaration;
}

struct declaration* _Owner declaration(struct parser_ctx* ctx,
    struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence,
    enum storage_class_specifier_flags storage_specifier_flags,
    bool extern_declaration);

struct declaration* _Owner function_definition_or_declaration(struct parser_ctx* ctx)
{
    struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);

    return declaration(ctx, p_attribute_specifier_sequence, STORAGE_SPECIFIER_NONE, true);
    /*
    * function-definition:
    * attribute-specifier-sequence opt declaration-specifiers declarator function-body
    */

    /*
    * declaration:
    * declaration-specifiers                              init-declarator-list opt ;
    * attribute-specifier-sequence declaration-specifiers init-declarator-list ;
    * static_assert-declaration
    * attribute-declaration
    */

}

struct simple_declaration* _Owner simple_declaration(struct parser_ctx* ctx,
    bool ignore_semicolon,
    struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{

    if (ctx->current == NULL)
    {
        unexpected_end_of_file(ctx);
        attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
        return NULL;
    }

    enum storage_class_specifier_flags storage_specifier_flags = STORAGE_SPECIFIER_BLOCK_SCOPE;
    /*
    * simple-declaration:
    * declaration-specifiers init-declarator-list _Opt ;
    * attribute-specifier-sequence declaration-specifiers init-declarator-list ;
    */

    struct simple_declaration* _Owner p_simple_declaration = calloc(1, sizeof(struct simple_declaration));

    try
    {
        if (p_simple_declaration == NULL)
            throw;

        p_simple_declaration->first_token = ctx->current;

        p_simple_declaration->p_attribute_specifier_sequence = p_attribute_specifier_sequence;
        p_attribute_specifier_sequence = NULL; /* MOVED */

        struct declaration_specifiers* _Owner ptemp = declaration_specifiers(ctx, storage_specifier_flags);
        if (ptemp == NULL) throw;

        p_simple_declaration->p_declaration_specifiers = ptemp;

        if (p_simple_declaration->p_attribute_specifier_sequence)
        {
            p_simple_declaration->p_declaration_specifiers->attributes_flags |=
                p_simple_declaration->p_attribute_specifier_sequence->attributes_flags;
        }

        p_simple_declaration->init_declarator_list = init_declarator_list(ctx, p_simple_declaration->p_declaration_specifiers);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_simple_declaration->last_token = previous_parser_token(ctx->current);


        if (!ignore_semicolon)
        {
            check_no_space_before_semicolon_style(ctx, ctx->current);
            if (parser_match_tk(ctx, ';') != 0) throw;
        }
    }
    catch
    {
        simple_declaration_delete(p_simple_declaration);
        p_simple_declaration = NULL;
    }

    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);

    return p_simple_declaration;
}

static bool declarator_is_set_but_not_used(const struct declarator* p_declarator)
{
    return p_declarator->num_writes > 0 &&
        p_declarator->num_uses == p_declarator->num_writes &&
        !p_declarator->address_taken &&
        !type_is_maybe_unused(&p_declarator->object.type) &&
        !(p_declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_VOLATILE);
}

static bool param_pointee_is_const(const struct type* p_type)
{
    struct type pointee = type_is_array(p_type)
        ? get_array_item_type(p_type)
        : type_remove_pointer(p_type);

    bool is_const = type_is_const(&pointee);

    while (!is_const && type_is_array(&pointee))
    {
        struct type item = get_array_item_type(&pointee);
        type_destroy(&pointee);
        pointee = item;
        is_const = type_is_const(&pointee);
    }

    type_destroy(&pointee);
    return is_const;
}

static void check_const_candidate_parameters(const struct parser_ctx* ctx, struct parameter_list* parameter_list);
static void check_unused_parameters(const struct parser_ctx* ctx, struct parameter_list* parameter_list);

/* the parameter checks of a function body: a function definition, a local function or a function literal */
void check_function_parameters(const struct parser_ctx* ctx, struct function_declarator* _Opt p_function_declarator)
{
    if (p_function_declarator &&
        p_function_declarator->parameter_type_list_opt &&
        p_function_declarator->parameter_type_list_opt->parameter_list)
    {
        check_unused_parameters(ctx, p_function_declarator->parameter_type_list_opt->parameter_list);
        check_const_candidate_parameters(ctx, p_function_declarator->parameter_type_list_opt->parameter_list);
    }
}

static void check_const_candidate_parameters(const struct parser_ctx* ctx, struct parameter_list* parameter_list)
{
    struct parameter_declaration* parameter = parameter_list->head;

    while (parameter)
    {
        const struct declarator* p_declarator = parameter->declarator;

        if (p_declarator == NULL ||
            p_declarator->name_opt == NULL ||
            p_declarator->name_opt->level != 0 /* direct source */)
        {
            parameter = parameter->next;
            continue;
        }

        const struct type* const p_type = &p_declarator->object.type;

        const bool is_candidate =
            (type_is_pointer(p_type) || type_is_array(p_type)) &&

            /* already const, nothing to suggest */
            !param_pointee_is_const(p_type) &&

            /* pointer to function: `const` on the pointee means nothing */
            !type_is_function_or_function_pointer(p_type) &&

            /*
            * _Out/_Dtor/_Clear all write the pointee BY CONTRACT, and an
            * _Owner pointer hands the whole object over -- suggesting const
            * for any of them would contradict the annotation.
            */
            !type_is_pointed_void(p_type) &&
            !type_is_pointed_out(p_type) &&
            !type_is_pointed_dtor(p_type) &&
            !type_is_pointed_clear(p_type) &&
            !type_is_owner(p_type) &&

            /*
            * An unreferenced parameter is W_UNUSED_PARAMETER's business;
            * suggesting const for one is noise on top of noise.
            */
            p_declarator->num_uses != 0 &&

            p_declarator->pointee_used &&
            !p_declarator->pointee_written &&
            !p_declarator->pointee_escaped &&

            /* const would break what callers assume (warning 120) */
            !p_declarator->pointee_reachable_written;

        if (is_candidate)
        {
            diagnostic(W_PARAM_COULD_BE_CONST,
                ctx,
                p_declarator->name_opt, NULL,
                "parameter '%s' does not modify the pointed object; it could be a pointer to const",
                p_declarator->name_opt->lexeme);
        }

        parameter = parameter->next;
    }
}

static void check_unused_parameters(const struct parser_ctx* ctx, struct parameter_list* parameter_list)
{
    struct parameter_declaration* parameter = NULL;
    parameter = parameter_list->head;

    while (parameter)
    {
        if (parameter->declarator &&
            !type_is_maybe_unused(&parameter->declarator->object.type) &&
            parameter->declarator->num_uses == 0)
        {
            if (parameter->declarator->name_opt &&
                parameter->declarator->name_opt->level == 0 /* direct source */
                )
            {
                diagnostic(W_UNUSED_PARAMETER,
                    ctx,
                    parameter->declarator->name_opt, NULL,
                    "parameter '%s' is not used",
                    parameter->declarator->name_opt->lexeme);
            }
        }
        else if (parameter->declarator &&
            parameter->declarator->name_opt &&
            parameter->declarator->name_opt->level == 0 /* direct source */ &&
            declarator_is_set_but_not_used(parameter->declarator))
        {
            /*
            * The caller already gave this parameter a value, so assigning to
            * it and never reading it back means the assignment is dead.
            */
            diagnostic(W_PARAM_SET_BUT_NOT_USED,
                ctx,
                parameter->declarator->name_opt, NULL,
                "parameter '%s' is set but not used",
                parameter->declarator->name_opt->lexeme);
        }
        parameter = parameter->next;
    }
}

void check_function_types_complete(struct parser_ctx* ctx, struct declarator* funcdecl)
{
    assert(funcdecl->object.type.category == TYPE_CATEGORY_FUNCTION);

    struct token* diagtok = NULL;
    if (funcdecl->name_opt)
        diagtok = funcdecl->name_opt;
    else if (funcdecl->first_token_opt)
        diagtok = funcdecl->first_token_opt;
    else
        diagtok = ctx->current;

    struct type return_type = get_function_return_type(&funcdecl->object.type);
    const bool return_type_is_incomplete = type_is_incomplete(&return_type);
    type_destroy(&return_type);

    if (return_type_is_incomplete)
    {
        diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, diagtok, NULL, "function has incomplete return type");
    }

    struct param* param = funcdecl->object.type.params.head;
    while (param)
    {
        if (type_is_incomplete(&param->type))
        {
            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, diagtok, NULL, "function has incomplete parameter type");
        }
        param = param->next;
    }
}

struct secondary_block* _Owner secondary_block(struct parser_ctx* ctx);

struct declaration* _Owner declaration(struct parser_ctx* ctx,
    struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence,
    enum storage_class_specifier_flags storage_specifier_flags,
    bool extern_declaration)
{
    struct declaration* _Owner p_declaration = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        bool is_function_definition = false;

        p_declaration = declaration_core(ctx, p_attribute_specifier_sequence, true, &is_function_definition, storage_specifier_flags, false);
        p_attribute_specifier_sequence = NULL; // MOVED

        if (p_declaration == NULL)
            throw;

        if (is_function_definition)
        {

            if (p_declaration->init_declarator_list.head == NULL ||
                p_declaration->init_declarator_list.head->p_declarator->direct_declarator == NULL ||
                p_declaration->init_declarator_list.head->p_declarator->direct_declarator->function_declarator == NULL)
            {
                diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "function body '{' after a declaration that is not a function");
                throw; // unexpected
            }

            if (storage_specifier_flags & STORAGE_SPECIFIER_BLOCK_SCOPE)
            {
                assert(p_declaration->declaration_specifiers != NULL);
                if (!(p_declaration->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC)) //lint 33 assert line 4055
                {
                    diagnostic(C_ERROR_UNEXPECTED, ctx, p_declaration->first_token,
                        NULL,
                        "function defined in block scope must have the 'static' storage-class specifier");
                }
            }

            struct declarator* p_declarator =
                p_declaration->init_declarator_list.head->p_declarator;

            // ctx->p_current_function_opt = p_declaration->init_declarator_list.head->p_declarator;

            /*
            * scope of parameters is the inner declarator
            *
            * void (*f(int i))(void) {
            * i = 1;
            * return 0;
            * }
            */

            assert(p_declaration->init_declarator_list.head != NULL); // because functions definitions have names

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            check_func_open_brace_style(ctx, ctx->current);

            if (p_declarator->name_opt)
            {
                naming_convention_function(ctx, p_declarator->name_opt);
            }

            struct declarator* p_current_function_opt = ctx->p_current_function_opt;
            ctx->p_current_function_opt = p_declarator;
            type_set_current_function_for_own_params(&p_declarator->object.type, p_declarator);

            if (p_declarator->name_opt == NULL)
            {
                if (p_declarator->first_token_opt)
                    diagnostic(C_ERROR_UNEXPECTED, ctx, p_declarator->first_token_opt, NULL, "missing function declarator");
                else
                    diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "missing function declarator");

                throw;
            }

            check_function_types_complete(ctx, p_declarator);

            struct function_declarator* pfuncdecl = declarator_find_function_declarator(p_declarator);
            if (pfuncdecl == NULL) throw;

            struct scope* parameters_scope = &pfuncdecl->parameters_scope;
            scope_set_current_function_for_own_params(parameters_scope, p_declarator);
            scope_list_push(&ctx->scopes, parameters_scope);

            struct scope* p_current_function_scope_opt = ctx->p_current_function_scope_opt;
            ctx->p_current_function_scope_opt = ctx->scopes.tail;

            struct compound_statement* _Owner p_function_body = function_body(ctx);

            ctx->p_current_function_scope_opt = p_current_function_scope_opt; /* restore */
            ctx->p_current_function_opt = p_current_function_opt; /* restore */
            scope_list_pop(&ctx->scopes);

            if (p_function_body == NULL)
                throw;

            assert(p_declaration->function_body == NULL);
            p_declaration->function_body = p_function_body; //lint 26 assert line 4128
            p_declaration->init_declarator_list.head->p_declarator->function_body = p_declaration->function_body;

            struct init_declarator* p_first_init_declarator = p_declaration->init_declarator_list.head;

            struct function_declarator* p_function_declarator = NULL;
            if (p_first_init_declarator &&
                p_first_init_declarator->p_declarator->direct_declarator)
            {
                p_function_declarator = p_first_init_declarator->p_declarator->direct_declarator->function_declarator;
            }

            check_function_parameters(ctx, p_function_declarator);

            /* function_body was just assigned non-null above, after a throw on NULL. */
            /*
            * Now we have the function body, let's see if we had a previous
            * function body.
            */
            const char* func_name = p_declaration->init_declarator_list.head->p_declarator->name_opt ?
                p_declaration->init_declarator_list.head->p_declarator->name_opt->lexeme : "";

            struct scope* p_previous_scope = NULL;
            struct declarator* p_previous_declarator = find_declarator(ctx, func_name, &p_previous_scope);
            /*
            * void f() { extern void g(); static void g() {} }
            * already reported as a redeclaration with different linkage (N3884);
            * the local definition must not complete the outer g.
            */
            const bool is_linkage_mismatch =
                p_previous_declarator &&
                p_previous_scope &&
                p_previous_scope->scope_level > 0 &&
                p_previous_declarator->declaration_specifiers &&
                !(p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                p_declaration->declaration_specifiers &&
                (p_declaration->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC);

            if (p_previous_declarator && !is_linkage_mismatch && p_previous_declarator != p_declaration->init_declarator_list.head->p_declarator)
            {
                p_previous_declarator->p_complete_declarator = p_declaration->init_declarator_list.head->p_declarator;

                struct scope* p_current_scope = ctx->scopes.tail;
                if (p_current_scope == p_previous_scope) // same function
                {
                    if (p_previous_declarator->function_body)
                    {
                        diagnostic(
                            C_ERROR_REDECLARATION,
                            ctx,
                            p_declaration->init_declarator_list.head->p_declarator->name_opt,
                            NULL,
                            "redefinition of function '%s'", p_declaration->init_declarator_list.head->p_declarator->name_opt ? p_declaration->init_declarator_list.head->p_declarator->name_opt->lexeme : "");

                        diagnostic(W_LOCATION,
                            ctx,
                            p_previous_declarator->name_opt,
                            NULL,
                            "previous definition");
                    }
                    else
                    {
                        // If we want to point the the declarator that has the function body
                        // previous->p_declarator_with_function_body = p_declaration->init_declarator_list.head->p_declarator;
                    }
                }
            }

            if (extern_declaration && ctx->p_report->error_count == 0)
            {
                struct defer_visit_ctx ctx2 = { .ctx = ctx , .p_declaration = p_declaration };
                defer_start_visit_declaration(&ctx2, p_declaration);
                defer_visit_ctx_destroy(&ctx2);
            }

        }

        if (p_declaration->function_body &&
            p_declaration->function_body->lint_token)
        {
            check_compiler_dianostic_suppression(ctx, p_declaration->function_body->lint_token);
        }
    }
    catch
    {
        declaration_delete(p_declaration);
        p_declaration = NULL;
    }

    assert(p_attribute_specifier_sequence == NULL);
    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
    return p_declaration;

}

// (6.7) declaration-specifiers:
// declaration-specifier attribute-specifier-sequenceopt
// declaration-specifier declaration-specifiers

void declaration_specifier_delete(struct declaration_specifier* _Owner _Opt p)
{
    if (p)
    {
        free(p->function_specifier);
        type_specifier_qualifier_delete(p->type_specifier_qualifier);
        storage_class_specifier_delete(p->storage_class_specifier);
        alignment_specifier_delete(p->alignment_specifier);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 4247
    }
}

struct declaration_specifier* _Owner declaration_specifier(struct parser_ctx* ctx)
{
    // storage-class-specifier
    // type-specifier-qualifier
    // function-specifier

    struct declaration_specifier* _Owner p_declaration_specifier = NULL;
    try
    {
        p_declaration_specifier = calloc(1, sizeof * p_declaration_specifier);
        if (p_declaration_specifier == NULL)
            throw;

        if (first_of_storage_class_specifier(ctx))
        {
            p_declaration_specifier->storage_class_specifier = storage_class_specifier(ctx);
            if (p_declaration_specifier->storage_class_specifier == NULL) throw;
        }
        else if (first_of_type_specifier_qualifier(ctx))
        {
            p_declaration_specifier->type_specifier_qualifier = type_specifier_qualifier(ctx);
            if (p_declaration_specifier->type_specifier_qualifier == NULL) throw;
        }
        else if (first_of_function_specifier(ctx))
        {
            p_declaration_specifier->function_specifier = function_specifier(ctx);
            if (p_declaration_specifier->function_specifier == NULL) throw;
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "unexpected '%s' in declaration specifiers", get_diagnostic_token_text(ctx->current));
        }
    }
    catch
    {
        declaration_specifier_delete(p_declaration_specifier);
        p_declaration_specifier = NULL;
    }

    return p_declaration_specifier;
}

struct init_declarator* _Notnull _Owner init_declarator_share(struct init_declarator* p)
{
    p->ref_count++;
    return p; //lint 78
}

void init_declarator_release(struct init_declarator* _Owner _Opt p)
{
    if (p)
    {
        p->ref_count--;
        if (p->ref_count > 0)
        {
            return; //lint 29
        }

        initializer_delete(p->initializer);
        declarator_release(p->p_declarator);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 4312
    }
}

static bool declarator_has_vm_type(const struct declarator* p_declarator);

static void type_set_current_function_for_own_params(struct type* p_type, struct declarator* p_new_owner)
{
    struct type* p = p_type;

    while (p)
    {
        switch (p->category)
        {
        case TYPE_CATEGORY_ARRAY:
            if (p->p_current_function_opt)
            {
                p->p_current_function_opt = p_new_owner;
            }
            break;

        case TYPE_CATEGORY_FUNCTION:
        {
            struct param* p_param_entry = p->params.head;

            while (p_param_entry)
            {
                type_set_current_function_for_own_params(&p_param_entry->type, p_new_owner);
                p_param_entry = p_param_entry->next;
            }
        }
        break;

        case TYPE_CATEGORY_ITSELF:
        case TYPE_CATEGORY_POINTER:
            break;
        }

        p = p->next;
    }
}


static void scope_set_current_function_for_own_params(const struct scope* p_parameters_scope, struct declarator* p_new_owner)
{
    for (int i = 0; i < p_parameters_scope->variables.capacity; i++)
    {
        struct map_entry* p_entry = p_parameters_scope->variables.table ? p_parameters_scope->variables.table[i] : NULL;

        while (p_entry)
        {
            if (p_entry->type == TAG_TYPE_DECLARATOR && p_entry->data.p_declarator)
            {
                type_set_current_function_for_own_params(&p_entry->data.p_declarator->object.type, p_new_owner);
            }

            p_entry = p_entry->next;
        }
    }
}

static bool trying_to_use_vm_type_from_enclosing_function(const struct type* p_type, struct declarator* p_function)
{
    const struct type* p = p_type;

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
                /* not VM, int [0] , accepted in many compilers */
            }
            else
            {
                if (p->p_current_function_opt &&
                p->p_current_function_opt != p_function)
                {
                    return true;
                }
                /* VM, int [expression] */
                // return true;
            }
            break;

        case TYPE_CATEGORY_FUNCTION:
        {
            const struct param* pa = p->params.head;

            while (pa)
            {
                if (trying_to_use_vm_type_from_enclosing_function(&pa->type, p_function))
                    return true;

                pa = pa->next;
            }
        }
        break;

        case TYPE_CATEGORY_ITSELF:
        case TYPE_CATEGORY_POINTER:
            break;
        }

        p = p->next;
    }
    return false;
}

/*
  [static] and [const] are allowed only in the outermost array of a parameter
  (6.7.6.2p1): int a[const 2] is a parameter, int a[const 2], struct { int m[const 2]; },
  int (*p)[const 2] and void f(int a[2][const 2]) are not.
*/
static void check_array_bracket_qualifiers(const struct parser_ctx* ctx,
                                           const struct type* p_type,
                                           bool is_parameter,
                                           const struct token* _Opt p_token)
{
    const struct type* p = p_type;
    bool outermost = true;
    while (p)
    {
        if (p->category == TYPE_CATEGORY_ARRAY &&
            ((p->type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET) || p->has_static_array_size) &&
            !(is_parameter && outermost))
        {
            if (p_token)
            {
                diagnostic(C_ERROR_STATIC_OR_TYPE_QUALIFIERS_NOT_ALLOWED_IN_NON_PARAMETER,
                           ctx,
                           p_token, NULL,
                           "static or type qualifiers are not allowed in non-parameter array declarator");
            }
            return;
        }
        if (p->category == TYPE_CATEGORY_FUNCTION)
        {
            /* the return type is not a parameter */
            is_parameter = false;
        }
        outermost = false;
        p = p->next;
    }
}

struct init_declarator* _Owner init_declarator(struct parser_ctx* ctx,
    struct declaration_specifiers* p_declaration_specifiers)
{
    /*
    * init-declarator:
    * declarator
    * declarator = initializer
    */

    struct init_declarator* _Owner p_init_declarator = NULL;
    try
    {
        p_init_declarator = calloc(1, sizeof(struct init_declarator));
        if (p_init_declarator == NULL)
            throw;
        p_init_declarator->ref_count = 1;

        struct token* tkname = NULL;

        {
            struct declarator* _Owner p_temp_declarator = declarator(ctx,
                NULL,
                p_declaration_specifiers,
                false,
                &tkname);
            if (p_temp_declarator == NULL) throw;
            assert(p_init_declarator->p_declarator == NULL);
            p_init_declarator->p_declarator = p_temp_declarator;
        }

        if (tkname == NULL)
        {
            diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL, "declarator must have a name");
            throw;
        }

        p_init_declarator->p_declarator->declaration_specifiers = p_declaration_specifiers;
        p_init_declarator->p_declarator->name_opt = tkname;

        if (
            (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO) &&
            (p_init_declarator->p_declarator->declaration_specifiers->type_specifier_flags == 0)
            )
        {
            /*
            * auto requires we find the type after initializer
            */
        }
        else
        {
            assert(p_init_declarator->p_declarator->object.type.type_specifier_flags == 0);
            /*
                Through a temporary: make_type_using_declarator takes the
                declarator non-const and can write its ->type, so assigning
                the result straight back onto ->type would overwrite -- and
                leak -- whatever the callee had already stored there.
            */
            struct type t = make_type_using_declarator(ctx, p_init_declarator->p_declarator);
            type_swap(&p_init_declarator->p_declarator->object.type, &t);
            type_destroy(&t);
        }


        if ((p_init_declarator->p_declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) &&
            !(p_init_declarator->p_declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET) /*error 1000*/ &&
            !type_is_pointer(&p_init_declarator->p_declarator->object.type))
        {
            diagnostic(C_ERROR_RESTRICT_ON_NON_POINTER_TYPE,
                ctx,
                tkname,
                NULL,
                "'restrict' qualifier can only be applied to a pointer type");
        }

        if (p_init_declarator->p_declarator->declaration_specifiers->function_specifier_flags != 0 &&
            !type_is_function(&p_init_declarator->p_declarator->object.type))
        {
            diagnostic(C_ERROR_FUNCTION_SPECIFIER_ON_NON_FUNCTION,
                ctx,
                tkname,
                NULL,
                "a function specifier can only be used in the declaration of a function");
        }

        if ((p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL) &&
            type_is_function(&p_init_declarator->p_declarator->object.type))
        {
            diagnostic(C_ERROR_THREAD_LOCAL_ON_FUNCTION,
                ctx,
                tkname,
                NULL,
                "'thread_local' cannot appear in a function declaration");
        }

        if ((p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
            ctx->p_current_function_opt &&
            ctx->p_current_function_opt->declaration_specifiers &&
            (ctx->p_current_function_opt->declaration_specifiers->function_specifier_flags & FUNCTION_SPECIFIER_INLINE) &&
            !(ctx->p_current_function_opt->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC))
        {
#if 0  /* msvc and  windows headers have it*/
            diagnostic(C_ERROR_STATIC_VARIABLE_IN_EXTERN_INLINE_FUNCTION,
                ctx,
                tkname,
                NULL,
                "an inline function with external linkage cannot contain a static object");
#endif
        }

        if (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR)
        {
            const struct type* p_constexpr_type = &p_init_declarator->p_declarator->object.type;

            if (type_is_volatile_recursive(p_constexpr_type))
            {
                diagnostic(C_ERROR_CONSTEXPR_INVALID_QUALIFIED_TYPE,
                    ctx,
                    tkname,
                    NULL,
                    "a constexpr object cannot be volatile-qualified or have volatile-qualified members");
            }

            if ((p_constexpr_type->type_qualifier_flags & TYPE_QUALIFIER__ATOMIC) ||
                (p_constexpr_type->type_specifier_flags & TYPE_SPECIFIER_ATOMIC))
            {
                diagnostic(C_ERROR_CONSTEXPR_INVALID_QUALIFIED_TYPE,
                    ctx,
                    tkname,
                    NULL,
                    "a constexpr object cannot have atomic type");
            }
        }

        assert(p_init_declarator->p_declarator->declaration_specifiers != NULL);

        if (type_is_void(&p_init_declarator->p_declarator->object.type) &&
            !(p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF))
        {
            diagnostic(C_ERROR_ILLEGAL_USE_OF_TYPE_VOID,
                ctx,
                tkname,
                NULL,
                "this use of 'void' is not valid");
        }

        assert(ctx->scopes.tail != NULL);

        if (ctx->scopes.tail->scope_level == 0)
        {
            if ((p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO) &&
                p_init_declarator->p_declarator->declaration_specifiers->type_specifier_flags != 0)
            {
                diagnostic(C_ERROR_AUTO_AT_FILE_SCOPE,
                    ctx,
                    tkname,
                    NULL,
                    "'auto' storage-class specifier cannot be used in a file-scope declaration");
            }

            if (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_REGISTER)
            {
                diagnostic(C_ERROR_REGISTER_AT_FILE_SCOPE,
                    ctx,
                    tkname,
                    NULL,
                    "'register' storage-class specifier cannot be used in a file-scope declaration");
            }
        }

        /*
        * Checking naming conventions
        */
        if (ctx->scopes.tail->scope_level == 0)
        {
            naming_convention_global_var(ctx,
                tkname);
        }

        // ///////////////////////////////////////////////////////////////////////////
        const char* declarator_name = p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "";

        struct scope* out_scope = NULL;
        struct declarator* p_previous_declarator = find_declarator(ctx, declarator_name, &out_scope);
        if (p_previous_declarator)
        {
            if (out_scope == NULL)
            {
                assert(0);
                throw;
            }
            p_init_declarator->p_declarator->p_complete_declarator = p_previous_declarator;

            /* noreturn on any declaration applies to calls through the previous one */
            if (type_is_function(&p_init_declarator->p_declarator->object.type) &&
                type_is_function(&p_previous_declarator->object.type) &&
                p_init_declarator->p_declarator->object.type.next != NULL &&
                p_previous_declarator->object.type.next != NULL &&
                (p_init_declarator->p_declarator->object.type.next->attributes_flags & STD_ATTRIBUTE_NORETURN))
            {
                p_previous_declarator->object.type.next->attributes_flags |= STD_ATTRIBUTE_NORETURN;
            }

            assert(out_scope != NULL);
            assert(ctx->scopes.tail != NULL);

            if (out_scope->scope_level == ctx->scopes.tail->scope_level)
            {
                if (out_scope->scope_level == 0)
                {
                    /*
                    * __C_ASSERT__ is failing..maybe because __builtin_offsetof is not implemented
                    */
                    if (strcmp(declarator_name, "__C_ASSERT__") != 0)
                    {
                        const bool previous_is_thread_local =
                            p_previous_declarator->declaration_specifiers != NULL &&
                            (p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL) != 0;
                        const bool current_is_thread_local =
                            p_init_declarator->p_declarator->declaration_specifiers != NULL &&
                            (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_THREAD_LOCAL) != 0;

                        if (previous_is_thread_local != current_is_thread_local)
                        {
                            diagnostic(
                                C_ERROR_THREAD_LOCAL_MISMATCH_IN_REDECLARATION,
                                ctx,
                                ctx->current,
                                NULL,
                                "'%s': redeclaration is missing 'thread_local'", declarator_name);
                        }

                        const enum alignment_specifier_flags previous_alignment =
                            p_previous_declarator->declaration_specifiers ?
                            p_previous_declarator->declaration_specifiers->alignment_specifier_flags :
                            ALIGNMENT_SPECIFIER_NONE;
                        const enum alignment_specifier_flags current_alignment =
                            p_init_declarator->p_declarator->declaration_specifiers ?
                            p_init_declarator->p_declarator->declaration_specifiers->alignment_specifier_flags :
                            ALIGNMENT_SPECIFIER_NONE;

                        if (previous_alignment != current_alignment)
                        {
                            diagnostic(
                                C_ERROR_INCONSISTENT_ALIGNMENT_IN_REDECLARATION,
                                ctx,
                                ctx->current,
                                NULL,
                                "'%s': alignment specifier is not consistent with the previous declaration", declarator_name);
                        }

                        const bool previous_is_typedef =
                            p_previous_declarator->declaration_specifiers != NULL &&
                            (p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF) != 0;
                        const bool current_is_typedef =
                            p_init_declarator->p_declarator->declaration_specifiers != NULL &&
                            (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF) != 0;

                        if (previous_is_typedef != current_is_typedef)
                        {
                            diagnostic(
                                C_ERROR_REDEFINITION_CANNOT_BE_OVERLOADED_WITH_TYPEDEF,
                                ctx,
                                ctx->current,
                                NULL,
                                "'%s': redefinition; symbol cannot be overloaded with a typedef", declarator_name);

                            diagnostic(W_LOCATION,
                                ctx,
                                p_previous_declarator->name_opt,
                                NULL,
                                "previous declaration");
                        }
                        /* TODO: type_is_same needs changes, see issue #164 */
                        else if (!type_is_same(&p_previous_declarator->object.type, &p_init_declarator->p_declarator->object.type, false))
                        {
                            struct osstream ss = { 0 };
                            print_type_no_names(&ss, &p_previous_declarator->object.type, &ctx->options.platform);

                            diagnostic(
                                C_ERROR_REDECLARATION,
                                ctx,
                                ctx->current,
                                NULL,
                                "conflicting types for '%s' (%s)", declarator_name, empty_if_null(ss.c_str));

                            ss_clear(&ss);
                            print_type_no_names(&ss, &p_init_declarator->p_declarator->object.type, &ctx->options.platform);

                            diagnostic(W_LOCATION,
                                ctx,
                                p_previous_declarator->name_opt,
                                NULL,
                                "previous declaration (%s)", empty_if_null(ss.c_str));
                            ss_close(&ss);
                        }
                    }
                }
                else
                {
                    if (type_is_function(&p_init_declarator->p_declarator->object.type))
                    {
                        // functions can be redeclared (they cannot be redefined, but then we check in another place)
                    }
                    else
                    {
                        if (diagnostic(C_ERROR_REDECLARATION, ctx, ctx->current, NULL, "redeclaration of '%s'",
                            p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : ""))
                        {
                            diagnostic(W_LOCATION, ctx, p_previous_declarator->name_opt, NULL, "previous declaration");
                        }
                    }
                }

                /*
                * An array parameter is adjusted to a pointer (6.7.6.3), so a
                * different size does not make the types different - but the
                * sizes were probably meant to agree. A function can be
                * redeclared in any scope, so this is checked outside the
                * file-scope branch above.
                */
                if (type_has_different_array_parameter_size(&p_previous_declarator->object.type,
                    &p_init_declarator->p_declarator->object.type) &&
                    type_is_same(&p_previous_declarator->object.type, &p_init_declarator->p_declarator->object.type, false))
                {
                    if (diagnostic(W_ARRAY_SIZE,
                        ctx,
                        ctx->current,
                        NULL,
                        "'%s' declared with array parameter of different size", declarator_name))
                    {
                        diagnostic(W_LOCATION,
                            ctx,
                            p_previous_declarator->name_opt,
                            NULL,
                            "previous declaration");
                    }
                }

                if (type_is_function(&p_init_declarator->p_declarator->object.type))
                {
                    if (type_is_function(&p_previous_declarator->object.type))
                    {
                        assert(p_previous_declarator->declaration_specifiers != NULL);

                        /* TCC accepts it, and its mingw headers rely on it (__CRT_INLINE is static __inline__) */
                        if (!(ctx->options.platform.dialect_tcc_like_static_redeclaration && ctx->current->level > 0) &&
                            !(p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                            (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC)
                            ) //lint 33 assert
                        {
                            /*
                            * void f();
                            * static void f();
                            */

                            diagnostic(C_ERROR_REDECLARATION,
                                ctx,
                                ctx->current,
                                NULL,
                                "static declaration of '%s' follows non-static declaration", declarator_name);

                            diagnostic(W_LOCATION,
                                ctx,
                                p_previous_declarator->name_opt,
                                NULL,
                                "previous declaration");
                        }
                        else if (out_scope->scope_level > 0 &&
                                 (p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                                 !(p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC)) //lint 33 assert line 4766
                        {
                            /*
                            * void f() {
                            *   static void g();
                            *   extern void g(); // error: g has no linkage here (N3884)
                            * }
                            */
                            diagnostic(C_ERROR_REDECLARATION,
                                ctx,
                                ctx->current,
                                NULL,
                                "non-static declaration of '%s' follows local function declaration", declarator_name);

                            diagnostic(W_LOCATION,
                                ctx,
                                p_previous_declarator->name_opt,
                                NULL,
                                "previous declaration");
                        }
                    }
                }
                else
                {
                    assert(p_previous_declarator->declaration_specifiers != NULL);

                    if (!(p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                        (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC)
                        ) //lint 33 assert
                    {
                        /*
                        * extern int shared_counter;
                        * static int shared_counter;
                        */

                        diagnostic(C_ERROR_REDECLARATION,
                            ctx,
                            ctx->current,
                            NULL,
                            "static declaration of '%s' follows non-static declaration", declarator_name);

                        diagnostic(W_LOCATION,
                            ctx,
                            p_previous_declarator->name_opt,
                            NULL,
                            "previous declaration");
                    }
                }
            }
            else if (type_is_function(&p_init_declarator->p_declarator->object.type) &&
                     type_is_function(&p_previous_declarator->object.type) &&
                     p_init_declarator->p_declarator->declaration_specifiers != NULL &&
                     (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags &
                         (STORAGE_SPECIFIER_STATIC | STORAGE_SPECIFIER_TYPEDEF)) == 0 &&
                     type_is_same(&p_previous_declarator->object.type, &p_init_declarator->p_declarator->object.type, true))
            {
                /*
                * static void f() {}
                * int main() {
                *   void f();
                *   f();
                * }
                * The inner declaration is the same as the outer one, so it is not
                * added to the scope; uses are counted on the outer declarator.
                * An inner static function has no linkage (N3884 local functions),
                * it is a different function.
                *
                * The outer declarator is registered in this scope too, so a
                * later static declaration of the same name in this scope is
                * a redeclaration with different linkage (N3884 EXAMPLE 8):
                *
                * void f() {
                *   extern void g();
                *   static void g() {} // error
                * }
                */
                struct hash_item_set item = { 0 };
                item.p_declarator = declarator_share(p_previous_declarator);
                hashmap_set(&ctx->scopes.tail->variables, declarator_name, &item);
                hash_item_set_destroy(&item);
            }
            else
            {
                struct hash_item_set item = { 0 };
                item.p_init_declarator = init_declarator_share(p_init_declarator);
                hashmap_set(&ctx->scopes.tail->variables, declarator_name, &item);
                hash_item_set_destroy(&item);

                const bool previous_is_typedef =
                    p_previous_declarator->declaration_specifiers != NULL &&
                    (p_previous_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF) != 0;
                const bool current_is_typedef =
                    p_init_declarator->p_declarator->declaration_specifiers != NULL &&
                    (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF) != 0;

                if (!type_is_function(&p_init_declarator->p_declarator->object.type) &&
                    !type_is_function(&p_previous_declarator->object.type) &&
                    previous_is_typedef == current_is_typedef)
                {
                    if (out_scope->scope_level == 0)
                    {
                        if (diagnostic(W_DECLARATOR_HIDE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "declaration of '%s' hides global declaration", declarator_name))
                        {
                            diagnostic(W_LOCATION, ctx, p_previous_declarator->first_token_opt, NULL, "previous declaration is here");
                        }
                    }
                    else if (diagnostic(W_DECLARATOR_HIDE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "declaration of '%s' hides previous declaration", declarator_name))
                    {
                        diagnostic(W_LOCATION, ctx, p_previous_declarator->first_token_opt, NULL, "previous declaration is here");
                    }
                }
            }
        }
        else
        {
            /* first time we see this declarator */
            struct hash_item_set item = { 0 };
            item.p_init_declarator = init_declarator_share(p_init_declarator);
            hashmap_set(&ctx->scopes.tail->variables, declarator_name, &item);
            hash_item_set_destroy(&item);
        }
        // ///////////////////////////////////////////////////////////////////////////

        /* -rename: a redeclaration in the same scope is the symbol of the first declaration */
        const struct declarator* p_rename_declarator =
            (options_find_wants_declaration(&ctx->options) && p_previous_declarator && out_scope && ctx->scopes.tail &&
             out_scope->scope_level == ctx->scopes.tail->scope_level) ?
            p_previous_declarator : p_init_declarator->p_declarator;

        rename_record(&ctx->options, tkname, p_rename_declarator->name_opt);

        /* -find-definition on the name being declared: no throw, a function body can still follow */
        if (find_definition_is_cursor(ctx, tkname))
            find_definition_set_declarator(ctx, p_rename_declarator);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '=')
        {
            if (type_is_function(&p_init_declarator->p_declarator->object.type))
            {
                diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL,
                    "'%s' function initialization is not allowed", declarator_name);
            }

            if (p_previous_declarator &&
                p_previous_declarator->initialized &&
                out_scope->scope_level == 0 &&
                ctx->scopes.tail->scope_level == 0)
            {
                if (diagnostic(C_ERROR_REDECLARATION, ctx, ctx->current, NULL,
                    "redefinition of '%s'", declarator_name))
                {
                    diagnostic(W_LOCATION, ctx, p_previous_declarator->name_opt, NULL,
                        "previous definition");
                }
            }

            const bool requires_constant_initialization =
                (ctx->p_current_function_opt == NULL) ||
                (p_declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) ||
                (p_declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_CONSTEXPR);

            parser_match(ctx);

            assert(p_init_declarator->initializer == NULL);
            p_init_declarator->initializer = initializer(ctx, false); //lint 26 assert line 4962

            if (p_init_declarator->initializer == NULL)
            {
                throw;
            }

            p_init_declarator->p_declarator->initialized = true;

            if ((p_declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN) &&
                ctx->scopes.tail->scope_level != 0)
            {
                diagnostic(C_ERROR_EXTERN_WITH_INITIALIZER_AT_BLOCK_SCOPE,
                    ctx,
                    p_init_declarator->p_declarator->first_token_opt,
                    NULL,
                    "'%s': cannot initialize extern variables with block scope", declarator_name);
            }

            if (p_init_declarator->initializer->assignment_expression != NULL &&
                type_is_struct_or_union(&p_init_declarator->p_declarator->object.type) &&
                !type_is_same(&p_init_declarator->p_declarator->object.type,
                    &p_init_declarator->initializer->assignment_expression->object.type,
                    false))
            {
                diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, NULL,
                    "'%s': initialization requires a brace-enclosed initializer list", declarator_name);
            }

            if (p_init_declarator->initializer->braced_initializer)
            {
                if (type_is_vla(&p_init_declarator->p_declarator->object.type))
                {
                    const char* name2 = p_init_declarator->p_declarator->name_opt ?
                        p_init_declarator->p_declarator->name_opt->lexeme : "";

                    make_object_with_member_designator(&p_init_declarator->p_declarator->object.type,
                        &p_init_declarator->p_declarator->object, name2,
                        MAKE_STATE_UNITIALIZED,
                        &ctx->options.platform);

                    if (braced_initializer_is_empty(p_init_declarator->initializer->braced_initializer))
                    {
                        // ok
                        object_default_initialization(&p_init_declarator->p_declarator->object, false);
                    }
                    else
                    {
                        diagnostic(C_ERROR_INVALID_VLA_INITIALIZATION,
                            ctx,
                            p_init_declarator->p_declarator->first_token_opt,
                            NULL,
                            "variable-sized object may not be initialized except with an empty initializer");
                    }
                }
                else
                {
                    if (p_init_declarator->p_declarator->declaration_specifiers &&
                        p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO) //lint 31 assert
                    {
                        diagnostic(C_ERROR_AUTO_NEEDS_SINGLE_DECLARATOR, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'auto' requires a plain identifier");
                        throw;
                    }

                    if (type_is_array_of_unknown_size(&p_init_declarator->p_declarator->object.type) &&
                        braced_initializer_is_empty(p_init_declarator->initializer->braced_initializer))
                    {
                        diagnostic(C_ERROR_EMPTY_INITIALIZER_FOR_ARRAY_OF_UNKNOWN_SIZE,
                            ctx,
                            p_init_declarator->p_declarator->first_token_opt,
                            NULL,
                            "array of unknown size cannot be initialized with an empty initializer");
                    }

                    int er = make_object(&p_init_declarator->p_declarator->object.type,
                        &p_init_declarator->p_declarator->object,
                        MAKE_STATE_UNITIALIZED,
                        &ctx->options.platform);

                    if (er != 0)
                    {
                        diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'%s' has incomplete type",
                            p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                    }
                    else
                    {
                        const bool is_constant =
                            type_is_const_or_constexpr(&p_init_declarator->p_declarator->object.type);

                        if (initializer_init_new(ctx,
                            &p_init_declarator->p_declarator->object.type,
                            &p_init_declarator->p_declarator->object,
                            p_init_declarator->initializer,
                            is_constant,
                            requires_constant_initialization) != 0)
                        {
                            throw;
                        }

                        /*
                        * this code is requiring the num_of_element adjustment
                        * char s[]={ "123" };
                        * static_assert(sizeof(s) == 4);
                        */
                        p_init_declarator->p_declarator->object.type.array_num_elements =
                            p_init_declarator->p_declarator->object.type.array_num_elements;
                    }
                }
            }
            else if (p_init_declarator->initializer->assignment_expression)
            {
                if (type_is_vla(&p_init_declarator->p_declarator->object.type))
                {
                    diagnostic(C_ERROR_INVALID_VLA_INITIALIZATION,
                        ctx,
                        p_init_declarator->p_declarator->first_token_opt,
                        NULL,
                        "variable-sized object may not be initialized except with an empty initializer");
                    throw;
                }

                if (type_is_array(&p_init_declarator->p_declarator->object.type))
                {
                    const unsigned long long array_size_elements = p_init_declarator->p_declarator->object.type.array_num_elements;
                    if (array_size_elements == 0)
                    {
                        p_init_declarator->p_declarator->object.type.array_num_elements =
                            p_init_declarator->initializer->assignment_expression->object.type.array_num_elements;
                    }
                    else
                    {
                        const struct expression* p_init_expression = p_init_declarator->initializer->assignment_expression;
                        const unsigned long long init_num_elements = p_init_expression->object.type.array_num_elements;
                        if (init_num_elements > array_size_elements)
                        {
                            if (p_init_declarator->p_declarator->first_token_opt)
                            {
                                if (p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL &&
                                    init_num_elements == array_size_elements + 1)
                                {
                                    diagnostic(W_ARRAY_SIZE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "the terminating null character does not fit in the array");
                                }
                                else
                                {
                                    diagnostic(W_ARRAY_SIZE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "initializer for array is too long");
                                }
                            }
                        }
                    }
                }

                /*
                * Fixing the type of auto declarator
                */
                assert(p_init_declarator->p_declarator->declaration_specifiers != NULL);

                if (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_AUTO) //lint 33 assert line 5224
                {

                    if (p_init_declarator->p_declarator->direct_declarator &&
                        (p_init_declarator->p_declarator->direct_declarator->array_declarator != NULL ||
                            p_init_declarator->p_declarator->direct_declarator->function_declarator != NULL))
                    {
                        diagnostic(C_ERROR_AUTO_NEEDS_SINGLE_DECLARATOR, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'auto' requires a plain identifier");
                        throw;
                    }

                    if (p_init_declarator->p_declarator->pointer != NULL)
                    {
                        diagnostic(C_ERROR_AUTO_NEEDS_SINGLE_DECLARATOR, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'auto' requires a plain identifier");
                    }

                    struct type t = { 0 };

                    if (p_init_declarator->initializer->assignment_expression->expression_type == EXPR_UNARY_ADDRESSOF)
                    {
                        t = type_dup(&p_init_declarator->initializer->assignment_expression->object.type);
                    }
                    else
                    {
                        struct type t2 = type_lvalue_conversion(&p_init_declarator->initializer->assignment_expression->object.type, &ctx->options.platform);
                        type_swap(&t2, &t);
                        type_destroy(&t2);
                    }

                    type_remove_names(&t);
                    assert(t.name_opt == NULL);
                    if (p_init_declarator->p_declarator->name_opt)
                    {
                        t.name_opt = strdup(p_init_declarator->p_declarator->name_opt->lexeme); //lint 26 assert line 5149
                    }

                    /*
                    * consider:
                    * extern int func(void);
                    * static auto p_func = func;
                    */

                    t.storage_class_specifier_flags = STORAGE_SPECIFIER_NONE; /* storage from func is not used */

                    /* storage p_func is added, but not auto */
                    type_set_storage_specifiers_using_declarator(&t, p_init_declarator->p_declarator);
                    t.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_AUTO;

                    type_set_qualifiers_using_declarator(&t, p_init_declarator->p_declarator);

                    t.type_qualifier_flags &= ~TYPE_QUALIFIER_CAKE_NONNULL;

                    type_visit_to_mark_anonymous(&t);
                    type_swap(&p_init_declarator->p_declarator->object.type, &t);
                    type_destroy(&t);
                }

                check_assigment(ctx, &p_init_declarator->p_declarator->object.type, p_init_declarator->initializer->assignment_expression, ASSIGMENT_TYPE_INIT);
                check_malloc_size_multiple_of_sizeof(ctx, &p_init_declarator->p_declarator->object.type, p_init_declarator->initializer->assignment_expression);

                const char* name2 = p_init_declarator->p_declarator->name_opt ?
                    p_init_declarator->p_declarator->name_opt->lexeme : "";

                int er = make_object_with_member_designator(&p_init_declarator->p_declarator->object.type,
                    &p_init_declarator->p_declarator->object, name2,
                    MAKE_STATE_UNITIALIZED,
                    &ctx->options.platform);

                if (er != 0)
                {
                    diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'%s' has incomplete type", p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                }
                else
                {
                    const bool is_constant =
                        type_is_const_or_constexpr(&p_init_declarator->p_declarator->object.type);

                    const struct type* p_object_type = &p_init_declarator->p_declarator->object.type;
                    struct expression* p_init_expression = p_init_declarator->initializer->assignment_expression;

                    /*
                      const struct P p = (struct P){1, 2};
                      the compound literal is not constant (it is modifiable), but its
                      values are. p is evaluated as if it were const struct P p = {1, 2};
                    */
                    _View struct initializer compound_literal_initializer = { 0 };
                    const bool use_compound_literal_initializer =
                        is_constant &&
                        p_init_expression->expression_type == EXPR_POSTFIX_COMPOUND_LITERAL &&
                        p_init_expression->braced_initializer != NULL &&
                        ((type_is_struct_or_union(p_object_type) && type_is_struct_or_union(&p_init_expression->object.type)) ||
                         (type_is_arithmetic(p_object_type) && type_is_arithmetic(&p_init_expression->object.type)));

                    if (use_compound_literal_initializer)
                    {
                        compound_literal_initializer.braced_initializer = p_init_expression->braced_initializer;
                        compound_literal_initializer.first_token = p_init_expression->first_token;
                    }

                    if (initializer_init_new(ctx,
                        &p_init_declarator->p_declarator->object.type,
                        &p_init_declarator->p_declarator->object,
                        use_compound_literal_initializer ? &compound_literal_initializer : p_init_declarator->initializer,
                        is_constant,
                        requires_constant_initialization) != 0)
                    {
                        throw;
                    }
                }
                // object_print_to_debug(&p_init_declarator->p_declarator->object);
            }
        }
        else
        {
            if (p_init_declarator->p_declarator->object.type.category == TYPE_CATEGORY_FUNCTION)
            {
                struct type return_type = get_function_return_type(&p_init_declarator->p_declarator->object.type);
                if (return_type.category != TYPE_CATEGORY_FUNCTION &&
                    (return_type.type_qualifier_flags & (TYPE_QUALIFIER_CONST | TYPE_QUALIFIER_VOLATILE)))
                {
                    const char* qualifier_name =
                        (return_type.type_qualifier_flags & TYPE_QUALIFIER_CONST) ? "const" : "volatile";
                    diagnostic(W_QUALIFIER_ON_RETURN_TYPE,
                               ctx,
                               p_init_declarator->p_declarator->first_token_opt,
                               NULL,
                               "type qualifier '%s' on return type has no effect",
                               qualifier_name);
                }
                type_destroy(&return_type);
            }

            if (p_init_declarator->p_declarator->object.type.category != TYPE_CATEGORY_FUNCTION &&
                !(p_init_declarator->p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF))
            {
                const char* name2 = p_init_declarator->p_declarator->name_opt ?
                    p_init_declarator->p_declarator->name_opt->lexeme : "";

                int er = make_object_with_member_designator(&p_init_declarator->p_declarator->object.type,
                    &p_init_declarator->p_declarator->object,
                    name2,
                    MAKE_STATE_UNITIALIZED,
                    &ctx->options.platform);

                if (er != 0)
                {
                    if (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN)
                    {
                        // extern struct X x;
                    }
                    else
                    {
                        if (p_init_declarator->p_declarator->object.type.enum_specifier)
                        {
                            struct token* p_first_token = p_init_declarator->p_declarator->first_token_opt;
                            if (p_first_token == NULL)
                            {
                                p_first_token = ctx->current;
                            }

                            struct block_item* _Owner new_block_item = calloc(1, sizeof * new_block_item);
                            if (new_block_item == NULL)
                            {
                                throw;
                            }

                            new_block_item->first_token = p_first_token;
                            new_block_item->declarator = p_init_declarator->p_declarator;
                            block_item_list_add(&ctx->used_incomplete_enums, new_block_item);

                        }
                        else
                        {
                            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "'%s' has incomplete type",
                            p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                        }
                    }
                }

                if (type_is_const(&p_init_declarator->p_declarator->object.type) &&
                    !(p_init_declarator->p_declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET))
                {
                    if (p_declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF)
                    {
                        /* no warning for typedefs */
                    }
                    else
                    {
                        diagnostic(W_CONST_NOT_INITIALIZED,
                            ctx,
                            p_init_declarator->p_declarator->first_token_opt, NULL,
                            "const object should be initialized");
                    }
                }
            }
        }

        /*
        * checking usage of [static ] other than in function arguments
        */
        check_array_bracket_qualifiers(ctx,
                                       &p_init_declarator->p_declarator->object.type,
                                       false,
                                       p_init_declarator->p_declarator->first_token_opt ?
                                           p_init_declarator->p_declarator->first_token_opt :
                                           p_init_declarator->p_declarator->name_opt);


        if (ctx->scopes.tail->scope_level == 0 &&
            type_is_vm(&p_init_declarator->p_declarator->object.type))
        {
            /*
            * MSVC accepts this as constant expression. Cake does not.
            * static_assert(&((struct X { int i; }*) 0)->i) == 0);
            *
            *
            * winnt.h:2602:1: error 1270: '__C_ASSERT__' declared as variably modified at file scope
            * 2602 |C_ASSERT(TYPE_ALIGNMENT(LARGE_INTEGER) == 8)typedefchar__C_ASSERT__[(((LONG)(LONG_PTR)&(((struct{charx;LARGE_INTEGERtest;}*)0)->test))==8)?1:-1]
            */
            /*
            * diagnostic(C_ERROR_STORAGE_SIZE,
            * ctx,
            * p_init_declarator->p_declarator->name_opt,
            * NULL,
            * "'%s' declared as variably modified at file scope",
            * p_init_declarator->p_declarator->name_opt->lexeme);
            * throw;
            */
        }

        if (
            !(p_init_declarator->p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF) &&
            !type_is_function(&p_init_declarator->p_declarator->object.type))
        {
            size_t sz = 0;
            enum sizeof_result size_result =
                type_get_sizeof(&p_init_declarator->p_declarator->object.type, &sz, &ctx->options.platform);

            switch (size_result)
            {
            case SIZEOF_RESULT_OK:
                break;

            case SIZEOF_RESULT_OVERLOW:
                diagnostic(C_ERROR_STORAGE_SIZE,
                ctx,
                p_init_declarator->p_declarator->name_opt, NULL,
                "sizeof '%s' is too large",
                p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                throw;

            case SIZEOF_RESULT_RUNTIME:
#if 0
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_init_declarator->p_declarator->name_opt,
                    NULL,
                    "variable length array '%s' is not supported",
                    p_init_declarator->p_declarator->name_opt->lexeme);
#endif
                break;

            case SIZEOF_RESULT_INCOMPLETE:

                if (p_init_declarator->p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN)
                {
                    /* extern variables do not need to be complete */
                }
                else if (ctx->scopes.tail->scope_level == 0)
                {
                    /*
                    * FILE SCOPE is diferent here,.
                    * Incomplete objects at file scope are tentatives
                    * (cake needs a last pass to detect this problem)
                    */
                    /*
                    * char str[];  //not an error
                    * char str[] = "abc"; complete type
                    * int main() {}
                    */
                }
                else
                {
                    diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_init_declarator->p_declarator->name_opt, NULL,
                    "storage size of '%s' isn't known because the type is incomplete",
                    p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                }
                break;

            case SIZEOF_RESULT_BITFIELD:
            case SIZEOF_RESULT_FUNCTION:
                break;
            }
        }

        if (p_init_declarator &&
            ctx->p_current_function_opt &&
            trying_to_use_vm_type_from_enclosing_function(&p_init_declarator->p_declarator->object.type, ctx->p_current_function_opt))
        {
            /*
            * void func()
            * {
            * int n;
            * typedef int (*T)[n];
            * static void local() {
            * T b;
            * }
            * }
            */
            diagnostic(C_ERROR_LOCAL_FUNCTION_STORAGE, ctx,
                p_init_declarator->p_declarator->first_token_opt, NULL,
                "cannot use a variably modified type from the enclosing function");
        }

        if (type_is_vm(&p_init_declarator->p_declarator->object.type))
        {
            assert(ctx->scopes.tail != NULL);
            if (ctx->scopes.tail->scope_level == 0)
            {
                diagnostic(C_ERROR_LOCAL_FUNCTION_STORAGE, ctx,
                    p_init_declarator->p_declarator->first_token_opt, NULL,
                    "variably modified type declaration not allowed at file scope");
            }

            if ((p_init_declarator->p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) ||
                (p_init_declarator->p_declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_EXTERN))
            {
                if (type_is_vla(&p_init_declarator->p_declarator->object.type))
                {
                    /*
                    * void f(int n) { static int a[n]; }
                    */
                    diagnostic(C_ERROR_LOCAL_FUNCTION_STORAGE, ctx,
                        p_init_declarator->p_declarator->first_token_opt, NULL,
                        "storage size of '%s' isn't constant", p_init_declarator->p_declarator->name_opt ? p_init_declarator->p_declarator->name_opt->lexeme : "");
                }
            }
        }

        if (ctx->scopes.tail &&
            ctx->scopes.tail->scope_level > 0 &&
            p_init_declarator->p_declarator->declaration_specifiers &&
            type_is_function(&p_init_declarator->p_declarator->object.type) &&
            (p_init_declarator->p_declarator->declaration_specifiers->storage_class_specifier_flags &
                (STORAGE_SPECIFIER_AUTO | STORAGE_SPECIFIER_REGISTER | STORAGE_SPECIFIER_THREAD_LOCAL | STORAGE_SPECIFIER_CONSTEXPR))) //lint 31 assert
        {
            /*
            * void f() { auto void g(void); }
            * N3884: block scope function declarations can only use extern or static
            */
            diagnostic(C_ERROR_LOCAL_FUNCTION_STORAGE, ctx,
                p_init_declarator->p_declarator->first_token_opt, NULL,
                "function declared in block scope can only have the 'extern' or 'static' storage-class specifier");
        }

        /*
        * Same idea as an incomplete struct/enum tag completed later: the first
        * declaration is the one registered in the symbol table, and it points
        * to the declaration that completes it, so any use of the name can
        * reach the composite type (6.2.7). This runs here, at the end,
        * because 'char s[] = {"123"}' only gets its size once the initializer
        * above has been parsed.
        *
        * Only at file scope: an array of unknown size can be completed by a
        * later declaration only through a tentative definition, and block
        * scope has none - there a second declaration of the same name is a
        * redeclaration error.
        * See get_complete_struct_or_union_specifier / issue #333.
        */
        if (p_previous_declarator &&
            out_scope != NULL &&
            out_scope->scope_level == 0 &&
            ctx->scopes.tail != NULL &&
            ctx->scopes.tail->scope_level == 0 &&
            type_is_array_of_unknown_size(&p_previous_declarator->object.type) &&
            !type_is_array_of_unknown_size(&p_init_declarator->p_declarator->object.type))
        {
            p_previous_declarator->p_complete_declarator = p_init_declarator->p_declarator;
        }
    }
    catch
    {
        init_declarator_release(p_init_declarator);
        p_init_declarator = NULL;
    }

    return p_init_declarator;
}

void init_declarator_list_add(struct init_declarator_list* list, struct init_declarator* _Owner p_item)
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

void init_declarator_list_destroy(_Dtor struct init_declarator_list* p)
{
    struct init_declarator* _Owner item = p->head;
    while (item)
    {
        struct init_declarator* _Owner next = item->next;
        item->next = NULL;
        init_declarator_release(item);
        item = next;
    }
}

struct init_declarator_list init_declarator_list(struct parser_ctx* ctx,
    struct declaration_specifiers* p_declaration_specifiers)
{
    /*
    * init-declarator-list:
    * init-declarator
    * init-declarator-list , init-declarator
    */
    struct init_declarator_list init_declarator_list = { 0 };
    struct init_declarator* _Owner p_init_declarator = NULL;

    try
    {
        p_init_declarator = init_declarator(ctx, p_declaration_specifiers);

        if (p_init_declarator == NULL)
            throw;

        init_declarator_list_add(&init_declarator_list, p_init_declarator);
        p_init_declarator = NULL; /* MOVED */

        while (ctx->current != NULL && ctx->current->type == ',')
        {
            check_space_after_comma_style(ctx, ctx->current);
            check_single_declarator_per_declaration_style(ctx, ctx->current);

            parser_match(ctx);
            p_init_declarator = init_declarator(ctx, p_declaration_specifiers);
            if (p_init_declarator == NULL)
                throw;

            init_declarator_list_add(&init_declarator_list, p_init_declarator);
            p_init_declarator = NULL; /* MOVED */
        }
    }
    catch
    {
    }

    return init_declarator_list;
}

void storage_class_specifier_delete(struct storage_class_specifier* _Owner _Opt p)
{
    if (p)
    {
        free(p);
    }
}

struct storage_class_specifier* _Owner storage_class_specifier(struct parser_ctx* ctx)
{
    struct storage_class_specifier* _Owner p_storage_class_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_storage_class_specifier = calloc(1, sizeof(struct storage_class_specifier));
        if (p_storage_class_specifier == NULL)
            throw;

        p_storage_class_specifier->token = ctx->current;
        switch (ctx->current->type)
        {
        case TK_KEYWORD_TYPEDEF:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_TYPEDEF;
            break;
        case TK_KEYWORD_EXTERN:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_EXTERN;
            break;
        case TK_KEYWORD_CONSTEXPR:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_CONSTEXPR;
            if (ctx->scopes.tail && ctx->scopes.tail->scope_level == 0)
                p_storage_class_specifier->flags |= STORAGE_SPECIFIER_CONSTEXPR_STATIC;
            break;
        case TK_KEYWORD_STATIC:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_STATIC;
            break;
        case TK_KEYWORD__THREAD_LOCAL:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_THREAD_LOCAL;
            break;
        case TK_KEYWORD_AUTO:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_AUTO;
            break;
        case TK_KEYWORD_REGISTER:
            p_storage_class_specifier->flags = STORAGE_SPECIFIER_REGISTER;
            break;
        default:
            throw;
        }

        /*
        * TODO
        * thread_local may appear with static or extern,
        * auto may appear with all the others except typedef138), and
        * constexpr may appear with auto, register, or static.
        */

        parser_match(ctx);
    }
    catch
    {
        storage_class_specifier_delete(p_storage_class_specifier);
        p_storage_class_specifier = NULL;
    }

    return p_storage_class_specifier;
}

void storage_class_specifiers_push(struct storage_class_specifiers* p,
    struct storage_class_specifier* _Owner p_storage_class_specifier)
{
    try
    {
        struct storage_class_specifier_node* _Owner pnew = calloc(1, sizeof * pnew);
        if (pnew == NULL)
        {
            storage_class_specifier_delete(p_storage_class_specifier);
            throw;
        }

        pnew->storage_class_specifier = *p_storage_class_specifier;
        free(p_storage_class_specifier); /* release only the storage */

        if (p->head == NULL)
        {
            p->head = pnew;
            p->tail = pnew;
        }
        else
        {
            assert(p->tail != NULL && p->tail->next == NULL);
            p->tail->next = pnew; //lint 26 33
            p->tail = pnew;
        }

        p->storage_class_specifier_flags |= pnew->storage_class_specifier.flags;
    }
    catch
    {
    }

}
void storage_class_specifier_node_delete(struct storage_class_specifier_node* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        free(p); //lint 29 assert line 5701
    }
}

void storage_class_specifiers_delete(struct storage_class_specifiers* _Opt _Owner p)
{
    if (p)
    {
        struct storage_class_specifier_node* _Owner item = p->head;
        while (item)
        {
            struct storage_class_specifier_node* _Owner next = item->next;
            item->next = NULL;
            storage_class_specifier_node_delete(item);
            item = next;
        }

        free(p);
    }
}

struct storage_class_specifiers* _Owner storage_class_specifiers(struct parser_ctx* ctx)
{
    struct storage_class_specifiers* _Owner p = calloc(1, sizeof * p);
    try
    {
        if (p == NULL) throw;

        while (first_of_storage_class_specifier(ctx))
        {
            struct storage_class_specifier* _Owner p_storage_class_specifier = storage_class_specifier(ctx);
            if (p_storage_class_specifier == NULL) throw;
            storage_class_specifiers_push(p, p_storage_class_specifier);
        }
    }
    catch
    {
    }

    return p;
}

struct typeof_specifier_argument* _Owner typeof_specifier_argument(struct parser_ctx* ctx)
{
    struct typeof_specifier_argument* _Owner new_typeof_specifier_argument = NULL;
    try
    {
        new_typeof_specifier_argument = calloc(1, sizeof(struct typeof_specifier_argument));
        if (new_typeof_specifier_argument == NULL)
            throw;

        if (first_of_type_name(ctx))
        {
            new_typeof_specifier_argument->type_name = type_name(ctx);
        }
        else
        {
            /* the operand of typeof is analysed for its type only */
            ctx->unevaluated_operand_depth++;
            new_typeof_specifier_argument->expression = expression(ctx, true);
            ctx->unevaluated_operand_depth--;

            if (new_typeof_specifier_argument->expression == NULL)
                throw;

            // declarator_type_clear_name(new_typeof_specifier_argument->expression->type.declarator_type);
        }
    }
    catch
    {
        typeof_specifier_argument_delete(new_typeof_specifier_argument);
        new_typeof_specifier_argument = NULL;
    }

    return new_typeof_specifier_argument;
}

bool first_of_typeof_specifier(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    return ctx->current->type == TK_KEYWORD_TYPEOF ||
        ctx->current->type == TK_KEYWORD_TYPEOF_UNQUAL;
}

struct typeof_specifier* _Owner typeof_specifier(struct parser_ctx* ctx)
{
    struct typeof_specifier* _Owner p_typeof_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_typeof_specifier = calloc(1, sizeof(struct typeof_specifier));
        if (p_typeof_specifier == NULL)
            throw;

        p_typeof_specifier->first_token = ctx->current;

        const bool is_typeof_unqual = ctx->current->type == TK_KEYWORD_TYPEOF_UNQUAL;
        parser_match(ctx);
        if (parser_match_tk(ctx, '(') != 0)
        {
            throw;
        }

        struct typeof_specifier_argument* _Owner p_typeof_specifier_argument =
            typeof_specifier_argument(ctx);

        if (p_typeof_specifier_argument == NULL)
        {
            throw;
        }

        p_typeof_specifier->typeof_specifier_argument = p_typeof_specifier_argument;

        if (p_typeof_specifier->typeof_specifier_argument->expression)
        {
            if (type_is_bitfield(&p_typeof_specifier->typeof_specifier_argument->expression->object.type))
            {
                diagnostic(C_ERROR_TYPEOF_BITFIELD,
                    ctx,
                    p_typeof_specifier->typeof_specifier_argument->expression->first_token,
                    NULL,
                    "typeof cannot be used in a bit-field");
                throw;
            }
            p_typeof_specifier->type = type_dup(&p_typeof_specifier->typeof_specifier_argument->expression->object.type);
        }
        else if (p_typeof_specifier->typeof_specifier_argument->type_name)
        {
            if (type_is_bitfield(&p_typeof_specifier->typeof_specifier_argument->type_name->abstract_declarator->object.type))
            {
                diagnostic(C_ERROR_TYPEOF_BITFIELD,
                    ctx,
                    p_typeof_specifier->typeof_specifier_argument->type_name->first_token,
                    NULL,
                    "typeof cannot be used in a bit-field");
                throw;
            }
            p_typeof_specifier->type = type_dup(&p_typeof_specifier->typeof_specifier_argument->type_name->abstract_declarator->object.type);
        }

        if (type_is_array(&p_typeof_specifier->type) &&
            p_typeof_specifier->type.storage_class_specifier_flags & STORAGE_SPECIFIER_PARAMETER)
        {
            diagnostic(W_TYPEOF_ARRAY_PARAMETER, ctx, ctx->current, NULL, "typeof applied to an array parameter gives the adjusted pointer type");

            if (type_is_array(&p_typeof_specifier->type))
            {
                struct type t = type_param_array_to_pointer(&p_typeof_specifier->type);
                type_swap(&t, &p_typeof_specifier->type);
                type_destroy(&t);
            }
        }

        /*
           constexpr is a storage class of the operand, not part of its type
           (the type is already const): typeof_unqual(K) is not read-only
        */
        p_typeof_specifier->type.storage_class_specifier_flags &= ~STORAGE_SPECIFIER_CONSTEXPR;

        /* static, extern and thread_local also belong to the operand's declaration, not to its type */
        p_typeof_specifier->type.storage_class_specifier_flags &=
            ~(STORAGE_SPECIFIER_STATIC | STORAGE_SPECIFIER_CONSTEXPR_STATIC | STORAGE_SPECIFIER_EXTERN | STORAGE_SPECIFIER_THREAD_LOCAL);

        if (is_typeof_unqual)
        {
            type_remove_all_qualifiers(&p_typeof_specifier->type);
        }

        type_visit_to_mark_anonymous(&p_typeof_specifier->type);

        free(p_typeof_specifier->type.name_opt);
        p_typeof_specifier->type.name_opt = NULL;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_typeof_specifier->last_token = ctx->current;
        if (parser_match_tk(ctx, ')') != 0) throw;
    }
    catch
    {
        typeof_specifier_delete(p_typeof_specifier);
        p_typeof_specifier = NULL;
    }

    return p_typeof_specifier;
}

void typeof_specifier_argument_delete(struct typeof_specifier_argument* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->expression);
        type_name_delete(p->type_name);
        free(p);
    }
}

void typeof_specifier_delete(struct typeof_specifier* _Owner _Opt p)
{
    if (p)
    {
        typeof_specifier_argument_delete(p->typeof_specifier_argument);
        type_destroy(&p->type);
        free(p);
    }
}

void type_specifier_delete(struct type_specifier* _Owner _Opt p)
{
    if (p)
    {
        struct_or_union_specifier_release(p->struct_or_union_specifier);
        typeof_specifier_delete(p->typeof_specifier);
        enum_specifier_release(p->enum_specifier);
        atomic_type_specifier_delete(p->atomic_type_specifier);
        expression_delete(p->bitint_constant_expression);
        free(p);
    }
}

struct attribute* _Owner extended_decl_modifier_seq(struct parser_ctx* ctx)
{
    // https://learn.microsoft.com/en-us/cpp/cpp/declspec?view=msvc-170
    /*
    * extended-decl-modifier:
    *          align( number )
    *          allocate(" segname ")
    *          allocator
    *          appdomain
    *          code_seg(" segname ")
    *          deprecated
    *          dllimport
    *          dllexport
    *          empty_bases
    *          hybrid_patchable
    *          jitintrinsic
    *          naked
    *          noalias
    *          noinline
    *          noreturn
    *          nothrow
    *          novtable
    *          no_sanitize_address
    *          process
    *          property( { get=get-func-name | ,put=put-func-name } )
    *          restrict
    *          safebuffers
    *          selectany
    *          spectre(nomitigation)
    *          thread
    *          uuid(" ComObjectGUID ")
    */

    struct attribute* _Owner p_type_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_type_specifier = calloc(1, sizeof * p_type_specifier);
        if (p_type_specifier == NULL)
            throw;

        p_type_specifier->attribute_token = ctx->current;

        parser_match(ctx);

        if (strcmp(p_type_specifier->attribute_token->lexeme, "align") == 0)
        {
            parser_match(ctx); // (

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            int a = atoi(ctx->current->lexeme);
            if (a == 8)
                p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALIGN_8_FLAG;
            else if (a == 16)
                p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALIGN_16_FLAG;
            else if (a == 32)
                p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALIGN_32_FLAG;
            else if (a == 64)
                p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALIGN_64_FLAG;

            parser_match(ctx); // number
            parser_match(ctx); // )
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "allocate") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALLOCATE_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "allocator") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_ALLOCATOR_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "appdomain") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_APPDOMAIN_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "code_seg") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_CODE_SEG_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "deprecated") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_DEPRECATED_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "dllimport") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_DLLIMPORT_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "dllexport") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_DLLEXPORT_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "hybrid_patchable") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "no_init_all") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "jitintrinsic") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "intrin_type") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "naked") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "noalias") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "noinline") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "noreturn") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "nothrow") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "novtable") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "no_sanitize_address") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "process") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "property") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "restrict") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "safebuffers") == 0)
        {
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "selectany") == 0)
        {
            // https://learn.microsoft.com/en-us/cpp/cpp/selectany?view=msvc-170
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_SELECTANY_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "thread") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_SELECTANY_FLAG;
        }
        else if (strcmp(p_type_specifier->attribute_token->lexeme, "uuid") == 0)
        {
            p_type_specifier->msvc_declspec_flags |= MSVC_DECLSPEC_UUID_FLAG;
        }
        else
        {
            diagnostic(W_ATTRIBUTES,
                ctx,
                p_type_specifier->attribute_token,
                NULL,
                "unknown __declspec '%s'", p_type_specifier->attribute_token->lexeme);
        }

        int count = 1;
        while (ctx->current)
        {
            if (ctx->current->type == TK_LEFT_PARENTHESIS)
            {
                parser_match(ctx);
                count++;
            }
            else if (ctx->current->type == TK_RIGHT_PARENTHESIS)
            {
                if (count == 1)
                    break;
                count--;
                parser_match(ctx);
            }
            else
            {
                parser_match(ctx);
            }
        }
    }
    catch
    {
        attribute_delete(p_type_specifier);
        p_type_specifier = NULL;
    }
    return p_type_specifier;
}

struct attribute* _Owner msvc_declspec(struct parser_ctx* ctx)
{
    // https://learn.microsoft.com/en-us/cpp/cpp/declspec?view=msvc-170
    /*
    * __declspec ( extended-decl-modifier-seq )
    */
    struct attribute* _Owner p_decl_specifier = NULL;
    try
    {
        if (ctx->current == NULL || ctx->current->type != TK_KEYWORD_MSVC__DECLSPEC)
            throw;
        if (parser_match_tk(ctx, TK_KEYWORD_MSVC__DECLSPEC) != 0) throw;
        if (parser_match_tk(ctx, TK_LEFT_PARENTHESIS) != 0) throw;

        p_decl_specifier = extended_decl_modifier_seq(ctx);
        if (parser_match_tk(ctx, TK_RIGHT_PARENTHESIS) != 0) throw;
    }
    catch
    {
        attribute_delete(p_decl_specifier);
        p_decl_specifier = NULL;
    }
    return p_decl_specifier;
}

enum msvc_declspec_flags msvc_declspec_sequence_opt(struct parser_ctx* ctx)
{
    enum msvc_declspec_flags msvc_declspec_flags = MSVC_DECLSPEC_NONE;
    try
    {
        for (;;)
        {
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type != TK_KEYWORD_MSVC__DECLSPEC)
                return msvc_declspec_flags;

            struct attribute* _Owner p = msvc_declspec(ctx);
            if (p)
            {
                msvc_declspec_flags |= p->msvc_declspec_flags;
            }
            attribute_delete(p);

        }
    }
    catch
    {

    }
    return msvc_declspec_flags;
}

static void gcc_attribute(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Opt p_out)
{
    /*
    * attribute :
    * identifier
    * identifier()
    * identifier(attribute-argument-list)
    */

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (!token_is_identifier_or_keyword(ctx->current->type))
        {
            diagnostic(C_ERROR_UNEXPECTED,
                ctx,
                ctx->current,
                NULL,
                "expected identifier");
            throw;
        }

        /* the ones that change layout: packed, aligned, aligned(n) */
        const char* attribute_name = ctx->current->lexeme;
        const bool is_packed =
            strcmp(attribute_name, "packed") == 0 || strcmp(attribute_name, "__packed__") == 0;
        const bool is_aligned =
            strcmp(attribute_name, "aligned") == 0 || strcmp(attribute_name, "__aligned__") == 0;

        parser_match(ctx); // identifier

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (p_out != NULL && is_packed)
        {
            p_out->gcc_packed = true;
        }

        if (p_out != NULL && is_aligned)
        {
            /*
                aligned with no argument means the biggest alignment of the
                target - 16 on every target cake has
            */
            p_out->gcc_aligned = 16;
        }

        if (ctx->current->type == '(')
        {
            parser_match(ctx); // (
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (p_out != NULL && is_aligned &&
                (ctx->current->type == TK_PPNUMBER ||
                    ctx->current->type == TK_COMPILER_DECIMAL_CONSTANT))
            {
                p_out->gcc_aligned = atoi(ctx->current->lexeme);
            }

            int count = 1;
            for (;;)
            {
                if (ctx->current->type == ')')
                {
                    count--;

                    if (count == 0)
                        break;

                    parser_match(ctx);
                }
                else if (ctx->current->type == '(')
                {
                    count++;
                    parser_match(ctx); // (
                }
                else
                    parser_match(ctx); // (

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }
            }
            if (parser_match_tk(ctx, ')') != 0) throw;
        }
    }
    catch
    {
    }
}

static void gcc_attribute_list(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Opt p_out)
{
    /*
    * attribute-list:
    * empty
    * attribute
    * attribute-list, attribute
    */

    if (ctx->current == NULL)
    {
        unexpected_end_of_file(ctx);
        return;
    }

    if (ctx->current->type == ')')
        return;

    for (;;)
    {
        gcc_attribute(ctx, p_out);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            return;
        }

        if (ctx->current->type != ',')
            break;

        parser_match(ctx);
    }
}

void gcc_attribute_specifier_opt(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Opt p_out)
{
    /*
    * attribute-specifier:
    * __attribute__ (( attribute-list ))
    */

    if (ctx->current == NULL || ctx->current->type != TK_KEYWORD_GCC__ATTRIBUTE)
        return;

    try
    {
        parser_match(ctx);
        if (parser_match_tk(ctx, '(') != 0) throw;
        if (parser_match_tk(ctx, '(') != 0) throw;
        gcc_attribute_list(ctx, p_out);
        if (parser_match_tk(ctx, ')') != 0) throw;
        if (parser_match_tk(ctx, ')') != 0) throw;
    }
    catch
    {
    }
}

struct type_specifier* _Owner type_specifier(struct parser_ctx* ctx)
{
    /*
    * type-specifier:
    * void
    * char
    * short
    * int
    * long
    * float
    * double
    * signed
    * unsigned
    * _BitInt ( constant-expression )
    * bool                                  C23
    * _Complex
    * _Decimal32
    * _Decimal64
    * _Decimal128
    * atomic-type-specifier
    * struct-or-union-specifier
    * enum-specifier
    * typedef-name
    * typeof-specifier                      C23
    */

    struct type_specifier* _Owner p_type_specifier = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_type_specifier = calloc(1, sizeof * p_type_specifier);
        if (p_type_specifier == NULL)
            throw;

        switch (ctx->current->type)
        {
        case TK_KEYWORD_VOID:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_VOID;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_CHAR:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_CHAR;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_SHORT:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_SHORT;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_INT:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_INT;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_GCC__BUILTIN_VA_LIST:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_GCC__BUILTIN_VA_LIST;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_MSVC__INT8:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = object_type_to_type_specifier(ctx->options.platform.int8_type) & ~TYPE_SPECIFIER_SIGNED;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_MSVC__INT16:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = object_type_to_type_specifier(ctx->options.platform.int16_type);
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_MSVC__INT32:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = object_type_to_type_specifier(ctx->options.platform.int32_type);
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_MSVC__INT64:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = object_type_to_type_specifier(ctx->options.platform.int64_type);
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_GCC__INT128:
            if (ctx->options.platform.int128_n_bits < 128)
            {
                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "'__int128' is not supported on this target");
            }
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_INT128;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_LONG:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_LONG;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_FLOAT:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_FLOAT;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_DOUBLE:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_DOUBLE;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_SIGNED:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_SIGNED;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD_UNSIGNED:

            p_type_specifier->flags = TYPE_SPECIFIER_UNSIGNED;
            p_type_specifier->token = ctx->current;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD__BOOL:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_BOOL;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD__COMPLEX:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_COMPLEX;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD__DECIMAL32:
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_DECIMAL32;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD__DECIMAL64:
            p_type_specifier->flags = TYPE_SPECIFIER_DECIMAL64;
            p_type_specifier->token = ctx->current;
            parser_match(ctx);
            return p_type_specifier;

        case TK_KEYWORD__DECIMAL128:
            p_type_specifier->flags = TYPE_SPECIFIER_DECIMAL128;
            p_type_specifier->token = ctx->current;
            parser_match(ctx);
            return p_type_specifier;

        default:
            /* do nothing */
            break;
        }

        if (first_of_typeof_specifier(ctx))
        {
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_TYPEOF;
            p_type_specifier->typeof_specifier = typeof_specifier(ctx);
            if (p_type_specifier->typeof_specifier == NULL)
            {
                type_specifier_delete(p_type_specifier);
                return NULL;
            }

        }
        else if (first_of_atomic_type_specifier(ctx))
        {
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_ATOMIC;
            p_type_specifier->atomic_type_specifier = atomic_type_specifier(ctx);
            if (p_type_specifier->atomic_type_specifier == NULL)
            {
                type_specifier_delete(p_type_specifier);
                return NULL;
            }
        }
        else if (first_of_struct_or_union(ctx))
        {
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_STRUCT_OR_UNION;
            p_type_specifier->struct_or_union_specifier = struct_or_union_specifier(ctx);
            if (p_type_specifier->struct_or_union_specifier == NULL)
            {
                type_specifier_delete(p_type_specifier);
                return NULL;
            }
        }
        else if (first_of_enum_specifier(ctx))
        {
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_ENUM;
            p_type_specifier->enum_specifier = enum_specifier(ctx);
            if (p_type_specifier->enum_specifier == NULL)
            {
                type_specifier_delete(p_type_specifier);
                return NULL;
            }
        }
        else if (ctx->current->type == TK_KEYWORD__BITINT)
        {
            /* _BitInt ( constant-expression ) */
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_BITINT;
            parser_match(ctx);

            if (parser_match_tk(ctx, '(') != 0)
                throw;

            p_type_specifier->bitint_constant_expression = constant_expression(ctx, true, false);
            if (p_type_specifier->bitint_constant_expression == NULL)
                throw;

            if (object_has_constant_value(&p_type_specifier->bitint_constant_expression->object))
            {
                const long long width = object_to_signed_long_long(&p_type_specifier->bitint_constant_expression->object);

                /*
                  6.7.2: N is greater than zero. The signed form needs at least
                  two bits (checked in add_specifier, when we know the sign),
                  and the upper limit is our BITINT_MAXWIDTH.
                */
                if (width < 1)
                {
                    diagnostic(C_ERROR_INVALID_BITINT_WIDTH, ctx, p_type_specifier->token, NULL, "_BitInt width must be greater than zero");
                }
                else if (width > target_bitint_maxwidth(&ctx->options.platform))
                {
                    diagnostic(C_ERROR_INVALID_BITINT_WIDTH, ctx, p_type_specifier->token, NULL, "_BitInt width %lld exceeds the maximum supported width %d", width, target_bitint_maxwidth(&ctx->options.platform));
                }
                else
                {
                    p_type_specifier->bitint_width = (int)width;
                }
            }
            /* a non constant width was already reported by constant_expression */

            if (parser_match_tk(ctx, ')') != 0)
                throw;
        }
        else if (ctx->current->type == TK_IDENTIFIER)
        {
            p_type_specifier->token = ctx->current;
            p_type_specifier->flags = TYPE_SPECIFIER_TYPEDEF;

            p_type_specifier->typedef_declarator =
                find_declarator(ctx, ctx->current->lexeme, NULL);

            /* if we got here, it must already exist (reuse?) */
            assert(p_type_specifier->typedef_declarator != NULL);

            if (p_type_specifier->typedef_declarator)
                rename_record(&ctx->options, ctx->current, p_type_specifier->typedef_declarator->name_opt);

            if (p_type_specifier->typedef_declarator && find_definition_is_cursor(ctx, ctx->current))
            {
                find_definition_set(ctx, p_type_specifier->typedef_declarator->name_opt);
                throw; /* found: leave the parser like an error */
            }

            parser_match(ctx);
        }
        else
        {
            throw;
        }

    }
    catch
    {
        type_specifier_delete(p_type_specifier);
        p_type_specifier = NULL;
    }
    return p_type_specifier;
}

enum type_specifier_flags get_enum_type_specifier_flags(const struct enum_specifier* p_enum_specifier)
{
    if (p_enum_specifier->integer_type.type_specifier_flags != TYPE_SPECIFIER_NONE)
    {
        return p_enum_specifier->integer_type.type_specifier_flags;
    }

    const struct enum_specifier* p_complete_enum = get_complete_enum_specifier(p_enum_specifier);
    if (p_complete_enum)
    {
        return p_complete_enum->integer_type.type_specifier_flags;
    }
    return TYPE_SPECIFIER_NONE;
}

const struct enum_specifier* get_complete_enum_specifier(const struct enum_specifier* p_enum_specifier)
{
    if (p_enum_specifier->integer_type.type_specifier_flags != TYPE_SPECIFIER_NONE)
    {
        return p_enum_specifier;
    }
    else if (p_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->integer_type.type_specifier_flags != TYPE_SPECIFIER_NONE)
    {
        return p_enum_specifier->p_complete_enum_specifier;
    }
    else if (p_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier->integer_type.type_specifier_flags != TYPE_SPECIFIER_NONE)
    {
        return p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier;
    }

    return NULL;
}

const struct enum_specifier* get_enum_specifier_definition(const struct enum_specifier* p_enum_specifier)
{
    /*
    * The way cake find the complete struct is using one pass.. for this task is uses double indirection.
    * Then the result will be there at end of first pass.
    * This crazy code finds the complete definition of the struct if exists.
    */
    if (p_enum_specifier->enumerator_list.head)
    {
        /* p_struct_or_union_specifier is complete */
        return p_enum_specifier;
    }
    else if (p_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->enumerator_list.head)
    {
        /* p_struct_or_union_specifier is the first seem tag tag points directly to complete */
        return p_enum_specifier->p_complete_enum_specifier;
    }
    else if (p_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier &&
        p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier->enumerator_list.head)
    {
        /* all others points to the first seem that points to the complete */
        return p_enum_specifier->p_complete_enum_specifier->p_complete_enum_specifier;
    }

    return NULL;
}

struct struct_or_union_specifier* get_complete_struct_or_union_specifier(const struct struct_or_union_specifier* p_struct_or_union_specifier)
{
    /*
    * The way cake find the complete struct is using one pass.. for this task is uses double indirection.
    * Then the result will be there at end of first pass.
    * This crazy code finds the complete definition of the struct if exists.
    */

    if (p_struct_or_union_specifier->member_declaration_list.head)
    {
        /* p_struct_or_union_specifier is complete */
        return (struct struct_or_union_specifier*)p_struct_or_union_specifier;
    }
    else if (p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection &&
        p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection->member_declaration_list.head)
    {
        /* p_struct_or_union_specifier is the first seem tag tag points directly to complete */
        return (struct struct_or_union_specifier*)p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection; /* like strchr */
    }
    else if (p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection &&
        p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection->complete_struct_or_union_specifier_indirection &&
        p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection->complete_struct_or_union_specifier_indirection->member_declaration_list.head)
    {
        /* all others points to the first seem that points to the complete */
        return (struct struct_or_union_specifier*)p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection->complete_struct_or_union_specifier_indirection; /* like strchr */
    }

    return NULL;
}

struct struct_or_union_specifier* _Notnull _Owner struct_or_union_specifier_share(struct struct_or_union_specifier* p)
{
    p->ref_count++;
    return p; //lint 78
}

bool struct_or_union_specifier_is_union(const struct struct_or_union_specifier* p)
{
    return p->first_token->type == TK_KEYWORD_UNION;
}

void struct_or_union_specifier_release(struct struct_or_union_specifier* _Owner _Opt p)
{
    if (p)
    {
        p->ref_count--;
        if (p->ref_count > 0)
        {
            return; //lint 29 (not leak)
        }

        member_declaration_list_destroy(&p->member_declaration_list);
        attribute_specifier_sequence_delete(p->attribute_specifier_sequence_opt);
        free(p);
    }
}

/*
    struct __attribute__((packed)) X {...};  struct X {...} __attribute__((aligned(16)));
    Both spellings apply to the struct definition. Only a definition (with a
    body) takes them: on a bare "struct X" the attribute belongs to the
    declaration, not to the type.
*/
static void apply_gcc_struct_attributes(struct struct_or_union_specifier* p_struct,
                                        const struct attribute_specifier_sequence* _Opt p_attributes)
{
    if (p_attributes == NULL || p_struct->member_declaration_list.head == NULL)
        return;

    if (p_attributes->gcc_packed)
    {
        p_struct->pack_alignment = 1;
    }

    if (p_attributes->gcc_aligned > p_struct->aligned_attribute)
    {
        p_struct->aligned_attribute = p_attributes->gcc_aligned;
    }
}

struct struct_or_union_specifier* _Owner struct_or_union_specifier(struct parser_ctx* ctx)
{
    struct struct_or_union_specifier* _Owner p_struct_or_union_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_struct_or_union_specifier = calloc(1, sizeof * p_struct_or_union_specifier);
        if (p_struct_or_union_specifier == NULL)
            throw;
        p_struct_or_union_specifier->ref_count = 1;

        ctx->unique_tag_id++;
        p_struct_or_union_specifier->unique_id = ctx->unique_tag_id;

        if (ctx->current->type == TK_KEYWORD_STRUCT || ctx->current->type == TK_KEYWORD_UNION)
        {
            p_struct_or_union_specifier->first_token = ctx->current;
            parser_match(ctx);
        }
        else
        {
            throw;
        }

        assert(p_struct_or_union_specifier->attribute_specifier_sequence_opt == NULL);
        p_struct_or_union_specifier->attribute_specifier_sequence_opt = attribute_specifier_sequence_opt(ctx);

        struct struct_or_union_specifier* p_first_tag_in_this_scope = NULL;

        /* C23 6.2.7 (N3037): a definition with the same tag and content as this one is the same type (issue #187) */
        struct struct_or_union_specifier* p_previous_definition = NULL;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == TK_IDENTIFIER)
        {
            p_struct_or_union_specifier->tagtoken = ctx->current;
            snprintf(p_struct_or_union_specifier->tag_name,
                sizeof p_struct_or_union_specifier->tag_name,
                "%s",
                p_struct_or_union_specifier->tagtoken->lexeme);

            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            const bool is_struct_definition = (ctx->current->type == '{');

            /*
              Structure, union, and enumeration tags have scope that begins just after the
              appearance of the tag in a type specifier that declares the tag.
            */

            struct map_entry* p_entry = hashmap_find(&ctx->scopes.tail->tags, p_struct_or_union_specifier->tagtoken->lexeme);
            if (p_entry)
            {
                /* this tag already exists in this scope */
                if (p_entry->type == TAG_TYPE_STRUCT_OR_UNION_SPECIFIER)
                {
                    assert(p_entry->data.p_struct_or_union_specifier != NULL);
                    if (p_struct_or_union_specifier->first_token->type ==
                        p_entry->data.p_struct_or_union_specifier->first_token->type) //lint 33 assert line 6844
                    {
                        p_first_tag_in_this_scope = p_entry->data.p_struct_or_union_specifier;
                        p_struct_or_union_specifier->first_tag_token = p_first_tag_in_this_scope->first_tag_token; //lint 33 assert line 6844
                        p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection = p_first_tag_in_this_scope;
                        p_previous_definition = get_complete_struct_or_union_specifier(p_first_tag_in_this_scope); //lint 35 assert line 6844
                    }
                    else
                    {
                        diagnostic(C_ERROR_TAG_TYPE_DOES_NOT_MATCH_PREVIOUS_DECLARATION,
                            ctx,
                            p_struct_or_union_specifier->tagtoken,
                            NULL,
                            "use of '%s' with tag type that does not match previous declaration",
                            p_struct_or_union_specifier->tagtoken->lexeme);
                    }
                }
                else
                {
                    diagnostic(C_ERROR_TAG_TYPE_DOES_NOT_MATCH_PREVIOUS_DECLARATION,
                        ctx,
                        p_struct_or_union_specifier->tagtoken,
                        NULL,
                        "use of '%s' with tag type that does not match previous declaration",
                        p_struct_or_union_specifier->tagtoken->lexeme);
                }
            }
            else
            {
                if (is_struct_definition)
                {
                    /* the tag is not in this scope yet, so this finds the definition in an enclosing scope, if any */
                    struct struct_or_union_specifier* p_outer = find_struct_or_union_specifier(ctx, p_struct_or_union_specifier->tagtoken->lexeme);
                    if (p_outer && p_outer->first_token->type == p_struct_or_union_specifier->first_token->type)
                    {
                        p_previous_definition = get_complete_struct_or_union_specifier(p_outer);
                    }

                    struct hash_item_set item = { 0 };
                    item.p_struct_or_union_specifier = struct_or_union_specifier_share(p_struct_or_union_specifier);
                    hashmap_set(&ctx->scopes.tail->tags,
                        p_struct_or_union_specifier->tagtoken->lexeme,
                        &item);
                    hash_item_set_destroy(&item);
                    p_struct_or_union_specifier->first_tag_token = p_struct_or_union_specifier->tagtoken;
                    p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection = p_struct_or_union_specifier;
                }
                else
                {

                    /*
                    * tag does not exist in the current scope, let search on upper scopes
                    */
                    struct struct_or_union_specifier* p_first_tag_previous_scopes = find_struct_or_union_specifier(ctx, p_struct_or_union_specifier->tagtoken->lexeme);
                    if (p_first_tag_previous_scopes == NULL)
                    {
                        /* tag not found; this is its first appearance */

                        p_struct_or_union_specifier->scope_level = ctx->scopes.tail->scope_level;

                        struct hash_item_set item = { 0 };
                        item.p_struct_or_union_specifier = struct_or_union_specifier_share(p_struct_or_union_specifier);
                        hashmap_set(&ctx->scopes.tail->tags,
                            p_struct_or_union_specifier->tagtoken->lexeme,
                            &item);
                        hash_item_set_destroy(&item);
                        p_struct_or_union_specifier->first_tag_token = p_struct_or_union_specifier->tagtoken;
                    }
                    else
                    {
                        p_struct_or_union_specifier->first_tag_token = p_first_tag_previous_scopes->first_tag_token;
                        if (p_first_tag_previous_scopes->first_token->type ==
                            p_struct_or_union_specifier->first_token->type)
                        {
                            /* tag already exists in some scope */
                            p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection = p_first_tag_previous_scopes;
                        }

                        /* a tag defined in a parameter list is visible only inside that prototype and its function body */
                        if (p_first_tag_previous_scopes->p_parameters_scope_opt)
                        {
                            bool inside_function = false;
                            for (struct scope* p_scope = ctx->scopes.tail; p_scope; p_scope = p_scope->previous)
                            {
                                if (p_scope == p_first_tag_previous_scopes->p_parameters_scope_opt)
                                {
                                    inside_function = true;
                                }
                            }

                            if (!inside_function)
                            {
                                diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE,
                                    ctx,
                                    p_struct_or_union_specifier->tagtoken,
                                    NULL,
                                    "'%s %s' was defined inside a parameter list and is not visible here",
                                    p_struct_or_union_specifier->first_token->lexeme,
                                    p_struct_or_union_specifier->tag_name);
                            }
                        }
                    }
                }
            }

        }
        else
        {
            /* struct without a tag; generate one */
            snprintf(p_struct_or_union_specifier->tag_name, sizeof p_struct_or_union_specifier->tag_name, CAKE_GENERATED_TAG_PREFIX "%d", ctx->anonymous_struct_count++);
            p_struct_or_union_specifier->has_anonymous_tag = true;
            p_struct_or_union_specifier->scope_level = ctx->scopes.tail->scope_level;

            struct hash_item_set item = { 0 };
            item.p_struct_or_union_specifier = struct_or_union_specifier_share(p_struct_or_union_specifier);
            hashmap_set(&ctx->scopes.tail->tags, p_struct_or_union_specifier->tag_name, &item);
            hash_item_set_destroy(&item);
        }

        if (ctx->current->type == '{')
        {
            /* this is the complete struct */
            struct struct_or_union_specifier* first = find_struct_or_union_specifier(ctx, p_struct_or_union_specifier->tag_name);

            if (first)
            {
                /* The first tag (will the one at symbol table) will point to the complete struct */
                first->complete_struct_or_union_specifier_indirection = p_struct_or_union_specifier;
            }

            if (p_struct_or_union_specifier->tagtoken)
                naming_convention_struct_tag(ctx, p_struct_or_union_specifier->tagtoken);


            struct token* firsttoken = ctx->current;

            format_align_own_line_brace_if_present(ctx, firsttoken);
            ctx->format_indent_level++;
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type != '}') /* not official extensions yet..missing sizeof etc */
            {
                p_struct_or_union_specifier->pack_alignment = ctx->pack_alignment;
                struct member_declaration_list list = member_declaration_list(ctx, p_struct_or_union_specifier);
                member_declaration_list_swap(&p_struct_or_union_specifier->member_declaration_list, &list);
                member_declaration_list_destroy(&list);

                /* an empty struct is not allowed */
                if (p_struct_or_union_specifier->member_declaration_list.head == NULL) throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_struct_or_union_specifier->member_declaration_list.first_token = firsttoken;
            p_struct_or_union_specifier->last_token = ctx->current;
            p_struct_or_union_specifier->member_declaration_list.last_token = ctx->current;

            apply_gcc_struct_attributes(p_struct_or_union_specifier,
                                        p_struct_or_union_specifier->attribute_specifier_sequence_opt); //lint 31 BUG in flow

            const bool is_same_content = p_previous_definition &&
                struct_or_union_specifier_is_same_content(p_previous_definition, p_struct_or_union_specifier);

            /* -find-declaration, -rename, -find-usages: a member of a same content definition is the previous one */
            bool member_found = false;
            struct member_declaration* p_member_declaration = p_struct_or_union_specifier->member_declaration_list.head;
            while (p_member_declaration)
            {
                struct member_declarator* p_member_declarator =
                    p_member_declaration->member_declarator_list_opt ? p_member_declaration->member_declarator_list_opt->head : NULL;
                while (p_member_declarator)
                {
                    const struct token* p_member_name = p_member_declarator->declarator ? p_member_declarator->declarator->name_opt : NULL;
                    if (p_member_name)
                    {
                        const struct token* p_member_identity = p_member_name;
                        if (is_same_content && p_previous_definition)
                        {
                            int member_index = 0;
                            struct member_declarator* p_previous_member =
                                find_member_declarator(&p_previous_definition->member_declaration_list, p_member_name->lexeme, &member_index);
                            p_member_identity = p_previous_member && p_previous_member->declarator ? p_previous_member->declarator->name_opt : NULL;
                        }

                        rename_record(&ctx->options, p_member_name, p_member_identity);
                        if (options_find_wants_declaration(&ctx->options) && find_definition_is_cursor(ctx, p_member_name))
                        {
                            ctx->find_definition_is_declaration = true;
                            find_definition_set(ctx, p_member_identity);
                            member_found = true;
                        }
                    }
                    p_member_declarator = p_member_declarator->next;
                }
                p_member_declaration = p_member_declaration->next;
            }

            if (member_found)
            {
                /* found: leave the parser like an error */
                throw;
            }

            if (is_same_content && p_previous_definition)
            {
                /* same type: from here on this is just a reference to the previous definition, as in 'struct X b;' */
                struct member_declaration_list empty = { 0 };
                member_declaration_list_swap(&p_struct_or_union_specifier->member_declaration_list, &empty);
                member_declaration_list_destroy(&empty);

                p_struct_or_union_specifier->complete_struct_or_union_specifier_indirection = p_previous_definition;
                p_struct_or_union_specifier->first_tag_token = p_previous_definition->first_tag_token;
                if (first)
                {
                    first->complete_struct_or_union_specifier_indirection = p_previous_definition;
                }
            }
            else
            {
                if (p_previous_definition && p_first_tag_in_this_scope)
                {
                    diagnostic(C_ERROR_TAG_REDEFINITION,
                        ctx,
                        p_struct_or_union_specifier->tagtoken,
                        NULL,
                        "redefinition of '%s %s' with different content",
                        p_struct_or_union_specifier->first_token->lexeme,
                        p_struct_or_union_specifier->tag_name);
                }

            }

            ctx->format_indent_level--;
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
            format_align_own_line_brace_if_present(ctx, ctx->current);

            if (parser_match_tk(ctx, '}') != 0)
                throw;
        }
        else
        {
            p_struct_or_union_specifier->last_token = ctx->current;
        }

        struct struct_or_union_specifier* p_complete =
            get_complete_struct_or_union_specifier(p_struct_or_union_specifier);

        /* check if complete struct is deprecated */
        if (p_complete)
        {
            if (p_complete->attribute_specifier_sequence_opt &&
                p_complete->attribute_specifier_sequence_opt->attributes_flags & STD_ATTRIBUTE_DEPRECATED)
            {
                /* extract optional reason from [[deprecated("reason")]] */
                const char* deprecated_reason = NULL;
                const struct attribute_specifier* p_as = p_complete->attribute_specifier_sequence_opt->head;
                while (p_as && deprecated_reason == NULL)
                {
                    if (p_as->attribute_list)
                    {
                        const struct attribute* p_a = p_as->attribute_list->head;
                        while (p_a)
                        {
                            if ((p_a->attributes_flags & STD_ATTRIBUTE_DEPRECATED) &&
                                p_a->attribute_argument_clause &&
                                p_a->attribute_argument_clause->p_balanced_token_sequence &&
                                p_a->attribute_argument_clause->p_balanced_token_sequence->head)
                            {
                                deprecated_reason = p_a->attribute_argument_clause->p_balanced_token_sequence->head->token->lexeme;
                            }
                            p_a = p_a->next;
                        }
                    }
                    p_as = p_as->next;
                }

                if (p_struct_or_union_specifier->tagtoken)
                {
                    if (deprecated_reason)
                        diagnostic(W_DEPRECATED, ctx, p_struct_or_union_specifier->first_token, NULL, "'%s' is deprecated: %s", p_struct_or_union_specifier->tagtoken->lexeme, deprecated_reason);
                    else
                        diagnostic(W_DEPRECATED, ctx, p_struct_or_union_specifier->first_token, NULL, "'%s' is deprecated", p_struct_or_union_specifier->tagtoken->lexeme);
                }
                else
                {
                    if (deprecated_reason)
                        diagnostic(W_DEPRECATED, ctx, p_struct_or_union_specifier->first_token, NULL, "deprecated: %s", deprecated_reason);
                    else
                        diagnostic(W_DEPRECATED, ctx, p_struct_or_union_specifier->first_token, NULL, "deprecated");
                }
            }
        }
    }
    catch
    {
        struct_or_union_specifier_release(p_struct_or_union_specifier);
        p_struct_or_union_specifier = NULL;
    }

    if (p_struct_or_union_specifier && p_struct_or_union_specifier->tagtoken)
    {
        /* -find-declaration, -rename, -find-usages: first_tag_token is the identity */
        rename_record(&ctx->options, p_struct_or_union_specifier->tagtoken, p_struct_or_union_specifier->first_tag_token);

        /* -find-definition, searching by name: the struct or union with members */
        if (ctx->options.find_definition_name_is_tag &&
            ctx->p_find_definition == NULL &&
            p_struct_or_union_specifier->member_declaration_list.head &&
            strcmp(p_struct_or_union_specifier->tagtoken->lexeme, ctx->options.find_definition_name) == 0)
        {
            ctx->p_find_definition = p_struct_or_union_specifier->tagtoken;
        }

        if (find_definition_is_cursor(ctx, p_struct_or_union_specifier->tagtoken))
        {
            if (options_find_wants_declaration(&ctx->options))
            {
                ctx->find_definition_is_declaration = true;
                find_definition_set(ctx, p_struct_or_union_specifier->first_tag_token);
            }
            else
            {
                const struct struct_or_union_specifier* p_complete = get_complete_struct_or_union_specifier(p_struct_or_union_specifier);
                if (p_complete && p_complete->tagtoken)
                {
                    find_definition_set(ctx, p_complete->tagtoken);
                }
                else
                {
                    /* not complete in this file: the definition is searched by name in the other files */
                    ctx->find_definition_is_declaration = true;
                    ctx->find_definition_is_tag = true;
                    find_definition_set(ctx, p_struct_or_union_specifier->first_tag_token);
                }
            }

            /* found: leave the parser like an error */
            struct_or_union_specifier_release(p_struct_or_union_specifier);
            p_struct_or_union_specifier = NULL;
        }
    }

    return p_struct_or_union_specifier;
}

struct member_declarator* _Owner member_declarator(
    struct parser_ctx* ctx,
    struct struct_or_union_specifier* p_struct_or_union_specifier, /* not const */
    const struct specifier_qualifier_list* p_specifier_qualifier_list)
{
    /*
    * member-declarator:
    * declarator
    * declaratoropt : constant-expression
    */
    struct member_declarator* _Owner p_member_declarator = NULL;
    try
    {
        p_member_declarator = calloc(1, sizeof(struct member_declarator));
        if (p_member_declarator == NULL) throw;

        struct token* p_token_name = NULL;

        p_member_declarator->declarator = declarator(ctx, p_specifier_qualifier_list, /* declaration_specifiers */ NULL, false, &p_token_name);
        if (p_member_declarator->declarator == NULL) throw;

        p_member_declarator->declarator->name_opt = p_token_name;
        p_member_declarator->declarator->specifier_qualifier_list = p_specifier_qualifier_list;

        struct type t = make_type_using_declarator(ctx, p_member_declarator->declarator);
        type_swap(&p_member_declarator->declarator->object.type, &t);
        type_destroy(&t);

        check_array_bracket_qualifiers(ctx,
                                       &p_member_declarator->declarator->object.type,
                                       false,
                                       p_member_declarator->declarator->first_token_opt);

        if (type_is_function(&p_member_declarator->declarator->object.type))
        {
            // A structure or union shall not contain a member with incomplete
            // or function type

            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;

            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_FUNCTION_CANNOT_BE_MEMBER,
                ctx,
                p_token,
                NULL,
                "members having a function type are not allowed");
        }

        if (type_is_incomplete(&p_member_declarator->declarator->object.type))
        {
            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;

            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE,
                ctx,
                p_token,
                NULL,
                "member '%s' has incomplete type",
                p_member_declarator->declarator->name_opt ? p_member_declarator->declarator->name_opt->lexeme : "");
        }

        if ((p_member_declarator->declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_RESTRICT) &&
            !(p_member_declarator->declarator->object.type.type_qualifier_flags & TYPE_QUALIFIER_ARRAY_BRACKET) /*error 1000*/ &&
            !type_is_pointer(&p_member_declarator->declarator->object.type))
        {
            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;

            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_RESTRICT_ON_NON_POINTER_TYPE,
                ctx,
                p_token,
                NULL,
                "'restrict' qualifier can only be applied to a pointer type");
        }

        if (struct_or_union_specifier_is_union(p_struct_or_union_specifier) &&
            type_is_array_of_unknown_size(&p_member_declarator->declarator->object.type))
        {
#if 0  /* MSVC and windows headers have it */
            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;

            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_FLEXIBLE_ARRAY_MEMBER_IN_UNION,
                ctx,
                p_token,
                NULL,
                "a flexible array member is not allowed in a union");
#endif
        }

        if (type_is_vm(&p_member_declarator->declarator->object.type))
        {
            /*
            * A member of a structure or union may have any complete
            * object type other than a variably modified type
            */

            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;
            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_VARIABLY_MODIFIED_MEMBER,
                ctx,
                p_token,
                NULL,
                "a variably modified type cannot be a member of a structure or union");

            throw;
        }

        if (type_is_pointer(&p_member_declarator->declarator->object.type) &&
            declarator_has_vm_type(p_member_declarator->declarator))
        {
            /*
            * C11 §6.7.6p3 / C23 §6.7.7p3:
            * A variably modified type cannot appear as a struct or union
            * member because the struct itself may have static storage
            * duration.
            *
            * Example:
            *   int n;
            *   struct X { int (*a)[n]; };  // error: VM member
            */
            struct token* p_token =
                p_member_declarator->declarator->first_token_opt;

            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_STORAGE_SIZE,
                ctx,
                p_token,
                NULL,
                "a variably modified type cannot be a member of a structure or union");

            throw;
        }

        /* extension */
        if (type_is_owner(&p_member_declarator->declarator->object.type))
        {
            /* having at least one _Owner member makes the struct type _Owner by default */
            p_struct_or_union_specifier->is_owner = true;
        }

        if (p_member_declarator->declarator->name_opt)
            naming_convention_struct_member(ctx, p_member_declarator->declarator->name_opt);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == ':')
        {
            if (!type_is_integer(&p_member_declarator->declarator->object.type))
            {
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_member_declarator->declarator->first_token_opt,
                    NULL,
                    "bit-field must be integer type");
            }

            size_t sz = 0;
            enum sizeof_result r = type_get_sizeof(&p_member_declarator->declarator->object.type, &sz, &ctx->options.platform);
            if (r != SIZEOF_RESULT_OK)
                throw;
            sz = sz * CHAR_BIT;

            parser_match(ctx);
            p_member_declarator->constant_expression = constant_expression(ctx, true, false);
            if (p_member_declarator->constant_expression == NULL)
                throw;

            if (!type_is_integer(&p_member_declarator->constant_expression->object.type))
            {
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_member_declarator->constant_expression->first_token,
                    NULL,
                    "bit-field width must be an integer constant expression");
            }

            long long bit_field_width =
                object_to_signed_long_long(&p_member_declarator->constant_expression->object);

            if (bit_field_width < 0)
            {
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_member_declarator->constant_expression->first_token,
                    NULL,
                    "bit-field width must be zero or positive");
            }

            if (bit_field_width > (long long)sz)
            {
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_member_declarator->constant_expression->first_token,
                    NULL,
                    "width of bit-field (%zu) exceeds type size (%zu)", bit_field_width, sz);
            }

            if (bit_field_width == 0 && p_member_declarator->declarator->name_opt)
            {
                diagnostic(C_ERROR_STORAGE_SIZE,
                    ctx,
                    p_member_declarator->constant_expression->first_token,
                    NULL,
                    "named bit field cannot have zero width");
            }

            if (p_member_declarator->declarator->object.type.alignment_specifier_flags != 0)
            {
                diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_ON_BITFIELD,
                    ctx,
                    p_member_declarator->declarator->first_token_opt,
                    NULL,
                    "alignment specifier cannot be used in a bit-field declaration");
            }

            /* adjust the type to be bitfield */
            p_member_declarator->declarator->object.type.array_num_elements = (size_t)bit_field_width;
            p_member_declarator->declarator->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_BITFIELD;
        }
    }
    catch
    {
        member_declarator_delete(p_member_declarator);
        p_member_declarator = NULL;
    }
    return p_member_declarator;
}

void member_declarator_delete(struct member_declarator* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->constant_expression);
        assert(p->next == NULL);
        declarator_release(p->declarator);
        free(p); //lint 29 assert line 7459
    }
}

void member_declarator_list_add(struct member_declarator_list* list, struct member_declarator* _Owner p_item)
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

void member_declarator_list_delete(struct member_declarator_list* _Owner _Opt p)
{
    if (p)
    {
        struct member_declarator* _Owner item = p->head;
        while (item)
        {
            struct member_declarator* _Owner next = item->next;
            item->next = NULL;
            member_declarator_delete(item);
            item = next;
        }
        free(p);
    }
}

struct member_declarator_list* _Owner member_declarator_list(
    struct parser_ctx* ctx,
    struct struct_or_union_specifier* p_struct_or_union_specifier,
    const struct specifier_qualifier_list* p_specifier_qualifier_list)
{
    struct member_declarator_list* _Owner p_member_declarator_list = calloc(1, sizeof(struct member_declarator_list));
    try
    {
        if (p_member_declarator_list == NULL) throw;

        struct member_declarator* _Owner p_member_declarator = member_declarator(ctx, p_struct_or_union_specifier, p_specifier_qualifier_list);
        if (p_member_declarator == NULL) throw;

        member_declarator_list_add(p_member_declarator_list, p_member_declarator);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        while (ctx->current->type == ',')
        {
            check_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx);

            struct member_declarator* _Owner p_member_declarator2 = member_declarator(ctx, p_struct_or_union_specifier, p_specifier_qualifier_list);
            if (p_member_declarator2 == NULL) throw;

            member_declarator_list_add(p_member_declarator_list, p_member_declarator2);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
    }
    catch
    {
        member_declarator_list_delete(p_member_declarator_list);
        p_member_declarator_list = NULL;
    }

    return p_member_declarator_list;
}

void member_declaration_list_add(struct member_declaration_list* list, struct member_declaration* _Owner p_item)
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

void member_declaration_list_swap(struct member_declaration_list* a, struct member_declaration_list* b)
{
    struct member_declaration_list temp = *a;
    *a = *b;
    *b = temp;
}

void member_declaration_list_destroy(_Dtor struct member_declaration_list* p)
{
    struct member_declaration* _Owner item = p->head;
    while (item)
    {
        struct member_declaration* _Owner next = item->next;
        item->next = NULL;
        member_declaration_delete(item);
        item = next;
    }
}

struct member_declaration_list member_declaration_list(struct parser_ctx* ctx, struct struct_or_union_specifier* p_struct_or_union_specifier)
{
    struct member_declaration_list list = { 0 };
    // member_declaration
    // member_declaration_list member_declaration

    struct member_declaration* _Owner p_member_declaration = NULL;

    try
    {
        if (ctx->current)
            check_indentation_style(ctx, ctx->current);

        p_member_declaration = member_declaration(ctx, p_struct_or_union_specifier);

        if (p_member_declaration == NULL)
            throw;

        member_declaration_list_add(&list, p_member_declaration);
        p_member_declaration = NULL; /* MOVED */

        while (ctx->current && ctx->current->type != '}')
        {
            check_indentation_style(ctx, ctx->current);

            p_member_declaration = member_declaration(ctx, p_struct_or_union_specifier);
            if (p_member_declaration == NULL)
                throw;
            member_declaration_list_add(&list, p_member_declaration);
            p_member_declaration = NULL; /* MOVED */
        }
    }
    catch
    {
        member_declaration_list_destroy(&list);
        list = (struct member_declaration_list){ 0 };
    }

    return list;
}

void member_declaration_delete(struct member_declaration* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        specifier_qualifier_list_delete(p->specifier_qualifier_list);
        member_declarator_list_delete(p->member_declarator_list_opt);
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        static_assertion_delete(p->static_assertion);
        pragma_declaration_delete(p->pragma_declaration);
        free(p); //lint 29 assert line 7621
    }
}

struct member_declaration* _Owner member_declaration(struct parser_ctx* ctx,
    struct struct_or_union_specifier* p_struct_or_union_specifier)
{
    struct member_declaration* _Owner p_member_declaration = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_member_declaration = calloc(1, sizeof(struct member_declaration));
        if (p_member_declaration == NULL)
            throw;

        struct token* const p_member_first_token = ctx->current;

        // attribute_specifier_sequence_opt specifier_qualifier_list member_declarator_list_opt ';'
        // static_assertion
        if (ctx->current->type == TK_KEYWORD__STATIC_ASSERT)
        {
            p_member_declaration->static_assertion = static_assertion(ctx);
        }
        else if (ctx->current->type == TK_PRAGMA)
        {
            p_member_declaration->pragma_declaration = pragma_declaration(ctx);
        }
        else
        {
            assert(p_member_declaration->p_attribute_specifier_sequence == NULL);
            p_member_declaration->p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);

            p_member_declaration->specifier_qualifier_list = specifier_qualifier_list(ctx);

            if (p_member_declaration->specifier_qualifier_list == NULL)
            {
                throw;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type != ';')
            {
                p_member_declaration->member_declarator_list_opt = member_declarator_list(ctx,
                    p_struct_or_union_specifier,
                    p_member_declaration->specifier_qualifier_list);
                if (p_member_declaration->member_declarator_list_opt == NULL) throw;

                /*
                    __attribute__((packed)) int a, b;  and  int __attribute__((packed)) a, b;
                    apply to every declarator of the member declaration
                */
                const struct attribute_specifier_sequence* p_leading =
                    p_member_declaration->p_attribute_specifier_sequence;
                const struct attribute_specifier_sequence* p_after_type =
                    p_member_declaration->specifier_qualifier_list->p_attribute_specifier_sequence;

                for (struct member_declarator* md = p_member_declaration->member_declarator_list_opt->head;
                     md != NULL;
                     md = md->next)
                {
                    if (md->declarator == NULL)
                        continue;

                    if ((p_leading && p_leading->gcc_packed) || (p_after_type && p_after_type->gcc_packed))
                        md->declarator->gcc_packed = true;

                    /*
                        MSVC has no per-member packed: the generated code cannot
                        reproduce this layout there (see codegen).
                    */
                    if (md->declarator->gcc_packed &&
                        ctx->options.platform.code_msvc_like_no_member_packed)
                    {
                        diagnostic(W_ATTRIBUTES, ctx,
                            md->declarator->name_opt ? md->declarator->name_opt : md->declarator->first_token_opt,
                            NULL,
                            "__attribute__((packed)) on a member has no MSVC equivalent; use #pragma pack or pack the whole struct");
                    }

                    if (p_leading && p_leading->gcc_aligned > md->declarator->gcc_aligned)
                        md->declarator->gcc_aligned = p_leading->gcc_aligned;
                    if (p_after_type && p_after_type->gcc_aligned > md->declarator->gcc_aligned)
                        md->declarator->gcc_aligned = p_after_type->gcc_aligned;
                }
            }
            else if (p_member_declaration->specifier_qualifier_list->struct_or_union_specifier == NULL &&
                p_member_declaration->specifier_qualifier_list->enum_specifier == NULL)
            {
                /* cake/MSVC extension */
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            report_misplaced_opt(ctx, p_member_first_token);
            check_no_space_before_semicolon_style(ctx, ctx->current);
            if (parser_match_tk(ctx, ';') != 0)
                throw;
        }
    }
    catch
    {
        member_declaration_delete(p_member_declaration);
        p_member_declaration = NULL;
    }
    return p_member_declaration;
}

struct member_declarator* find_member_declarator(struct member_declaration_list* list,
    const char* name,
    int* p_member_index)
{
    if (list->head == NULL)
        return NULL;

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
                    if (p_member_declarator->declarator->name_opt && strcmp(p_member_declarator->declarator->name_opt->lexeme, name) == 0)
                    {
                        return p_member_declarator;
                    }
                }

                (*p_member_index)++;
                p_member_declarator = p_member_declarator->next;
            }
        }
        else
        {
            if (p_member_declaration->specifier_qualifier_list &&
                p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
            {
                struct struct_or_union_specifier* p_complete =
                    get_complete_struct_or_union_specifier(p_member_declaration->specifier_qualifier_list->struct_or_union_specifier);

                if (p_complete)
                {
                    p_member_declarator = find_member_declarator(&p_complete->member_declaration_list, name, p_member_index);
                    if (p_member_declarator)
                        return p_member_declarator;
                }
            }

        }

        p_member_declaration = p_member_declaration->next;
    }
    return NULL;
}

static struct member_declarator* find_member_declarator_by_index_core(struct member_declaration_list* list, int member_index, int* p_count)
{
    if (list->head == NULL)
        return NULL;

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
                        return p_member_declarator;
                    }
                }
                (*p_count)++;
                p_member_declarator = p_member_declarator->next;
            }
        }
        else
        {
            if (p_member_declaration->specifier_qualifier_list &&
                p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
            {
                struct member_declaration_list* p_member_declaration_list =
                    &p_member_declaration->specifier_qualifier_list->struct_or_union_specifier->member_declaration_list;

                p_member_declarator = find_member_declarator_by_index_core(p_member_declaration_list, member_index, p_count);
                if (p_member_declarator)
                    return p_member_declarator;
            }
        }

        p_member_declaration = p_member_declaration->next;
    }
    return NULL;
}

struct member_declarator* find_member_declarator_by_index(struct member_declaration_list* list, int member_index)
{
    int count = 0;
    return find_member_declarator_by_index_core(list, member_index, &count);
}

static const struct object* find_object_declarator_by_index_core_const(const struct object* p_object0, struct member_declaration_list* list, int member_index, int* p_count)
{
    const struct object* p_object = object_is_reference(p_object0) ? object_get_referenced(p_object0) : p_object0;

    if (list->head == NULL)
        return NULL;

    if (p_object->members.head == NULL)
    {
        return NULL;
    }

    const struct object* p_member_object = p_object->members.head;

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
                        return p_member_object;
                    }
                }
                (*p_count)++;
                p_member_declarator = p_member_declarator->next;
                if (p_member_object == NULL)
                {
                    // BUG
                    return NULL;
                }
                p_member_object = p_member_object->next;
            }
        }
        else if (p_member_declaration->specifier_qualifier_list)
        {
            if (p_member_object == NULL)
            {
                // BUG
                return NULL;
            }

            if (p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
            {
                struct member_declaration_list* p_member_declaration_list =
                    &p_member_declaration->specifier_qualifier_list->struct_or_union_specifier->member_declaration_list;

                const struct object* p_member_object2 = find_object_declarator_by_index_core_const(p_member_object, p_member_declaration_list, member_index, p_count);
                if (p_member_object2)
                    return p_member_object2;

            }
            p_member_object = p_member_object->next;
        }

        p_member_declaration = p_member_declaration->next;
    }
    return NULL;
}

static struct object* find_object_declarator_by_index_core(const struct object* p_object0, struct member_declaration_list* list, int member_index, int* p_count)
{
    return (struct object*)find_object_declarator_by_index_core_const(p_object0, list, member_index, p_count);
}

struct object* find_object_declarator_by_index(const struct object* p_object, struct member_declaration_list* list, int member_index)
{
    int count = 0;
    return find_object_declarator_by_index_core(p_object, list, member_index, &count);
}

void specifier_qualifier_list_add(struct specifier_qualifier_list* list, struct type_specifier_qualifier* _Owner p_item)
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

void specifier_qualifier_list_delete(struct specifier_qualifier_list* _Owner _Opt p)
{
    if (p)
    {
        struct type_specifier_qualifier* _Owner item = p->head;
        while (item)
        {
            struct type_specifier_qualifier* _Owner next = item->next;
            item->next = NULL;
            type_specifier_qualifier_delete(item);
            item = next;
        }

        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);

        free(p);
    }
}

struct specifier_qualifier_list* _Owner specifier_qualifier_list(struct parser_ctx* ctx)
{
    struct specifier_qualifier_list* _Owner p_specifier_qualifier_list = NULL;
    try
    {
        if (!first_of_type_specifier_qualifier(ctx))
        {
            diagnostic(C_ERROR_MISSING_ENUM_TAG_NAME, ctx, ctx->current, NULL, "type specifier or qualifier expected");
            throw;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_specifier_qualifier_list = calloc(1, sizeof(struct specifier_qualifier_list));
        if (p_specifier_qualifier_list == NULL)
            throw;

        /*
        * type_specifier_qualifier attribute_specifier_sequence_opt
        * type_specifier_qualifier specifier_qualifier_list
        */

        p_specifier_qualifier_list->first_token = ctx->current;

        while (ctx->current != NULL &&
            (first_of_type_specifier_qualifier(ctx)))
        {

            if (ctx->current->flags & TK_FLAG_IDENTIFIER_IS_TYPEDEF)
            {
                if (p_specifier_qualifier_list->type_specifier_flags != TYPE_SPECIFIER_NONE)
                {
                    // typedef tem que aparecer sozinho
                    // exemplo Socket eh nome e nao typdef
                    // typedef int Socket;
                    // struct X {int Socket;};
                    break;
                }
            }

            struct type_specifier_qualifier* _Owner p_type_specifier_qualifier = type_specifier_qualifier(ctx);
            if (p_type_specifier_qualifier == NULL)
            {
                throw;
            }

            if (p_type_specifier_qualifier->type_specifier)
            {
                if (add_specifier(ctx,
                    &p_specifier_qualifier_list->type_specifier_flags,
                    p_type_specifier_qualifier->type_specifier->flags) != 0)
                {
                    type_specifier_qualifier_delete(p_type_specifier_qualifier);
                    throw;
                }

                if (p_type_specifier_qualifier->type_specifier->flags & TYPE_SPECIFIER_BITINT)
                {
                    p_specifier_qualifier_list->bitint_width =
                        p_type_specifier_qualifier->type_specifier->bitint_width;
                }

                if (p_type_specifier_qualifier->type_specifier->struct_or_union_specifier)
                {
                    p_specifier_qualifier_list->struct_or_union_specifier = p_type_specifier_qualifier->type_specifier->struct_or_union_specifier;
                }
                else if (p_type_specifier_qualifier->type_specifier->enum_specifier)
                {
                    p_specifier_qualifier_list->enum_specifier = p_type_specifier_qualifier->type_specifier->enum_specifier;
                }
                else if (p_type_specifier_qualifier->type_specifier->typeof_specifier)
                {
                    p_specifier_qualifier_list->typeof_specifier = p_type_specifier_qualifier->type_specifier->typeof_specifier;
                }
                else if (p_type_specifier_qualifier->type_specifier->atomic_type_specifier)
                {
                    p_specifier_qualifier_list->atomic_type_specifier = p_type_specifier_qualifier->type_specifier->atomic_type_specifier;
                }
                else if (p_type_specifier_qualifier->type_specifier->token->type == TK_IDENTIFIER)
                {
                    p_specifier_qualifier_list->typedef_declarator =
                        find_declarator(ctx,
                            p_type_specifier_qualifier->type_specifier->token->lexeme,
                            NULL);
                }
            }
            else if (p_type_specifier_qualifier->alignment_specifier)
            {
                p_specifier_qualifier_list->alignment_specifier_flags |= p_type_specifier_qualifier->alignment_specifier->flags;
            }
            else if (p_type_specifier_qualifier->type_qualifier)
            {
                p_specifier_qualifier_list->type_qualifier_flags |= p_type_specifier_qualifier->type_qualifier->flags;
            }

            assert(p_specifier_qualifier_list->p_attribute_specifier_sequence == NULL);
            p_specifier_qualifier_list->p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx); //lint 26 assert line 8056

            /* struct X {...} __attribute__((packed)) */
            if (p_type_specifier_qualifier->type_specifier &&
                p_type_specifier_qualifier->type_specifier->struct_or_union_specifier)
            {
                apply_gcc_struct_attributes(
                    p_type_specifier_qualifier->type_specifier->struct_or_union_specifier,
                    p_specifier_qualifier_list->p_attribute_specifier_sequence);
            }

            specifier_qualifier_list_add(p_specifier_qualifier_list, p_type_specifier_qualifier);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        final_specifier(&p_specifier_qualifier_list->type_specifier_flags);

        /* 6.7.2: signed _BitInt needs a sign bit and a value bit */
        if ((p_specifier_qualifier_list->type_specifier_flags & TYPE_SPECIFIER_BITINT) &&
            !(p_specifier_qualifier_list->type_specifier_flags & TYPE_SPECIFIER_UNSIGNED) &&
            p_specifier_qualifier_list->bitint_width == 1)
        {
            diagnostic(C_ERROR_INVALID_BITINT_WIDTH, ctx, p_specifier_qualifier_list->first_token, NULL, "signed _BitInt must have a width of at least 2");
        }

        p_specifier_qualifier_list->last_token = previous_parser_token(ctx->current);
    }
    catch
    {
        specifier_qualifier_list_delete(p_specifier_qualifier_list);
        p_specifier_qualifier_list = NULL;
    }

    return p_specifier_qualifier_list;
}

void type_specifier_qualifier_delete(struct type_specifier_qualifier* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        if (p->type_qualifier)
        {
            assert(p->type_qualifier->next == NULL);
            free(p->type_qualifier); //lint 29 assert line 8107
        }
        alignment_specifier_delete(p->alignment_specifier);

        type_specifier_delete(p->type_specifier);
        free(p); //lint 29 assert line 8104
    }
}

struct type_specifier_qualifier* _Owner type_specifier_qualifier(struct parser_ctx* ctx)
{
    struct type_specifier_qualifier* _Owner type_specifier_qualifier = NULL;
    try
    {
        type_specifier_qualifier = calloc(1, sizeof * type_specifier_qualifier);
        if (type_specifier_qualifier == NULL) throw;

        // type_specifier
        // type_qualifier
        // alignment_specifier
        if (first_of_type_specifier(ctx))
        {
            type_specifier_qualifier->type_specifier = type_specifier(ctx);
            if (type_specifier_qualifier->type_specifier == NULL) throw;
        }
        else if (first_of_type_qualifier(ctx))
        {
            type_specifier_qualifier->type_qualifier = type_qualifier(ctx);
            if (type_specifier_qualifier->type_qualifier == NULL) throw;
        }
        else if (first_of_alignment_specifier(ctx))
        {
            type_specifier_qualifier->alignment_specifier = alignment_specifier(ctx);
            if (type_specifier_qualifier->alignment_specifier == NULL) throw;
        }
        else
        {
            assert(false);
        }
    }
    catch
    {
        type_specifier_qualifier_delete(type_specifier_qualifier);
        type_specifier_qualifier = NULL;
    }
    return type_specifier_qualifier;
}

const struct enumerator* find_enumerator_by_value(const struct parser_ctx* ctx, const struct enum_specifier* p_enum_specifier, const struct object* object)
{
    if (p_enum_specifier->enumerator_list.head == NULL)
    {
        return NULL;
    }

    const struct enumerator* p = p_enum_specifier->enumerator_list.head;
    while (p)
    {
        if (object_is_equal(&ctx->options.platform, &p->value, object))
            return p;
        p = p->next;
    }
    return NULL;
}

struct enum_specifier* _Notnull _Owner enum_specifier_share(struct enum_specifier* p)
{
    p->ref_count++;
    return p; //lint 78
}

void enum_specifier_release(struct enum_specifier* _Owner _Opt p)
{
    if (p)
    {
        p->ref_count--;
        if (p->ref_count > 0)
        {
            return; //lint 29
        }

        attribute_specifier_sequence_delete(p->attribute_specifier_sequence_opt);
        enumerator_list_destroy(&p->enumerator_list);
        type_destroy(&p->integer_type);
        free(p);
    }
}

struct enum_specifier* _Owner enum_specifier(struct parser_ctx* ctx)
{
    /*
    * enum-type-specifier:
    * : specifier-qualifier-list
    */

    /*
    * enum-specifier:
    *
    * "enum" attribute-specifier-sequence opt identifier _Opt enum-type-specifier _Opt
    * { enumerator-list }
    *
    * "enum" attribute-specifier-sequence opt identifier _Opt enum-type-specifier _Opt
    * { enumerator-list , }
    * enum identifier enum-type-specifier _Opt
    */

    struct enum_specifier* _Owner p_enum_specifier = NULL;

    /* the underlying-type mismatch with a previous declaration is reported once, at ':' or at '{' */
    bool underlying_mismatch_reported = false;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_enum_specifier = calloc(1, sizeof * p_enum_specifier);
        if (p_enum_specifier == NULL)
            throw;
        p_enum_specifier->ref_count = 1;

        p_enum_specifier->first_token = ctx->current;
        if (parser_match_tk(ctx, TK_KEYWORD_ENUM) != 0)
            throw;

        p_enum_specifier->attribute_specifier_sequence_opt = attribute_specifier_sequence_opt(ctx);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }


        struct enum_specifier* prev_decl_same_scope = NULL; // previous enum definition in the same scope. must be identical

        if (ctx->current->type == TK_IDENTIFIER)
        {
            snprintf(p_enum_specifier->tag_name, sizeof p_enum_specifier->tag_name, "%s", ctx->current->lexeme);

            p_enum_specifier->tag_token = ctx->current;
            parser_match(ctx);

            struct scope* sc = NULL;
            struct map_entry* found_tag = find_tag(ctx, p_enum_specifier->tag_token->lexeme, &sc);
            if (found_tag && sc == ctx->scopes.tail)
            {
                if (found_tag->type == TAG_TYPE_ENUM_SPECIFIER)
                {
                    prev_decl_same_scope = found_tag->data.p_enum_specifier;
                    p_enum_specifier->p_complete_enum_specifier = prev_decl_same_scope;
                }
                else
                {
                    diagnostic(C_ERROR_TAG_TYPE_DOES_NOT_MATCH_PREVIOUS_DECLARATION,
                        ctx,
                        p_enum_specifier->tag_token,
                        NULL,
                        "use of '%s' with tag type that does not match previous declaration",
                        p_enum_specifier->tag_token->lexeme);
                }
            }
        }
        else
        {
            snprintf(p_enum_specifier->tag_name, sizeof p_enum_specifier->tag_name, CAKE_GENERATED_TAG_PREFIX "%d", ctx->anonymous_struct_count++);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == ':')
        {
            struct token* p_token_ahead = parser_look_ahead(ctx);

            if (!ctx->inside_generic_association ||
                (p_token_ahead != NULL &&
                    first_of_type_specifier_token(ctx, p_token_ahead)))
            {
                /* C23 */

                if (prev_decl_same_scope && !prev_decl_same_scope->has_underlying)
                {
                    /* not fatal: keep parsing so the declaration reaches its end and a trailing //lint is seen */
                    diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, ctx->current, NULL, "enum '%s' redeclared with an underlying type", p_enum_specifier->tag_token ? p_enum_specifier->tag_token->lexeme : "");
                    underlying_mismatch_reported = true;
                }

                p_enum_specifier->has_underlying = true;

                parser_match(ctx);
                struct specifier_qualifier_list* _Owner list = specifier_qualifier_list(ctx);
                if (list == NULL)
                    throw;
                struct token* first_token = list->first_token;
                type_destroy(&p_enum_specifier->integer_type);
                p_enum_specifier->integer_type = make_with_specifier_qualifier_list(list);

                specifier_qualifier_list_delete(list);

                if (!type_is_integer(&p_enum_specifier->integer_type))
                {
                    diagnostic(C_ERROR_NON_INTEGRAL_ENUM_TYPE,
                        ctx,
                        first_token,
                        NULL,
                        "expected an integer type");
                    throw;
                }
                if (type_is_bitint(&p_enum_specifier->integer_type))
                {
                    diagnostic(C_ERROR_BITINT_ENUM_UNDERLYING_TYPE,
                        ctx,
                        first_token,
                        NULL,
                        "a bit-precise integer type is not allowed as an enum underlying type");
                }
                if (prev_decl_same_scope &&
                    !underlying_mismatch_reported &&
                    !type_is_same(&prev_decl_same_scope->integer_type, &p_enum_specifier->integer_type, false))
                {
                    diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, first_token, NULL, "enum '%s' redeclared with a different underlying type", p_enum_specifier->tag_token ? p_enum_specifier->tag_token->lexeme : "");
                    underlying_mismatch_reported = true;
                }
            }
            else
            {
            }
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '{')
        {
            if (prev_decl_same_scope)
            {
                if (p_enum_specifier->has_underlying != prev_decl_same_scope->has_underlying &&
                    !underlying_mismatch_reported)
                {
                    /* not fatal: keep parsing so the declaration reaches its end and a trailing //lint is seen */
                    diagnostic(C_ERROR_INCOMPATIBLE_TYPES, ctx, p_enum_specifier->first_token, NULL, "enum '%s' redeclared with a different underlying type", p_enum_specifier->tag_token ? p_enum_specifier->tag_token->lexeme : "");
                }

            }

            if (p_enum_specifier->tag_token)
                naming_convention_enum_tag(ctx, p_enum_specifier->tag_token);

            /* points to itself */
            p_enum_specifier->p_complete_enum_specifier = p_enum_specifier;

            struct token* enum_open_brace = ctx->current;
            format_align_own_line_brace_if_present(ctx, enum_open_brace);
            ctx->format_indent_level++;

            if (parser_match_tk(ctx, '{') != 0)
                throw;

            struct enumerator_list list = enumerator_list(ctx, p_enum_specifier, prev_decl_same_scope);
            enumerator_list_swap(&p_enum_specifier->enumerator_list, &list);
            enumerator_list_destroy(&list);

            if (p_enum_specifier->enumerator_list.head == NULL)
                throw;

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == ',')
            {
                parser_match(ctx);
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            ctx->format_indent_level--;
            format_align_own_line_brace_if_present(ctx, ctx->current);

            if (parser_match_tk(ctx, '}') != 0)
                throw;

            struct hash_item_set item = { 0 };
            item.p_enum_specifier = enum_specifier_share(p_enum_specifier);
            hashmap_set(&ctx->scopes.tail->tags, p_enum_specifier->tag_name, &item);
            hash_item_set_destroy(&item);

            p_enum_specifier->first_tag_token = prev_decl_same_scope ? prev_decl_same_scope->first_tag_token : p_enum_specifier->tag_token;

            if (prev_decl_same_scope)
            {
                /* C23 6.2.7 (N3037): a redefinition in the same scope must have the same content (issue #187) */
                const struct enum_specifier* p_previous_definition = get_enum_specifier_definition(prev_decl_same_scope);
                if (p_previous_definition &&
                    !enum_specifier_is_same_content(p_previous_definition, p_enum_specifier))
                {
                    diagnostic(C_ERROR_TAG_REDEFINITION,
                        ctx,
                        p_enum_specifier->tag_token,
                        NULL,
                        "redefinition of 'enum %s' with different content",
                        p_enum_specifier->tag_name);
                }

                prev_decl_same_scope->p_complete_enum_specifier = p_enum_specifier;
            }
        }
        else
        {
            struct enum_specifier* p_existing_enum_specifier = NULL;
            if (p_enum_specifier->tag_token)
            {
                p_existing_enum_specifier = find_enum_specifier(ctx, p_enum_specifier->tag_token->lexeme);
            }

            if (p_existing_enum_specifier)
            {
                // p_existing_enum_specifier->p_complete_enum_specifier = p_enum_specifier;
                // ja existe
                /* check for another tag with the same name in this scope */

                p_enum_specifier->p_complete_enum_specifier = p_existing_enum_specifier;
                p_enum_specifier->first_tag_token = p_existing_enum_specifier->first_tag_token;
            }
            else
            {
                /* tag not found anywhere; add it */

                if (!p_enum_specifier->has_underlying)
                {
                    diagnostic(C_ERROR_ENUM_TAG_WITHOUT_BODY_OR_UNDERLYING_TYPE,
                        ctx,
                        p_enum_specifier->first_token,
                        NULL,
                        "enum declared without enumerator list must have a fixed underlying type or a previous complete declaration");
                }

                p_enum_specifier->p_complete_enum_specifier = p_enum_specifier;
                p_enum_specifier->first_tag_token = p_enum_specifier->tag_token;
                struct hash_item_set item = { 0 };
                item.p_enum_specifier = enum_specifier_share(p_enum_specifier);
                hashmap_set(&ctx->scopes.tail->tags, p_enum_specifier->tag_name, &item);
                hash_item_set_destroy(&item);
            }
        }
    }
    catch
    {
        enum_specifier_release(p_enum_specifier);
        p_enum_specifier = NULL;
    }

    /* -find-declaration, -rename, -find-usages: the first declaration of the tag is the identity */
    const struct token* p_first_tag = NULL;
    if (p_enum_specifier)
        p_first_tag = p_enum_specifier->first_tag_token;
    if (p_enum_specifier && p_enum_specifier->tag_token)
        rename_record(&ctx->options, p_enum_specifier->tag_token, p_first_tag);

    /* -find-definition, searching by name: the enum with enumerators */
    if (p_enum_specifier &&
        p_enum_specifier->tag_token &&
        ctx->options.find_definition_name_is_tag &&
        ctx->p_find_definition == NULL &&
        p_enum_specifier->enumerator_list.head &&
        strcmp(p_enum_specifier->tag_token->lexeme, ctx->options.find_definition_name) == 0)
    {
        ctx->p_find_definition = p_enum_specifier->tag_token;
    }

    if (p_enum_specifier &&
        p_enum_specifier->tag_token &&
        find_definition_is_cursor(ctx, p_enum_specifier->tag_token))
    {
        const struct enum_specifier* p_definition = get_enum_specifier_definition(p_enum_specifier);
        if (options_find_wants_declaration(&ctx->options))
        {
            ctx->find_definition_is_declaration = true;
            find_definition_set(ctx, p_first_tag);
        }
        else if (p_definition && p_definition->tag_token)
        {
            find_definition_set(ctx, p_definition->tag_token);
        }
        else
        {
            /* not complete in this file: the definition is searched by name in the other files */
            ctx->find_definition_is_declaration = true;
            ctx->find_definition_is_tag = true;
            find_definition_set(ctx, p_first_tag);
        }

        /* found: leave the parser like an error */
        enum_specifier_release(p_enum_specifier);
        p_enum_specifier = NULL;
    }

    return p_enum_specifier;
}

void enumerator_list_add(struct enumerator_list* list, struct enumerator* _Owner p_item)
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

void enumerator_list_swap(struct enumerator_list* a, struct enumerator_list* b)
{
    struct enumerator_list temp = *a;
    *a = *b;
    *b = temp;
}

void enumerator_list_destroy(_Dtor struct enumerator_list* p)
{
    struct enumerator* _Owner item = p->head;
    while (item)
    {
        struct enumerator* _Owner next = item->next;
        item->next = NULL;
        enumerator_release(item);
        item = next;
    }
}

static bool object_value_is_negative(const struct object* p)
{
    return object_type_is_signed_integer(p->value_type) && integer128_is_negative(p->value.host_integer128);
}

/* true when v (negative or not, as told by is_negative) is representable in the integer type vt */
static bool integer128_fits_type(const struct platform* target, enum object_type vt, struct integer128 v, bool is_negative)
{
    if (is_negative)
        return object_type_is_signed_integer(vt) && integer128_compare_s(v, target_signed_min(target, vt)) >= 0;

    const struct integer128 max = object_type_is_signed_integer(vt) ? target_signed_max(target, vt) : target_unsigned_max(target, vt);
    return integer128_compare_u(v, max) <= 0;
}

/* min_value is signed (<= 0) and max_value is unsigned (>= 0), both with 128 bits */
static void update_enumerator_list_range(const struct enumerator* p_enumerator, struct integer128* min_value, struct integer128* max_value)
{
    const struct object* p_value = object_get_referenced(&p_enumerator->value);
    const struct integer128 v = p_value->value.host_integer128;

    if (object_value_is_negative(p_value))
    {
        if (integer128_compare_s(v, *min_value) < 0)
            *min_value = v;
    }
    else if (integer128_compare_u(v, *max_value) > 0)
    {
        *max_value = v;
    }
}

struct enumerator_list enumerator_list(struct parser_ctx* ctx, struct enum_specifier* p_enum_specifier, const struct enum_specifier* _Opt prev_decl_same_scope)
{

    /*
    * enumerator
    * enumerator_list ',' enumerator
    */

    struct object next_enumerator_value = object_make_signed_int(&ctx->options.platform, 0);

    if (p_enum_specifier->has_underlying)
    {
        enum object_type vt = type_specifier_to_object_type(p_enum_specifier->integer_type.type_specifier_flags, &ctx->options.platform);
        struct object casted = object_cast(&ctx->options.platform, vt, &next_enumerator_value);
        object_swap(&next_enumerator_value, &casted);
        object_destroy(&casted);
    }

    struct integer128 max_value = { 0 };
    struct integer128 min_value = { 0 };

    struct enumerator_list enumeratorlist = { 0 };
    struct enumerator* _Owner p_enumerator = NULL;
    try
    {
        bool next_ovf = false;

        if (ctx->current != NULL)
            check_indentation_style(ctx, ctx->current);

        p_enumerator = enumerator(ctx, p_enum_specifier, prev_decl_same_scope, &next_enumerator_value, &min_value, &max_value, &next_ovf);
        if (p_enumerator == NULL)
            throw;

        enumerator_list_add(&enumeratorlist, p_enumerator);

        while (ctx->current != NULL && ctx->current->type == ',')
        {
            check_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx); /* trailing comma is allowed */

            if (ctx->current && ctx->current->type != '}')
            {
                check_indentation_style(ctx, ctx->current);

                p_enumerator = enumerator(ctx, p_enum_specifier, prev_decl_same_scope, &next_enumerator_value, &min_value, &max_value, &next_ovf);
                if (p_enumerator == NULL)
                    throw;
                enumerator_list_add(&enumeratorlist, p_enumerator);
            }
        }

        if (!p_enum_specifier->has_underlying)
        {
            /* the first type where all values fit; like gcc and clang, never a 128-bit type */
            const enum object_type candidates[] = {
                TYPE_UNSIGNED_INT, TYPE_SIGNED_INT,
                TYPE_UNSIGNED_LONG, TYPE_SIGNED_LONG,
                TYPE_UNSIGNED_LONG_LONG, TYPE_SIGNED_LONG_LONG
            };
            const int candidates_count = (int)(sizeof candidates / sizeof candidates[0]);
            const bool has_negative = integer128_is_negative(min_value);

            enum object_type final_type = TYPE_SIGNED_INT;
            bool found = false;
            for (int i = 0; i < candidates_count; i++)
            {
                if (integer128_fits_type(&ctx->options.platform, candidates[i], max_value, false) &&
                    integer128_fits_type(&ctx->options.platform, candidates[i], min_value, has_negative))
                {
                    final_type = candidates[i];
                    found = true;
                    break;
                }
            }

            if (!found)
            {
                /* gcc and clang keep 64 bits */
                diagnostic(C_ERROR_INVALID_TYPE, ctx, ctx->current, NULL, "enum value range unsupported");
                final_type = has_negative ? TYPE_SIGNED_LONG_LONG : TYPE_UNSIGNED_LONG_LONG;
            }

            type_destroy(&p_enum_specifier->integer_type);
            p_enum_specifier->integer_type = make_with_type_specifier_flags(object_type_to_type_specifier(final_type));
            if (final_type == TYPE_UNSIGNED_INT && integer128_fits_type(&ctx->options.platform, TYPE_SIGNED_INT, max_value, false))
                final_type = TYPE_SIGNED_INT;

            struct enumerator* it = enumeratorlist.head;
            while (it)
            {
                struct object casted = object_cast(&ctx->options.platform, final_type, &it->value);
                object_swap(&it->value, &casted);
                object_destroy(&casted);
                it = it->next;
            }
        }
    }
    catch
    {
        enumerator_list_destroy(&enumeratorlist);
        enumeratorlist.head = NULL;
        enumeratorlist.tail = NULL;
    }

    object_destroy(&next_enumerator_value);

    return enumeratorlist;
}

struct enumerator* _Notnull _Owner enumerator_share(struct enumerator* p)
{
    p->ref_count++;
    return p; //lint 78
}

void enumerator_release(struct enumerator* _Owner _Opt p)
{
    if (p)
    {
        p->ref_count--;
        if (p->ref_count > 0)
        {
            return; //lint 29 not a leak
        }

        assert(p->next == NULL);
        attribute_specifier_sequence_delete(p->attribute_specifier_sequence_opt);
        expression_delete(p->constant_expression_opt);
        object_destroy(&p->value);
        free(p); //lint 29 assert line 8735
    }
}

/* true when the value is representable in the underlying type of the enum */
static bool enumerator_value_fits_underlying(const struct parser_ctx* ctx, const struct enum_specifier* p_enum_specifier, const struct object* p_value)
{
    /* bool is stored in more bits, but only 0 and 1 are values */
    if (p_enum_specifier->integer_type.type_specifier_flags & TYPE_SPECIFIER_BOOL)
        return !object_value_is_negative(p_value) && integer128_compare_u(p_value->value.host_integer128, integer128_from_unsigned(1)) <= 0;

    const enum object_type vt = type_specifier_to_object_type(p_enum_specifier->integer_type.type_specifier_flags, &ctx->options.platform);
    return integer128_fits_type(&ctx->options.platform, vt, p_value->value.host_integer128, object_value_is_negative(p_value));
}

struct enumerator* _Owner enumerator(struct parser_ctx* ctx,
    const struct enum_specifier* p_enum_specifier,
    const struct enum_specifier* _Opt prev_decl_same_scope,
    struct object* p_next_enumerator_value,
    struct integer128* min_value,
    struct integer128* max_value,
    bool* next_ovf)
{
    struct enumerator* _Owner p_enumerator = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_enumerator = calloc(1, sizeof(struct enumerator));
        if (p_enumerator == NULL)
            throw;
        p_enumerator->ref_count = 1;

        p_enumerator->enum_specifier = p_enum_specifier;
        struct token* name = ctx->current;

        naming_convention_enumerator(ctx, name);

        if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
            throw;

        p_enumerator->attribute_specifier_sequence_opt = attribute_specifier_sequence_opt(ctx);

        p_enumerator->token = name;

        struct map_entry* p_existing_entry =
            hashmap_find(&ctx->scopes.tail->variables, p_enumerator->token->lexeme);
        if (p_existing_entry &&
            p_existing_entry->type == TAG_TYPE_ENUMERATOR &&
            p_existing_entry->data.p_enumerator &&
            p_existing_entry->data.p_enumerator->enum_specifier != prev_decl_same_scope)
        {
            diagnostic(C_ERROR_DUPLICATE_ENUMERATOR,
                ctx,
                p_enumerator->token,
                NULL,
                "duplicate enumeration constant '%s' in the same scope",
                p_enumerator->token->lexeme);
        }

        struct hash_item_set item = { 0 };
        item.p_enumerator = enumerator_share(p_enumerator);
        hashmap_set(&ctx->scopes.tail->variables, p_enumerator->token->lexeme, &item);
        hash_item_set_destroy(&item);

        rename_record(&ctx->options, p_enumerator->token, p_enumerator->token);
        if (options_find_wants_declaration(&ctx->options) && find_definition_is_cursor(ctx, p_enumerator->token))
            find_definition_set(ctx, p_enumerator->token);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        bool is_negative;
        if (ctx->current->type == '=')
        {
            parser_match(ctx);
            assert(p_enumerator->constant_expression_opt == NULL);
            p_enumerator->constant_expression_opt = constant_expression(ctx, true, false); //lint 26 assert line 8812
            if (p_enumerator->constant_expression_opt == NULL) throw;
            if (!type_is_integer(&p_enumerator->constant_expression_opt->object.type))
            {
                diagnostic(C_ERROR_INVALID_TYPE, ctx, p_enumerator->constant_expression_opt->first_token, NULL, "enumerator initializer must be integer");
                is_negative = false;
            }
            else
            {
                struct object newvalue = object_dup(&p_enumerator->constant_expression_opt->object);
                object_swap(&p_enumerator->value, &newvalue);
                object_destroy(&newvalue);

                is_negative = object_value_is_negative(object_get_referenced(&p_enumerator->value));

                if (p_enum_specifier->has_underlying &&
                    !enumerator_value_fits_underlying(ctx, p_enum_specifier, object_get_referenced(&p_enumerator->value)))
                {
                    diagnostic(C_ERROR_INVALID_TYPE, ctx, p_enumerator->token, NULL, "enumerator value outside of underlying type range");
                }

                /* with fixed underlying type the next value is computed in that type */
                struct object newvalue2 = p_enum_specifier->has_underlying ?
                    object_cast(&ctx->options.platform,
                                type_specifier_to_object_type(p_enum_specifier->integer_type.type_specifier_flags, &ctx->options.platform),
                                object_get_referenced(&p_enumerator->value)) :
                    object_dup(object_get_referenced(&p_enumerator->value));
                object_swap(p_next_enumerator_value, &newvalue2);
                object_destroy(&newvalue2);
            }
        }
        else
        {
            if (*next_ovf)
            {
                diagnostic(C_ERROR_INVALID_TYPE, ctx, p_enumerator->token, NULL, "enumerator overflow");
            }

            struct object newvalue = object_dup(p_next_enumerator_value);
            object_swap(&p_enumerator->value, &newvalue);
            object_destroy(&newvalue);

            is_negative = object_value_is_negative(&p_enumerator->value);

            if (p_enum_specifier->has_underlying &&
                !enumerator_value_fits_underlying(ctx, p_enum_specifier, &p_enumerator->value))
            {
                diagnostic(C_ERROR_INVALID_TYPE, ctx, p_enumerator->token, NULL, "enumerator value outside of underlying type range");
            }
        }

        update_enumerator_list_range(p_enumerator, min_value, max_value);

        if (!p_enum_specifier->has_underlying && !is_negative)
        {
            struct object casted = object_cast(&ctx->options.platform, TYPE_UNSIGNED_LONG_LONG, p_next_enumerator_value);
            object_swap(p_next_enumerator_value, &casted);
            object_destroy(&casted);
        }

        *next_ovf = object_increment_value(&ctx->options.platform, p_next_enumerator_value);
    }
    catch
    {
        enumerator_release(p_enumerator);
        p_enumerator = NULL;
    }
    return p_enumerator;
}

void alignment_specifier_delete(struct alignment_specifier* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->constant_expression);
        type_name_delete(p->type_name);
        free(p);
    }
}

struct alignment_specifier* _Owner alignment_specifier(struct parser_ctx* ctx)
{
    struct alignment_specifier* _Owner alignment_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        alignment_specifier = calloc(1, sizeof * alignment_specifier);

        if (alignment_specifier == NULL)
            throw;

        alignment_specifier->token = ctx->current;
        if (parser_match_tk(ctx, TK_KEYWORD__ALIGNAS) != 0)
            throw;
        if (parser_match_tk(ctx, '(') != 0)
            throw;
        if (first_of_type_name(ctx))
        {
            alignment_specifier->type_name = type_name(ctx);
            if (alignment_specifier->type_name == NULL)
                throw;
        }
        else
        {
            alignment_specifier->constant_expression = constant_expression(ctx, true, false);
            if (alignment_specifier->constant_expression == NULL)
                throw;

            if (!type_is_integer(&alignment_specifier->constant_expression->object.type))
            {
                diagnostic(C_ERROR_ALIGNMENT_SPECIFIER_NOT_INTEGER_CONSTANT,
                    ctx,
                    alignment_specifier->constant_expression->first_token,
                    NULL,
                    "alignment specifier must be an integer constant expression");
            }
            else if (object_has_constant_value(&alignment_specifier->constant_expression->object))
            {
                long long a = object_to_signed_long_long(&alignment_specifier->constant_expression->object);
                alignment_specifier->flags |= alignment_value_to_flags(a);

            }
        }
        if (parser_match_tk(ctx, ')') != 0)
            throw;
    }
    catch
    {
        alignment_specifier_delete(alignment_specifier);
        alignment_specifier = NULL;
    }
    return alignment_specifier;
}

void atomic_type_specifier_delete(struct atomic_type_specifier* _Owner _Opt p)
{
    if (p)
    {
        type_name_delete(p->type_name);
        type_destroy(&p->type);
        free(p);
    }
}

struct atomic_type_specifier* _Owner atomic_type_specifier(struct parser_ctx* ctx)
{
    // '_Atomic' '(' type_name ')'
    struct atomic_type_specifier* _Owner p_atomic_type_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_atomic_type_specifier = calloc(1, sizeof * p_atomic_type_specifier);
        if (p_atomic_type_specifier == NULL)
            throw;

        p_atomic_type_specifier->token = ctx->current;
        if (parser_match_tk(ctx, TK_KEYWORD__ATOMIC) != 0)
            throw;
        if (parser_match_tk(ctx, '(') != 0)
            throw;

        struct type_name* _Owner ptemp = type_name(ctx);
        if (ptemp == NULL)
        {
            throw;
        }

        p_atomic_type_specifier->type_name = ptemp;
        p_atomic_type_specifier->type = type_dup(&ptemp->abstract_declarator->object.type);
        if (parser_match_tk(ctx, ')') != 0)
            throw;
    }
    catch
    {
        atomic_type_specifier_delete(p_atomic_type_specifier);
        p_atomic_type_specifier = NULL;
    }
    return p_atomic_type_specifier;
}

struct type_qualifier* _Owner type_qualifier(struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
    {
        unexpected_end_of_file(ctx);
        return NULL;
    }

    struct type_qualifier* _Owner p_type_qualifier = calloc(1, sizeof * p_type_qualifier);

    if (p_type_qualifier == NULL)
        return NULL;

    switch (ctx->current->type)
    {
    case TK_KEYWORD_CONST:
        p_type_qualifier->flags = TYPE_QUALIFIER_CONST;
        break;
    case TK_KEYWORD_RESTRICT:
        p_type_qualifier->flags = TYPE_QUALIFIER_RESTRICT;
        break;
    case TK_KEYWORD_VOLATILE:
        p_type_qualifier->flags = TYPE_QUALIFIER_VOLATILE;
        break;
    case TK_KEYWORD__ATOMIC:
        p_type_qualifier->flags = TYPE_QUALIFIER__ATOMIC;
        break;
    case TK_KEYWORD_MSVC__PTR32:
        p_type_qualifier->flags = TYPE_QUALIFIER_MSVC_PTR32;
        break;

    case TK_KEYWORD_MSVC__PTR64:
        p_type_qualifier->flags = TYPE_QUALIFIER_MSVC_PTR64;
        break;
    case TK_KEYWORD_MSVC__UNALIGNED:
        p_type_qualifier->flags = TYPE_QUALIFIER_MSVC_UNALIGNED;
        break;

    default:
        // do nothing
        break;
    }

    /* nullability is part of the declaration with or without safety: the worst case is the same */
    if (ctx->current->type == TK_KEYWORD_CAKE_OPT)
        p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_OPT;
    else if (ctx->current->type == TK_KEYWORD_CAKE_NONNULL)
        p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_NONNULL;

    /* without -annotations the others are ignored, like empty macros */
    if (ctx->options.enable_cake_contracts)
    {
        switch (ctx->current->type)
        {
        case TK_KEYWORD_CAKE_OUT:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_OUT;
            break;

        case TK_KEYWORD_CAKE_DTOR:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_DTOR;
            break;

        case TK_KEYWORD_CAKE_UNINITIALIZED:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_UNINIT;
            break;

        case TK_KEYWORD_CAKE_CLEAR:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_CLEAR;
            break;

        case TK_KEYWORD_CAKE_OWNER:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_OWNER;
            break;

        case TK_KEYWORD_CAKE_VIEW:
            p_type_qualifier->flags = TYPE_QUALIFIER_CAKE_VIEW;
            break;

        default:
            // do nothing
            break;
        }
    }


    p_type_qualifier->token = ctx->current;

    // 'const'
    // 'restrict'
    // 'volatile'
    // '_Atomic'
    parser_match(ctx);
    return p_type_qualifier;
}
//

void function_specifier_delete(struct function_specifier* _Owner _Opt p)
{
    if (p)
    {
        free(p);
    }
}

struct function_specifier* _Owner function_specifier(struct parser_ctx* ctx)
{
    struct function_specifier* _Owner p_function_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_function_specifier = calloc(1, sizeof * p_function_specifier);
        if (p_function_specifier == NULL)
            throw;

        if (ctx->current->type == TK_KEYWORD__NORETURN)
        {
            diagnostic(W_STYLE, ctx, ctx->current, NULL, "_Noreturn is deprecated; use [[noreturn]]");
            p_function_specifier->flags |= FUNCTION_SPECIFIER_NORETURN;
        }

        if (ctx->current->type == TK_KEYWORD_INLINE)
        {
            p_function_specifier->flags |= FUNCTION_SPECIFIER_INLINE;
        }

        p_function_specifier->token = ctx->current;
        parser_match(ctx);
    }
    catch
    {
        function_specifier_delete(p_function_specifier);
        p_function_specifier = NULL;
    }

    return p_function_specifier;
}

struct declarator* _Notnull _Owner declarator_share(struct declarator* p)
{
    p->ref_count++;
    return p; //lint 78
}

void declarator_release(struct declarator* _Owner _Opt p)
{
    if (p)
    {
        p->ref_count--;
        if (p->ref_count > 0)
        {
            return; //lint 29 not a leak
        }

        direct_declarator_delete(p->direct_declarator);
        pointer_delete(p->pointer);
        object_destroy(&p->object);
        expression_delete(p->p_expression_true);
        expression_delete(p->p_expression_false);
        free(p->original_name);
        free(p->used_globals);
        free(p);
    }
}

/*
    int f(int a, int b) compile_assert(a > b) runtime_assert(b != 0) compile_assert(_result > 0)
    The conditions see every parameter and '_result' (the returned value, not
    declared when the function returns void). Checked at each call by flow.
*/
static int function_compile_asserts(struct parser_ctx* ctx,
    struct declarator* p_declarator,
    struct declaration_specifiers* _Opt p_declaration_specifiers_opt)
{
    if (p_declarator->direct_declarator == NULL)
        return 0;

    struct function_declarator* p_function_declarator = p_declarator->direct_declarator->function_declarator;
    if (p_function_declarator == NULL ||
        ctx->current == NULL ||
        (ctx->current->type != TK_KEYWORD__COMPILE_ASSERT && ctx->current->type != TK_KEYWORD_RUNTIME_ASSERT))
        return 0;

    p_declarator->declaration_specifiers = p_declaration_specifiers_opt;
    struct type function_type = make_type_using_declarator(ctx, p_declarator);
    struct type return_type = get_function_return_type(&function_type);
    type_destroy(&function_type);

    if (!type_is_void(&return_type))
    {
        struct declarator* _Owner p_result = calloc(1, sizeof(struct declarator));
        if (p_result == NULL)
        {
            type_destroy(&return_type);
            return 1;
        }
        p_result->ref_count = 1;
        type_swap(&p_result->object.type, &return_type);
        make_object(&p_result->object.type, &p_result->object, MAKE_STATE_UNITIALIZED, &ctx->options.platform);
        free(p_result->object.member_designator);
        p_result->object.member_designator = strdup("_result");
        object_set_any(&p_result->object);

        struct hash_item_set item = { 0 };
        item.p_declarator = declarator_share(p_result);
        hashmap_set(&p_function_declarator->parameters_scope.variables, "_result", &item);
        hash_item_set_destroy(&item);
        p_function_declarator->p_result_declarator = p_result; /* MOVED */ //lint 26
    }
    type_destroy(&return_type);

    scope_list_push(&ctx->scopes, &p_function_declarator->parameters_scope);
    struct static_assertion* _Owner* pp_tail = &p_function_declarator->p_compile_assert;
    int result = 0;
    while (ctx->current && (ctx->current->type == TK_KEYWORD__COMPILE_ASSERT || ctx->current->type == TK_KEYWORD_RUNTIME_ASSERT))
    {
        struct static_assertion* _Owner p_assertion = static_assertion(ctx);
        if (p_assertion == NULL)
        {
            result = 1;
            break;
        }
        for (const struct token* p_token = p_assertion->first_token;
             p_token && p_token != p_assertion->last_token;
             p_token = p_token->next)
        {
            if (p_token->type == TK_IDENTIFIER && strcmp(p_token->lexeme, "_result") == 0)
                p_assertion->uses_result = true;
        }
        *pp_tail = p_assertion; //lint 26 32
        pp_tail = &p_assertion->next;
    }
    scope_list_pop(&ctx->scopes);
    return result;
}

struct declarator* _Owner declarator(struct parser_ctx* ctx,
    const struct specifier_qualifier_list* _Opt p_specifier_qualifier_list_opt,
    struct declaration_specifiers* _Opt p_declaration_specifiers_opt,
    bool abstract_acceptable,
    struct token** _Opt pp_token_name_opt)
{
    /*
    * declarator:
    * pointer_opt direct-declarator
    */
    if (pp_token_name_opt)
    {
        *pp_token_name_opt = NULL;
    }

    struct declarator* _Owner p_declarator = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_declarator = calloc(1, sizeof(struct declarator));
        if (p_declarator == NULL)
        {
            throw;
        }
        p_declarator->ref_count = 1;

        p_declarator->first_token_opt = ctx->current;
        p_declarator->pointer = pointer_opt(ctx);
        p_declarator->direct_declarator = direct_declarator(ctx, p_specifier_qualifier_list_opt, p_declaration_specifiers_opt, abstract_acceptable, pp_token_name_opt);
        if (p_declarator->direct_declarator == NULL) throw;

        if (function_compile_asserts(ctx, p_declarator, p_declaration_specifiers_opt) != 0) throw;

        if (pp_token_name_opt && *pp_token_name_opt)
        {
            free(p_declarator->object.member_designator);
            p_declarator->object.member_designator = strdup((*pp_token_name_opt)->lexeme);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_declarator->last_token_opt = previous_parser_token(ctx->current);

        if (ctx->current != p_declarator->first_token_opt)
        {

        }
        else
        {
            /* empty declarator */
            p_declarator->last_token_opt = p_declarator->first_token_opt;
            p_declarator->first_token_opt = NULL; /* this is the way we can know...first is null */
        }

        /*
            int i __attribute__((packed));  char buf[8] __attribute__((aligned(16)));
            direct_declarator keeps the attributes that follow the name, each
            array/function suffix its own - walk the chain and gather them.
        */
        const struct direct_declarator* p_dd = p_declarator->direct_declarator;
        while (p_dd != NULL)
        {
            const struct attribute_specifier_sequence* p_attributes = p_dd->p_attribute_specifier_sequence;
            if (p_attributes != NULL)
            {
                if (p_attributes->gcc_packed)
                    p_declarator->gcc_packed = true;
                if (p_attributes->gcc_aligned > p_declarator->gcc_aligned)
                    p_declarator->gcc_aligned = p_attributes->gcc_aligned;
            }

            if (p_dd->array_declarator)
                p_dd = p_dd->array_declarator->direct_declarator;
            else if (p_dd->function_declarator)
                p_dd = p_dd->function_declarator->direct_declarator;
            else
                p_dd = NULL;
        }
    }
    catch
    {
        declarator_release(p_declarator);
        p_declarator = NULL;
    }

    struct attribute_specifier_sequence* _Owner p = attribute_specifier_sequence_opt(ctx);
    attribute_specifier_sequence_delete(p);

    if (ctx->current && ctx->current->type == TK_KEYWORD__ASM)
    {
        /*
        * int var __asm__("real_name_in_asm");
        * void func(void) __asm__("real_func_name");
        */
        struct asm_statement* _Owner p3 = gcc_asm(ctx, false);
        asm_statement_delete(p3);
    }

    return p_declarator;
}

struct function_declarator* declarator_find_function_declarator(const struct declarator* p_declarator)
{

    if (p_declarator->direct_declarator)
    {
        if (p_declarator->direct_declarator->declarator)
            return declarator_find_function_declarator(p_declarator->direct_declarator->declarator);

        if (p_declarator->direct_declarator->function_declarator)
        {
            if (p_declarator->direct_declarator->function_declarator->direct_declarator &&
                p_declarator->direct_declarator->function_declarator->direct_declarator->declarator)
            {
                struct function_declarator* p =
                    declarator_find_function_declarator(p_declarator->direct_declarator->function_declarator->direct_declarator->declarator);
                if (p)
                    return p;
            }

            return (struct function_declarator*)p_declarator->direct_declarator->function_declarator; /* like strchr */
        }
    }
    return NULL;
}

struct array_declarator* _Owner array_declarator(struct direct_declarator* _Owner p_direct_declarator, struct parser_ctx* ctx);
struct function_declarator* _Owner function_declarator(struct direct_declarator* _Owner p_direct_declarator, struct parser_ctx* ctx);

void function_declarator_delete(struct function_declarator* _Owner _Opt p)
{
    if (p)
    {
        direct_declarator_delete(p->direct_declarator);
        scope_destroy(&p->parameters_scope);
        parameter_type_list_delete(p->parameter_type_list_opt);
        static_assertion_delete(p->p_compile_assert);
        declarator_release(p->p_result_declarator);

        free(p);
    }
}

void direct_declarator_delete(struct direct_declarator* _Owner _Opt p)
{
    if (p)
    {
        declarator_release(p->declarator);
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        array_declarator_delete(p->array_declarator);
        function_declarator_delete(p->function_declarator);

        free(p);
    }
}

struct direct_declarator* _Owner direct_declarator(struct parser_ctx* ctx,
    const struct specifier_qualifier_list* _Opt p_specifier_qualifier_list,
    struct declaration_specifiers* _Opt p_declaration_specifiers,
    bool abstract_acceptable,
    struct token** _Opt pp_token_name_opt)
{
    /*
    * direct-declarator:
    * identifier attribute-specifier-sequence opt
    * ( declarator )
    *
    * array-declarator attribute-specifier-sequence opt
    * function-declarator attribute-specifier-sequence opt
    */
    if (pp_token_name_opt)
    {
        *pp_token_name_opt = NULL;
    }
    struct direct_declarator* _Owner p_direct_declarator = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_direct_declarator = calloc(1, sizeof(struct direct_declarator));
        if (p_direct_declarator == NULL) throw;

        struct token* p_token_ahead = parser_look_ahead(ctx);
        if (p_token_ahead == NULL)
            throw;

        if (ctx->current->type == TK_KEYWORD_MSVC__STDCALL ||
            ctx->current->type == TK_KEYWORD_MSVC__CDECL ||
            ctx->current->type == TK_KEYWORD_MSVC__FASTCALL)
        {
            /*
            * int __fastcall add(int a, int b);
            */
            p_direct_declarator->p_calling_convention = ctx->current;
            parser_match(ctx);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == TK_IDENTIFIER)
        {
            p_direct_declarator->name_opt = ctx->current;
            if (pp_token_name_opt != NULL)
            {
                *pp_token_name_opt = ctx->current;
            }

            parser_match(ctx);
            p_direct_declarator->p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);
        }
        else if (ctx->current->type == '(')
        {
            struct token* ahead = parser_look_ahead(ctx);
            if (ahead == NULL)
                throw;

            if (!first_of_type_specifier_token(ctx, p_token_ahead) &&
                !first_of_type_qualifier_token(p_token_ahead) &&
                ahead->type != ')' &&
                ahead->type != '...')
            {
                /* look ahead to avoid confusing (declarator) with function parameters, e.g. void (int) */
                // or function int ()

                parser_match(ctx);

                struct declarator* _Owner p_declarator_temp =
                    declarator(ctx,
                        p_specifier_qualifier_list,
                        p_declaration_specifiers,
                        abstract_acceptable,
                        pp_token_name_opt);

                if (p_declarator_temp == NULL)
                    throw;

                p_direct_declarator->declarator = p_declarator_temp;
                parser_match(ctx); // )
            }
        }

        while (ctx->current != NULL &&
            (ctx->current->type == '[' || ctx->current->type == '('))
        {
            struct direct_declarator* _Owner p_direct_declarator2 = calloc(1, sizeof(struct direct_declarator));
            if (p_direct_declarator2 == NULL) throw;

            if (ctx->current->type == '[')
            {
                p_direct_declarator2->array_declarator = array_declarator(p_direct_declarator, ctx);
                p_direct_declarator = NULL; // MOVED
                if (p_direct_declarator2->array_declarator == NULL)
                {
                    direct_declarator_delete(p_direct_declarator2);
                    throw;
                }
            }
            else
            {
                p_direct_declarator2->function_declarator = function_declarator(p_direct_declarator, ctx);
                p_direct_declarator = NULL; // MOVED
                if (p_direct_declarator2->function_declarator == NULL)
                {
                    direct_declarator_delete(p_direct_declarator2);
                    throw;
                }
            }
            p_direct_declarator = p_direct_declarator2;

            assert(p_direct_declarator->p_attribute_specifier_sequence == NULL);
            p_direct_declarator->p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);
        }
    }
    catch
    {
        direct_declarator_delete(p_direct_declarator);
        p_direct_declarator = NULL;
    }

    return p_direct_declarator;
}

void array_declarator_delete(struct array_declarator* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->assignment_expression);
        direct_declarator_delete(p->direct_declarator);
        expression_delete(p->expression);
        type_qualifier_list_delete(p->type_qualifier_list_opt);

        free(p);
    }
}

size_t array_declarator_is_vla(const struct array_declarator* p_array_declarator)
{
    if (p_array_declarator->assignment_expression)
    {
        return !object_has_constant_value(&p_array_declarator->assignment_expression->object);
    }
    return false;
}

/*
* Returns true if the declarator tree contains a variably-modified (VM) type,
* i.e. somewhere beneath a pointer level there is a VLA array dimension.
*
* Examples that return true:
*   int (*a)[n]      pointer to VLA
*   int (**a)[n]     pointer-to-pointer to VLA
*
* Examples that return false:
*   int (*a)[4]      pointer to constant-size array (not VM)
*   int *a           plain pointer
*/
static bool declarator_has_vm_type(const struct declarator* p_declarator)
{
    /*
        Every caller guards before recursing (`if (dd->declarator) ...`), and the
        parameter is not _Opt, so a null check here is dead.
    */
    const struct direct_declarator* dd = p_declarator->direct_declarator;
    if (dd == NULL)
        return false;

    /* ( declarator ) grouping — descend into the inner declarator */
    if (dd->declarator)
        return declarator_has_vm_type(dd->declarator);

    /* array suffix — check whether this dimension is a VLA */
    if (dd->array_declarator)
    {
        if (array_declarator_is_vla(dd->array_declarator))
            return true;

        /* recurse into the base of the array declarator */
        if (dd->array_declarator->direct_declarator &&
            dd->array_declarator->direct_declarator->declarator)
            return declarator_has_vm_type(
                dd->array_declarator->direct_declarator->declarator);
    }

    return false;
}

struct array_declarator* _Owner array_declarator(struct direct_declarator* _Owner p_direct_declarator_non_null, struct parser_ctx* ctx)
{
    // direct_declarator '['          type_qualifier_list_opt           assignment_expression_opt ']'
    // direct_declarator '[' 'static' type_qualifier_list_opt           assignment_expression     ']'
    // direct_declarator '['          type_qualifier_list      'static' assignment_expression     ']'
    // direct_declarator '['          type_qualifier_list_opt  '*'           ']'

    struct direct_declarator* _Owner p_direct_declarator = p_direct_declarator_non_null;

    struct array_declarator* _Owner p_array_declarator = NULL;
    try
    {
        p_array_declarator = calloc(1, sizeof * p_array_declarator);
        if (p_array_declarator == NULL)
        {
            throw;
        }

        p_array_declarator->direct_declarator = p_direct_declarator;
        p_direct_declarator = NULL;

        if (parser_match_tk(ctx, '[') != 0)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        bool has_static = false;
        if (ctx->current->type == TK_KEYWORD_STATIC)
        {
            p_array_declarator->static_token_opt = ctx->current;
            parser_match(ctx);
            has_static = true;
        }

        if (first_of_type_qualifier(ctx))
        {
            p_array_declarator->type_qualifier_list_opt = type_qualifier_list(ctx);
            if (p_array_declarator->type_qualifier_list_opt == NULL)
            {
                throw;
            }
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (!has_static)
        {
            if (ctx->current->type == TK_KEYWORD_STATIC)
            {
                parser_match(ctx);
                has_static = true;
            }
        }

        if (has_static)
        {
            p_array_declarator->assignment_expression = checked_expression(ctx, false);

            if (p_array_declarator->assignment_expression == NULL)
                throw;
        }
        else
        {
            // optional
            if (ctx->current->type == '*')
            {
                parser_match(ctx);
            }
            else if (ctx->current->type != ']')
            {
                p_array_declarator->assignment_expression =
                    checked_expression(ctx, false);

                if (p_array_declarator->assignment_expression == NULL)
                    throw;
            }
            else
            {
            }
        }

        /*
        * C23 6.7.6.2p1 If the size is a constant expression it shall have a
        * value greater than zero.
        *
        * Zero is accepted as an extension, negative is not. Checking here
        * instead of at the sizeof computation, where a negative size looks
        * like an overflow, also covers parameters and typedefs.
        */
        if (p_array_declarator->assignment_expression != NULL &&
            type_is_integer(&p_array_declarator->assignment_expression->object.type) &&
            object_has_constant_value(&p_array_declarator->assignment_expression->object) &&
            object_to_signed_long_long(&p_array_declarator->assignment_expression->object) < 0)
        {
            diagnostic(C_ERROR_STORAGE_SIZE,
                ctx,
                p_array_declarator->assignment_expression->first_token,
                NULL,
                "array size is negative");
            throw;
        }

        if (parser_match_tk(ctx, ']') != 0)
            throw;
    }
    catch
    {
        array_declarator_delete(p_array_declarator);
        p_array_declarator = NULL;

    }

    direct_declarator_delete(p_direct_declarator);

    return p_array_declarator;
}

struct function_declarator* _Owner function_declarator(struct direct_declarator* _Owner p_direct_declarator_arg, struct parser_ctx* ctx)
{
    struct direct_declarator* _Owner p_direct_declarator = p_direct_declarator_arg; // MOVED

    struct function_declarator* _Owner p_function_declarator = calloc(1, sizeof(struct function_declarator));
    try
    {
        if (p_function_declarator == NULL)
        {
            throw;
        }

        // faz um push da funcion_scope_declarator_list que esta vivendo mais em cima
        // eh feito o pop mais em cima tb.. aqui dentro do decide usar.
        // ctx->funcion_scope_declarator_list->outer_scope = ctx->current_scope;
        // ctx->current_scope = ctx->funcion_scope_declarator_list;
        // direct_declarator '(' parameter_type_list_opt ')'

        p_function_declarator->direct_declarator = p_direct_declarator;
        p_direct_declarator = NULL; /* MOVED */
        assert(ctx->scopes.tail != NULL);
        p_function_declarator->parameters_scope.scope_level = ctx->scopes.tail->scope_level + 1; //lint 33 assert line 9676
        p_function_declarator->parameters_scope.variables.capacity = 5;
        p_function_declarator->parameters_scope.tags.capacity = 1;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        check_no_space_before_paren_style(ctx, ctx->current);
        if (parser_match_tk(ctx, '(') != 0)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type != ')')
        {
            scope_list_push(&ctx->scopes, &p_function_declarator->parameters_scope);
            p_function_declarator->parameter_type_list_opt = parameter_type_list(ctx);
            scope_list_pop(&ctx->scopes);
            if (p_function_declarator->parameter_type_list_opt == NULL)
                throw;

            /* C23 6.2.7: a struct defined in the parameter list is the same type as a later definition with the same content, so keep its tag in the enclosing scope */
            struct hash_map* p_parameters_tags = &p_function_declarator->parameters_scope.tags;
            for (int i = 0; i < p_parameters_tags->capacity; i++)
            {
                struct map_entry* p_entry = p_parameters_tags->table ? p_parameters_tags->table[i] : NULL;
                while (p_entry)
                {
                    struct map_entry* p_next = p_entry->next;
                    if (p_entry->type == TAG_TYPE_STRUCT_OR_UNION_SPECIFIER &&
                        p_entry->data.p_struct_or_union_specifier->member_declaration_list.head &&
                        hashmap_find(&ctx->scopes.tail->tags, p_entry->key) == NULL)
                    {
                        struct struct_or_union_specifier* _Owner p_moved = hashmap_remove(p_parameters_tags, p_entry->key, NULL);
                        assert(p_moved != NULL);
                        p_moved->p_parameters_scope_opt = &p_function_declarator->parameters_scope;

                        struct hash_item_set item = { 0 };
                        item.p_struct_or_union_specifier = p_moved;
                        hashmap_set(&ctx->scopes.tail->tags, p_moved->tag_name, &item);
                        hash_item_set_destroy(&item);
                    }
                    p_entry = p_next;
                }
            }
        }
        if (parser_match_tk(ctx, ')') != 0)
            throw;


    }
    catch
    {
        function_declarator_delete(p_function_declarator);
        p_function_declarator = NULL;
    }

    direct_declarator_delete(p_direct_declarator);
    return p_function_declarator;
}

void pointer_delete(struct pointer* _Owner _Opt p)
{
    if (p)
    {
        attribute_specifier_sequence_delete(p->attribute_specifier_sequence_opt);
        type_qualifier_list_delete(p->type_qualifier_list_opt);

        struct pointer* _Owner item = p->pointer;
        while (item)
        {
            struct pointer* _Owner next = item->pointer;
            attribute_specifier_sequence_delete(item->attribute_specifier_sequence_opt);
            type_qualifier_list_delete(item->type_qualifier_list_opt);
            free(item);
            item = next;
        }

        free(p);
    }
}

struct pointer* _Owner pointer_opt(struct parser_ctx* ctx)
{
    struct pointer* _Owner p = NULL;
    struct pointer* _Owner p_pointer = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        struct token* calling_convention = NULL;
        struct token* ahead = parser_look_ahead(ctx);
        if (ahead != NULL && ahead->type == '*')
        {
            /*
            * typedef void (__fastcall *pf)();
            */
            if ((ctx->current->type == TK_KEYWORD_MSVC__STDCALL ||
                ctx->current->type == TK_KEYWORD_MSVC__CDECL ||
                ctx->current->type == TK_KEYWORD_MSVC__FASTCALL))
            {
                calling_convention = ctx->current;
                parser_match(ctx);
                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }
            }
        }

        /*
            '^' is a clang block pointer (typedef void (^cb)(int);) - Apple
            SDK headers declare them unconditionally; treated as a plain
            pointer to the function type.
        */
        if (ctx->current->type == '*' || ctx->current->type == '^')
        {
            p_pointer = calloc(1, sizeof(struct pointer));
            if (p_pointer == NULL)
                throw;

            p_pointer->calling_convention = calling_convention;
            calling_convention = NULL;

            p = p_pointer;
            check_pointer_style(ctx, ctx->current);
            parser_match(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_pointer->attribute_specifier_sequence_opt = attribute_specifier_sequence_opt(ctx);
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (first_of_type_qualifier(ctx))
            {
                /* without -annotations _View is ignored, like an empty macro */
                if (ctx->current->type == TK_KEYWORD_CAKE_VIEW && ctx->options.enable_cake_contracts)
                {
                    diagnostic(C_ERROR_INVALID_QUALIFIER_FOR_POINTER,
                        ctx,
                        ctx->current,
                        NULL,
                        "invalid qualifier for pointer");
                }
                else
                {
                    p_pointer->type_qualifier_list_opt = type_qualifier_list(ctx);
                    if (p_pointer->type_qualifier_list_opt == NULL)
                    {
                        throw;
                    }
                }
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '*')
            {
                /* pointer_opt consumes all the remaining '*' */
                p_pointer->pointer = pointer_opt(ctx);
                if (p_pointer->pointer == NULL)
                    throw;
            }
        }
    }
    catch
    {
    }

    // '*' attribute_specifier_sequence_opt type_qualifier_list_opt
    // '*' attribute_specifier_sequence_opt type_qualifier_list_opt pointer
    return p;
}

void type_qualifier_list_add(struct type_qualifier_list* list, struct type_qualifier* _Owner p_item)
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

void type_qualifier_list_delete(struct type_qualifier_list* _Owner _Opt p)
{
    if (p)
    {
        struct type_qualifier* _Owner item = p->head;
        while (item)
        {
            struct type_qualifier* _Owner next = item->next;
            item->next = NULL;
            free(item);
            item = next;
        }
        free(p);
    }
}

struct type_qualifier_list* _Owner type_qualifier_list(struct parser_ctx* ctx)
{
    // type_qualifier
    // type_qualifier_list type_qualifier

    struct type_qualifier_list* _Owner p_type_qualifier_list = NULL;
    struct type_qualifier* _Owner p_type_qualifier = NULL;

    try
    {
        p_type_qualifier_list = calloc(1, sizeof(struct type_qualifier_list));
        if (p_type_qualifier_list == NULL)
            throw;

        p_type_qualifier = type_qualifier(ctx);
        if (p_type_qualifier == NULL)
            throw;

        p_type_qualifier_list->flags |= p_type_qualifier->flags;
        type_qualifier_list_add(p_type_qualifier_list, p_type_qualifier);
        p_type_qualifier = NULL; /* MOVED */

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        while (first_of_type_qualifier(ctx))
        {
            p_type_qualifier = type_qualifier(ctx);
            if (p_type_qualifier == NULL)
                throw;

            p_type_qualifier_list->flags |= p_type_qualifier->flags;
            type_qualifier_list_add(p_type_qualifier_list, p_type_qualifier);
            p_type_qualifier = NULL; /* MOVED */

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }
        }
    }
    catch
    {
        type_qualifier_list_delete(p_type_qualifier_list);
        p_type_qualifier_list = NULL;
    }

    return p_type_qualifier_list;
}

void parameter_type_list_delete(struct parameter_type_list* _Owner _Opt p)
{
    if (p)
    {
        parameter_list_delete(p->parameter_list);
        free(p);
    }
}

struct parameter_type_list* _Owner parameter_type_list(struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return NULL;

    struct parameter_type_list* _Owner p_parameter_type_list = calloc(1, sizeof(struct parameter_type_list));

    try
    {
        if (p_parameter_type_list == NULL)
            throw;

        if (ctx->current->type == '...')
        {
            parser_match(ctx);
            // parser_match_tk(ctx, '...');
            p_parameter_type_list->is_var_args = true;
            return p_parameter_type_list;
        }

        // parameter_list
        // parameter_list ',' '...'
        // ...

        p_parameter_type_list->parameter_list = parameter_list(ctx);
        if (p_parameter_type_list->parameter_list == NULL) throw;

        if (p_parameter_type_list->parameter_list->head != NULL &&
            p_parameter_type_list->parameter_list->head ==
            p_parameter_type_list->parameter_list->tail &&
            p_parameter_type_list->parameter_list->head->declarator != NULL)
        {
            if (type_is_void(&p_parameter_type_list->parameter_list->head->declarator->object.type))
            {
                p_parameter_type_list->is_void = true;
            }
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        /* already exiting with the comma consumed from parameter_list to avoid look-ahead */
        if (ctx->current->type == '...')
        {
            parser_match(ctx);
            // parser_match_tk(ctx, '...');
            p_parameter_type_list->is_var_args = true;
        }
    }
    catch
    {
        parameter_type_list_delete(p_parameter_type_list);
        p_parameter_type_list = NULL;
    }

    return p_parameter_type_list;
}

void parameter_list_add(struct parameter_list* list, struct parameter_declaration* _Owner p_item)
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

void parameter_list_delete(struct parameter_list* _Owner _Opt p)
{
    if (p)
    {
        struct parameter_declaration* _Owner item = p->head;
        while (item)
        {
            struct parameter_declaration* _Owner next = item->next;
            item->next = NULL;
            parameter_declaration_delete(item);
            item = next;
        }
        free(p);
    }
}

struct parameter_list* _Owner parameter_list(struct parser_ctx* ctx)
{
    /*
    * parameter_list
    * parameter_declaration
    * parameter_list ',' parameter_declaration
    */
    struct parameter_list* _Owner p_parameter_list = NULL;
    struct parameter_declaration* _Owner p_parameter_declaration = NULL;
    try
    {
        p_parameter_list = calloc(1, sizeof(struct parameter_list));
        if (p_parameter_list == NULL)
            throw;

        const struct token* p_first_param_token = ctx->current;
        p_parameter_declaration = parameter_declaration(ctx);
        if (p_parameter_declaration == NULL)
            throw;

        struct parameter_declaration* p_first_parameter_declaration = p_parameter_declaration;

        parameter_list_add(p_parameter_list, p_parameter_declaration);
        p_parameter_declaration = NULL; /* MOVED */

        if (ctx->current != NULL &&
            ctx->current->type == ',' &&
            p_first_parameter_declaration->declarator != NULL &&
            type_is_void(&p_first_parameter_declaration->declarator->object.type)) //lint 31 31 31 still alive
        {
            /* void followed by more parameters: int f(void, int); */
            struct token* p_token = p_first_parameter_declaration->declarator->first_token_opt;
            if (p_token == NULL)
                p_token = ctx->current;

            diagnostic(C_ERROR_VOID_PARAMETER_NOT_ALONE,
                ctx,
                p_token,
                NULL,
                "'void' must be the first and only parameter if specified");
        }

        while (ctx->current != NULL && ctx->current->type == ',')
        {
            check_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '...')
            {
                // follow
                break;
            }

            if (p_first_param_token != NULL && format_active_for(ctx, ctx->current))
            {
                format_align_to_column_if_already_wrapped(ctx->current, p_first_param_token->col);
            }

            p_parameter_declaration = parameter_declaration(ctx);
            if (p_parameter_declaration == NULL)
                throw;

            if (p_parameter_declaration->declarator != NULL &&
                type_is_void(&p_parameter_declaration->declarator->object.type))
            {
                /* void as a later parameter: int f(int, void); */
                struct token* p_token = p_parameter_declaration->declarator->first_token_opt;
                if (p_token == NULL)
                    p_token = ctx->current;

                diagnostic(C_ERROR_VOID_PARAMETER_NOT_ALONE,
                    ctx,
                    p_token,
                    NULL,
                    "'void' must be the first and only parameter if specified");
            }

            parameter_list_add(p_parameter_list, p_parameter_declaration);
            p_parameter_declaration = NULL; /* MOVED */
        }
    }
    catch
    {
        parameter_list_delete(p_parameter_list);
        p_parameter_list = NULL;
    }
    return p_parameter_list;
}

void parameter_declaration_delete(struct parameter_declaration* _Owner _Opt p)
{
    if (p)
    {
        attribute_specifier_sequence_delete(p->attribute_specifier_sequence_opt);
        declaration_specifiers_delete(p->declaration_specifiers);
        declarator_release(p->declarator);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 10173
    }
}

/*
    Reports every _Opt from p_first up to ctx->current that is not on the top level
    of a parameter (mark_parameter_opt). Called before the ';' of a declaration, so
    a //lint on that line sees it.
*/
static void report_misplaced_opt(struct parser_ctx* ctx, struct token* _Opt p_first)
{
    for (struct token* p_token = p_first; p_token != NULL && p_token != ctx->current; p_token = p_token->next)
    {
        if (p_token->type == TK_KEYWORD_CAKE_OPT &&
            (p_token->flags & TK_FLAG_FINAL) &&
            !(p_token->flags & TK_FLAG_OPT_CHECKED))
        {
            p_token->flags |= TK_FLAG_OPT_CHECKED;
            diagnostic(C_ERROR_OPT_NOT_ON_PARAMETER, ctx, p_token, NULL,
                       "'_Opt' is accepted only on a parameter: every other pointer is already nullable");
        }
    }
}

/*
    _Opt is a state annotation: it removes the contract that the caller passes
    the parameter non-null. So it is accepted only on the top level of a parameter:
    the last pointer of `T* _Opt p`, or the brackets of `T a[_Opt N]`.
    Marks those tokens; translation_unit reports every other _Opt.
*/
static void mark_parameter_opt(const struct declarator* _Opt p_declarator)
{
    if (p_declarator == NULL)
    {
        return;
    }

    const struct direct_declarator* p_direct = p_declarator->direct_declarator;
    const struct type_qualifier_list* p_list = NULL;

    /* a parenthesized declarator is the top level: T* (* _Opt p), T* (* _Opt p)(void) */
    if (p_direct != NULL && p_direct->declarator != NULL)
    {
        mark_parameter_opt(p_direct->declarator);
        return;
    }
    if (p_direct != NULL &&
        p_direct->function_declarator != NULL &&
        p_direct->function_declarator->direct_declarator != NULL &&
        p_direct->function_declarator->direct_declarator->declarator != NULL)
    {
        mark_parameter_opt(p_direct->function_declarator->direct_declarator->declarator);
        return;
    }

    if (p_direct != NULL && (p_direct->function_declarator != NULL || p_direct->array_declarator != NULL))
    {
        /* T a[_Opt N], T* a[_Opt N]: the brackets of the outermost array are the adjusted pointer; T* p(void) is not */
        if (p_direct->array_declarator != NULL &&
            p_direct->array_declarator->direct_declarator != NULL &&
            p_direct->array_declarator->direct_declarator->array_declarator == NULL &&
            p_direct->array_declarator->direct_declarator->function_declarator == NULL &&
            p_direct->array_declarator->direct_declarator->declarator == NULL)
        {
            p_list = p_direct->array_declarator->type_qualifier_list_opt;
        }
    }
    else if (p_declarator->pointer != NULL)
    {
        const struct pointer* p_last = p_declarator->pointer;
        while (p_last->pointer != NULL)
        {
            p_last = p_last->pointer;
        }
        p_list = p_last->type_qualifier_list_opt;
    }

    if (p_list == NULL)
    {
        return;
    }

    for (struct type_qualifier* p = p_list->head; p != NULL; p = p->next)
    {
        if (p->token->type == TK_KEYWORD_CAKE_OPT)
        {
            p->token->flags |= TK_FLAG_OPT_CHECKED;
        }
    }
}

/*
    _Opt among the specifiers of a parameter (`PINT _Opt p`, `_Opt int* p`):
    - the declarator adds nothing (no *, [] or ()), so the type is the typedef's:
      a pointer typedef makes _Opt the parameter's own qualifier, accepted.
    - the parameter is not a pointer (`int _Opt x`): reported here, with a message
      that names the real problem.
    Anything else (`_Opt int* p`) is left to report_misplaced_opt.
*/
static void mark_parameter_specifier_opt(struct parser_ctx* ctx, const struct parameter_declaration* p_parameter_declaration)
{
    if (p_parameter_declaration->declaration_specifiers == NULL ||
        p_parameter_declaration->declarator == NULL)
    {
        return;
    }

    const struct declarator* p_declarator = p_parameter_declaration->declarator;
    const struct type* p_type = &p_declarator->object.type;
    const bool is_pointer = type_is_pointer(p_type) || type_is_array(p_type);
    const bool declarator_is_name =
        p_declarator->pointer == NULL &&
        (p_declarator->direct_declarator == NULL ||
         (p_declarator->direct_declarator->declarator == NULL &&
          p_declarator->direct_declarator->array_declarator == NULL &&
          p_declarator->direct_declarator->function_declarator == NULL));

    for (const struct declaration_specifier* p = p_parameter_declaration->declaration_specifiers->head; p != NULL; p = p->next)
    {
        if (p->type_specifier_qualifier == NULL ||
            p->type_specifier_qualifier->type_qualifier == NULL)
        {
            continue;
        }
        struct token* p_token = p->type_specifier_qualifier->type_qualifier->token;
        if (p_token->type != TK_KEYWORD_CAKE_OPT || (p_token->flags & TK_FLAG_OPT_CHECKED))
        {
            continue;
        }
        if (!is_pointer)
        {
            p_token->flags |= TK_FLAG_OPT_CHECKED;
            diagnostic(C_ERROR_OPT_NOT_ON_PARAMETER, ctx, p_token, NULL,
                       "'_Opt' is accepted only on a pointer parameter");
        }
        else if (declarator_is_name)
        {
            p_token->flags |= TK_FLAG_OPT_CHECKED; /* PINT _Opt p */
        }
    }
}

struct parameter_declaration* _Owner parameter_declaration(struct parser_ctx* ctx)
{

    struct parameter_declaration* _Owner p_parameter_declaration = calloc(1, sizeof(struct parameter_declaration));
    try
    {
        if (p_parameter_declaration == NULL)
            throw;

        p_parameter_declaration->attribute_specifier_sequence_opt = attribute_specifier_sequence_opt(ctx);

        struct declaration_specifiers* _Owner p_declaration_specifiers =
            declaration_specifiers(ctx, STORAGE_SPECIFIER_PARAMETER | STORAGE_SPECIFIER_BLOCK_SCOPE);

        if (p_declaration_specifiers == NULL)
        {
            throw;
        }

        {
            enum storage_class_specifier_flags written_flags =
                p_declaration_specifiers->storage_class_specifier_flags &
                ~(STORAGE_SPECIFIER_PARAMETER | STORAGE_SPECIFIER_BLOCK_SCOPE);

            if (written_flags != 0 && written_flags != STORAGE_SPECIFIER_REGISTER)
            {
                diagnostic(C_ERROR_INVALID_STORAGE_CLASS_IN_PARAMETER,
                    ctx,
                    p_declaration_specifiers->first_token,
                    NULL,
                    "the only storage-class specifier allowed in a parameter declaration is 'register'");
            }
        }

        if (p_parameter_declaration->attribute_specifier_sequence_opt)
        {
            if (p_parameter_declaration->attribute_specifier_sequence_opt->attributes_flags & CAKE_ATTRIBUTE_CTOR)
            {
                p_declaration_specifiers->type_qualifier_flags |= TYPE_QUALIFIER_CAKE_OUT;
            }
            else if (p_parameter_declaration->attribute_specifier_sequence_opt->attributes_flags & CAKE_ATTRIBUTE_DTOR)
            {
                p_declaration_specifiers->type_qualifier_flags |= TYPE_QUALIFIER_CAKE_DTOR;
            }
            else if (p_parameter_declaration->attribute_specifier_sequence_opt->attributes_flags & CAKE_ATTRIBUTE_UNINIT)
            {
                p_declaration_specifiers->type_qualifier_flags |= TYPE_QUALIFIER_CAKE_UNINIT;
            }
            else if (p_parameter_declaration->attribute_specifier_sequence_opt->attributes_flags & CAKE_ATTRIBUTE_CLEAR)
            {
                p_declaration_specifiers->type_qualifier_flags |= TYPE_QUALIFIER_CAKE_CLEAR;
            }
        }
        p_parameter_declaration->declaration_specifiers = p_declaration_specifiers;

        struct token* p_token_name = NULL;

        p_parameter_declaration->declarator = declarator(ctx,
        /* specifier_qualifier_list */ NULL,
            p_parameter_declaration->declaration_specifiers,
            true /* can be abstract */,
            &p_token_name);

        if (p_parameter_declaration->declarator == NULL) throw;

        p_parameter_declaration->declarator->name_opt = p_token_name;
        p_parameter_declaration->declarator->declaration_specifiers = p_parameter_declaration->declaration_specifiers;

        struct type t = make_type_using_declarator(ctx, p_parameter_declaration->declarator);
        type_swap(&p_parameter_declaration->declarator->object.type, &t);
        type_destroy(&t);

        mark_parameter_opt(p_parameter_declaration->declarator);
        mark_parameter_specifier_opt(ctx, p_parameter_declaration);


        check_array_bracket_qualifiers(ctx,
                                       &p_parameter_declaration->declarator->object.type,
                                       true,
                                       p_parameter_declaration->declarator->first_token_opt);

        if (p_parameter_declaration->declarator->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_TYPEDEF)
        {
        }
        else
        {
            int er = make_object(&p_parameter_declaration->declarator->object.type,
                &p_parameter_declaration->declarator->object,
                MAKE_STATE_UNITIALIZED,
                &ctx->options.platform);

            if (er != 0)
            {
                // diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, p_init_declarator->p_declarator->first_token_opt, NULL, "incomplete struct/union type");
                // throw;
            }
        }

        if (p_parameter_declaration->declarator->name_opt)
        {
            free(p_parameter_declaration->declarator->object.member_designator);
            p_parameter_declaration->declarator->object.member_designator = strdup(p_parameter_declaration->declarator->name_opt->lexeme);
        }

        object_set_any(&p_parameter_declaration->declarator->object);

        if (p_parameter_declaration->attribute_specifier_sequence_opt)
        {
            p_parameter_declaration->declarator->object.type.attributes_flags |=
                p_parameter_declaration->attribute_specifier_sequence_opt->attributes_flags;
        }

        p_parameter_declaration->declarator->object.type.storage_class_specifier_flags |= STORAGE_SPECIFIER_PARAMETER;

        if (p_parameter_declaration->declarator->name_opt)
            naming_convention_parameter(ctx, p_parameter_declaration->declarator->name_opt);

        // coloca o pametro no escpo atual que deve apontar para escopo paramtros
        // da funcao .
        // 
        // assert ctx->current_scope->variables parametrosd
        if (p_parameter_declaration->declarator->name_opt)
        {
            struct map_entry* p_previous_entry =
                hashmap_find(&ctx->scopes.tail->variables, p_parameter_declaration->declarator->name_opt->lexeme);

            if (p_previous_entry != NULL &&
                p_previous_entry->type == TAG_TYPE_DECLARATOR &&
                p_previous_entry->data.p_declarator != NULL)
            {
                diagnostic(C_ERROR_REDECLARATION,
                    ctx,
                    p_parameter_declaration->declarator->name_opt,
                    NULL,
                    "redefinition of parameter '%s'", p_parameter_declaration->declarator->name_opt->lexeme);
            }

            struct hash_item_set item = { 0 };
            item.p_declarator = declarator_share(p_parameter_declaration->declarator);

            assert(p_parameter_declaration->declarator->name_opt != NULL); // add_ref will not change that

            /* void parameter has no name */
            hashmap_set(&ctx->scopes.tail->variables,
                p_parameter_declaration->declarator->name_opt->lexeme,
                &item);

            /* print_scope(ctx->current_scope); */
            hash_item_set_destroy(&item);

            rename_record(&ctx->options, p_parameter_declaration->declarator->name_opt, p_parameter_declaration->declarator->name_opt); //lint 35 assert line 10309
            if (find_definition_is_cursor(ctx, p_parameter_declaration->declarator->name_opt)) //lint 35 assert line 10309
                find_definition_set_declarator(ctx, p_parameter_declaration->declarator);
        }
    }
    catch
    {
        parameter_declaration_delete(p_parameter_declaration);
        p_parameter_declaration = NULL;
    }

    return p_parameter_declaration;
}

void print_declarator(struct osstream* ss, struct declarator* p_declarator, bool is_abstract);

void print_direct_declarator(struct osstream* ss, struct direct_declarator* p_direct_declarator, bool is_abstract)
{
    if (p_direct_declarator->declarator)
    {
        ss_fprintf(ss, "(");
        print_declarator(ss, p_direct_declarator->declarator, is_abstract);
        ss_fprintf(ss, ")");
    }

    if (p_direct_declarator->name_opt && !is_abstract)
    {
        /* if is_abstract is true, do not print the identifier name */
        ss_fprintf(ss, "%s", p_direct_declarator->name_opt->lexeme);
    }

    if (p_direct_declarator->function_declarator)
    {
        assert(p_direct_declarator->function_declarator->direct_declarator != NULL);

        print_direct_declarator(ss, p_direct_declarator->function_declarator->direct_declarator, is_abstract); //lint 35 assert line 10352

        ss_fprintf(ss, "(");
        struct parameter_list* p_parameter_list =
            p_direct_declarator->function_declarator->parameter_type_list_opt ?
            p_direct_declarator->function_declarator->parameter_type_list_opt->parameter_list :
            NULL;
        struct parameter_declaration* p_parameter_declaration =
            p_parameter_list ? p_parameter_list->head : NULL;

        while (p_parameter_declaration)
        {
            if (p_parameter_list != NULL && p_parameter_declaration != p_parameter_list->head)
                ss_fprintf(ss, ",");

            print_declaration_specifiers(ss, p_parameter_declaration->declaration_specifiers);
            ss_fprintf(ss, " ");

            if (p_parameter_declaration->declarator)
                print_declarator(ss, p_parameter_declaration->declarator, is_abstract);

            p_parameter_declaration = p_parameter_declaration->next;
        }
        // ... TODO
        ss_fprintf(ss, ")");
    }
    if (p_direct_declarator->array_declarator)
    {
        // TODO
        ss_fprintf(ss, "[]");
    }
}

const struct direct_declarator* get_innermost_direct_declarator(const struct direct_declarator* _Opt p)
{
    if (p == NULL)
        return NULL;

    const struct direct_declarator* previous = p;

    while (p != NULL)
    {
        if (p->declarator && p->declarator->direct_declarator)
            p = p->declarator->direct_declarator;
        else if (p->array_declarator && p->array_declarator->direct_declarator)
            p = p->array_declarator->direct_declarator;
        else if (p->function_declarator && p->function_declarator->direct_declarator)
            p = p->function_declarator->direct_declarator;
        else
            break;

        if (p->name_opt == NULL &&
            p->declarator == NULL &&
            p->array_declarator == NULL &&
            p->function_declarator == NULL)
            break;

        previous = p;
    }

    return previous;
}




const struct declarator* declarator_get_function_definition_const(const struct declarator* declarator)
{
    const struct declarator* p_function_defined = NULL;
    if (declarator->function_body)
    {
        p_function_defined = declarator;
    }

    if (!p_function_defined &&
        declarator->p_complete_declarator &&
        declarator->p_complete_declarator->function_body)
    {
        p_function_defined = declarator->p_complete_declarator;
    }

    if (!p_function_defined &&
        declarator->p_complete_declarator &&
        declarator->p_complete_declarator->p_complete_declarator &&
        declarator->p_complete_declarator->p_complete_declarator->function_body)
    {
        p_function_defined = declarator->p_complete_declarator->p_complete_declarator;
    }

    assert(p_function_defined == NULL || (p_function_defined && p_function_defined->function_body));
    return p_function_defined;
}


struct declarator* declarator_get_function_definition(struct declarator* declarator)
{
    struct declarator* p_function_defined = NULL;
    if (declarator->function_body)
    {
        p_function_defined = declarator;
    }

    if (!p_function_defined &&
        declarator->p_complete_declarator &&
        declarator->p_complete_declarator->function_body)
    {
        p_function_defined = declarator->p_complete_declarator;
    }

    if (!p_function_defined &&
        declarator->p_complete_declarator &&
        declarator->p_complete_declarator->p_complete_declarator &&
        declarator->p_complete_declarator->p_complete_declarator->function_body)
    {
        p_function_defined = declarator->p_complete_declarator->p_complete_declarator;
    }

    assert(p_function_defined == NULL || (p_function_defined && p_function_defined->function_body));
    return p_function_defined;
}


void print_declarator(struct osstream* ss, struct declarator* p_declarator, bool is_abstract)
{
    bool first = true;
    if (p_declarator->pointer)
    {
        struct pointer* p = p_declarator->pointer;
        while (p)
        {
            if (p->type_qualifier_list_opt)
            {
                print_type_qualifier_flags(ss, &first, p->type_qualifier_list_opt->flags);
            }
            ss_fprintf(ss, "*");
            p = p->pointer;
        }
    }
    if (p_declarator->direct_declarator)
        print_direct_declarator(ss, p_declarator->direct_declarator, is_abstract);
}

void type_name_delete(struct type_name* _Owner _Opt p)
{
    if (p)
    {
        specifier_qualifier_list_delete(p->specifier_qualifier_list);
        type_destroy(&p->type);
        declarator_release(p->abstract_declarator);
        free(p);
    }
}

struct type_name* _Owner type_name(struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return NULL;

    struct type_name* _Owner p_type_name = calloc(1, sizeof(struct type_name));
    try
    {
        if (p_type_name == NULL) throw;

        p_type_name->first_token = ctx->current;

        struct specifier_qualifier_list* _Owner p_specifier_qualifier_list =
            specifier_qualifier_list(ctx);

        if (p_specifier_qualifier_list == NULL)
        {
            throw;
        }

        p_type_name->specifier_qualifier_list = p_specifier_qualifier_list;

        struct declarator* _Owner p_declarator = declarator(ctx,
            p_type_name->specifier_qualifier_list, // ??
        /* declaration_specifiers */ NULL,
            true /* DEVE SER TODO */,
            NULL);

        if (p_declarator == NULL)
            throw;

        p_type_name->abstract_declarator = p_declarator;

        p_type_name->abstract_declarator->specifier_qualifier_list = p_type_name->specifier_qualifier_list;

        struct type t = make_type_using_declarator(ctx, p_type_name->abstract_declarator);
        type_swap(&p_type_name->abstract_declarator->object.type, &t);
        type_destroy(&t);

        check_array_bracket_qualifiers(ctx,
                                       &p_type_name->abstract_declarator->object.type,
                                       false,
                                       p_type_name->first_token);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        struct token* p_prev = ctx->current->prev;
        if (p_prev == NULL)
            throw;

        p_type_name->last_token = p_prev;
        p_type_name->type = type_dup(&p_type_name->abstract_declarator->object.type);

    }
    catch
    {
        type_name_delete(p_type_name);
        p_type_name = NULL;
    }

    return p_type_name;
}

void braced_initializer_delete(struct braced_initializer* _Owner _Opt p)
{
    if (p)
    {
        initializer_list_delete(p->initializer_list);
        free(p);
    }
}

bool braced_initializer_is_empty(const struct braced_initializer* p_braced_initializer)
{
    return p_braced_initializer->initializer_list == NULL;
}

struct braced_initializer* _Owner braced_initializer(struct parser_ctx* ctx)
{
    /*
    * { }
    * { initializer-list }
    * { initializer-list , }
    */

    struct braced_initializer* _Owner p_bracket_initializer_list = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_bracket_initializer_list = calloc(1, sizeof(struct braced_initializer));

        if (p_bracket_initializer_list == NULL)
            throw;

        p_bracket_initializer_list->first_token = ctx->current;
        format_align_own_line_brace_if_present(ctx, p_bracket_initializer_list->first_token);

        if (parser_match_tk(ctx, '{') != 0)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type != '}')
        {
            p_bracket_initializer_list->initializer_list = initializer_list(ctx, false);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_bracket_initializer_list->last_token = ctx->current;
        format_align_own_line_brace_if_present(ctx, p_bracket_initializer_list->last_token);

        if (parser_match_tk(ctx, '}') != 0)
            throw;
    }
    catch
    {
        braced_initializer_delete(p_bracket_initializer_list);
        p_bracket_initializer_list = NULL;
    }
    return p_bracket_initializer_list;
}

void initializer_delete(struct initializer* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->assignment_expression);
        braced_initializer_delete(p->braced_initializer);
        free(p);
    }
}

struct initializer* _Owner initializer(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * initializer:
    * assignment-expression
    * braced-initializer
    */

    struct initializer* _Owner p_initializer = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_initializer = calloc(1, sizeof(struct initializer));
        if (p_initializer == NULL)
            throw;

        p_initializer->first_token = ctx->current;

        if (ctx->current->type == '{')
        {
            p_initializer->braced_initializer = braced_initializer(ctx);
            if (p_initializer->braced_initializer == NULL) throw;
        }
        else
        {
            p_initializer->assignment_expression = checked_expression(ctx, is_discarded);
            if (p_initializer->assignment_expression == NULL) throw;
        }
    }
    catch
    {
        initializer_delete(p_initializer);
        p_initializer = NULL;
    }
    return p_initializer;
}

void defer_list_add(struct defer_list* list, struct defer_list_item* _Owner p_item)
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

void defer_list_destroy(_Dtor struct defer_list* p)
{

    struct defer_list_item* _Owner item = p->head;
    while (item)
    {
        struct defer_list_item* _Owner next = item->next;
        item->next = NULL;
        free(item);
        item = next;
    }
    // free(p);
}

void initializer_list_add(struct initializer_list* list, struct initializer_list_item* _Owner p_item)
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

void initializer_list_item_delete(struct initializer_list_item* _Owner _Opt p)
{
    if (p)
    {
        designation_delete(p->designation);
        initializer_delete(p->initializer);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 10743
    }
}

void initializer_list_delete(struct initializer_list* _Owner _Opt p)
{
    if (p)
    {
        struct initializer_list_item* _Owner item = p->head;
        while (item)
        {
            struct initializer_list_item* _Owner next = item->next;
            item->next = NULL;
            initializer_list_item_delete(item);
            item = next;
        }
        free(p);
    }
}
struct initializer_list* _Owner initializer_list(struct parser_ctx* ctx, bool is_discarded)
{
    /*
    * initializer-list:
    * designation _Opt initializer
    * initializer-list , designation _Opt initializer
    */

    struct initializer_list* _Owner p_initializer_list = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            return NULL;
        }

        p_initializer_list = calloc(1, sizeof(struct initializer_list));
        if (p_initializer_list == NULL)
            throw;

        p_initializer_list->first_token = ctx->current;

        struct initializer_list_item* _Owner p_initializer_list_item = calloc(1, sizeof * p_initializer_list_item);
        if (p_initializer_list_item == NULL)
            throw;

        struct designation* _Owner p_designation = NULL;
        if (first_of_designator(ctx))
        {
            p_designation = designation(ctx);
            if (p_designation == NULL)
            {
                initializer_list_item_delete(p_initializer_list_item);
                p_initializer_list_item = NULL;
                throw;
            }
            p_initializer_list_item->designation = p_designation;
        }

        struct initializer* _Owner p_initializer = initializer(ctx, is_discarded);

        if (p_initializer == NULL)
        {
            /*
                p_designation, if any, is already stored in
                p_initializer_list_item->designation -- freed by
                initializer_list_item_delete below, not here.
            */
            initializer_list_item_delete(p_initializer_list_item);
            p_initializer_list_item = NULL;
            throw;
        }

        p_initializer_list_item->initializer = p_initializer;

        initializer_list_add(p_initializer_list, p_initializer_list_item);
        p_initializer_list_item = NULL; // MOVED
        // p_initializer_list->size++;

        while (ctx->current != NULL && ctx->current->type == ',')
        {
            check_space_after_comma_style(ctx, ctx->current);

            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '}')
                break; // follow

            p_initializer_list_item = calloc(1, sizeof * p_initializer_list_item);
            if (p_initializer_list_item == NULL)
                throw;

            struct designation* _Owner p_designation2 = NULL;
            if (first_of_designator(ctx))
            {
                p_designation2 = designation(ctx);
                if (p_designation2 == NULL)
                {
                    initializer_list_item_delete(p_initializer_list_item);
                    p_initializer_list_item = NULL;
                    throw;
                }
            }
            p_initializer_list_item->designation = p_designation2;

            struct initializer* _Owner p_initializer2 = initializer(ctx, is_discarded);
            if (p_initializer2 == NULL)
            {
                /*
                    p_designation2 is already stored in
                    p_initializer_list_item->designation -- freed by
                    initializer_list_item_delete below, not here.
                */
                initializer_list_item_delete(p_initializer_list_item);
                p_initializer_list_item = NULL;
                throw;
            }
            p_initializer_list_item->initializer = p_initializer2;

            initializer_list_add(p_initializer_list, p_initializer_list_item);
            p_initializer_list_item = NULL; // MOVED
            p_initializer_list->size++;
        }
    }
    catch
    {
        initializer_list_delete(p_initializer_list);
        p_initializer_list = NULL;
    }
    return p_initializer_list;
}

void designation_delete(struct designation* _Owner _Opt p)
{
    if (p)
    {
        designator_list_delete(p->designator_list);
        free(p);
    }
}

struct designation* _Owner designation(struct parser_ctx* ctx)
{
    // designator_list '='
    struct designation* _Owner p_designation = NULL;
    try
    {
        p_designation = calloc(1, sizeof(struct designation));
        if (p_designation == NULL)
            throw;

        struct designator_list* _Owner p_designator_list = designator_list(ctx);

        if (p_designator_list == NULL)
            throw;

        p_designation->designator_list = p_designator_list;

        if (parser_match_tk(ctx, '=') != 0)
            throw;
    }
    catch
    {
        designation_delete(p_designation);
        p_designation = NULL;
    }
    return p_designation;
}

void designator_list_add(struct designator_list* list, struct designator* _Owner p_item)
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

void designator_list_delete(struct designator_list* _Owner _Opt p)
{
    if (p)
    {
        struct designator* _Owner item = p->head;
        while (item)
        {
            struct designator* _Owner next = item->next;
            item->next = NULL;
            designator_delete(item);
            item = next;
        }
        free(p);
    }
}

struct designator_list* _Owner designator_list(struct parser_ctx* ctx)
{
    // designator
    // designator_list designator
    struct designator_list* _Owner p_designator_list = NULL;
    struct designator* _Owner p_designator = NULL;
    try
    {
        p_designator_list = calloc(1, sizeof(struct designator_list));
        if (p_designator_list == NULL)
            throw;

        p_designator = designator(ctx);
        if (p_designator == NULL)
            throw;
        designator_list_add(p_designator_list, p_designator);
        p_designator = NULL; /* MOVED */

        while (ctx->current != NULL && first_of_designator(ctx))
        {
            p_designator = designator(ctx);
            if (p_designator == NULL)
                throw;
            designator_list_add(p_designator_list, p_designator);
            p_designator = NULL; /* MOVED */
        }
    }
    catch
    {
        designator_list_delete(p_designator_list);
        p_designator_list = NULL;
    }

    return p_designator_list;
}

void designator_delete(struct designator* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        expression_delete(p->constant_expression_opt);
        free(p); //lint 29 assert line 10990
    }
}

struct designator* _Owner designator(struct parser_ctx* ctx)
{
    // '[' constant_expression ']'
    // '.' identifier
    struct designator* _Owner p_designator = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_designator = calloc(1, sizeof(struct designator));
        if (p_designator == NULL)
            throw;

        if (ctx->current->type == '[')
        {
            if (parser_match_tk(ctx, '[') != 0)
                throw;
            p_designator->constant_expression_opt = constant_expression(ctx, true, false);
            if (p_designator->constant_expression_opt != NULL &&
                !type_is_integer(&p_designator->constant_expression_opt->object.type))
            {
                diagnostic(C_ERROR_ARRAY_DESIGNATOR_NOT_INTEGER_CONSTANT,
                    ctx,
                    p_designator->constant_expression_opt->first_token,
                    NULL,
                    "array designator must be an integer constant expression");
            }
            if (parser_match_tk(ctx, ']') != 0)
                throw;
        }
        else if (ctx->current->type == '.')
        {
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_designator->token = ctx->current;
            if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                throw;
        }
    }
    catch
    {
        designator_delete(p_designator);
        p_designator = NULL;
    }

    return p_designator;
}

void static_assertion_delete(struct static_assertion* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->constant_expression);
        static_assertion_delete(p->next);
        free(p);
    }
}

void pragma_declaration_delete(struct pragma_declaration* _Owner _Opt p)
{
    if (p)
    {
        free(p);
    }
}

void execute_pragma_declaration(struct parser_ctx* ctx, struct pragma_declaration* p_pragma)
{
    struct token* p_pragma_token = p_pragma->first_token;

    try
    {
        if (p_pragma_token->type != TK_PRAGMA)
            throw;

        p_pragma_token = pragma_declaration_match(p_pragma_token);
        if (p_pragma_token == NULL)
            throw;

        if ((strcmp(p_pragma_token->lexeme, "CAKE") == 0 ||
            strcmp(p_pragma_token->lexeme, "cake") == 0))
        {
            /*
            * optional
            */
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;
        }

        bool is_standard_pragma = false;

        if ((strcmp(p_pragma_token->lexeme, "STDC") == 0))
        {
            /*
            * optional
            */
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;
            is_standard_pragma = true;
        }

        if (strcmp(p_pragma_token->lexeme, "diagnostic") == 0)
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);

            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "push") == 0)
            {
                // #pragma GCC diagnostic push
                if (ctx->options.diagnostic_stack.top_index <
                    sizeof(ctx->options.diagnostic_stack) / sizeof(ctx->options.diagnostic_stack.stack[0]))
                {
                    ctx->options.diagnostic_stack.top_index++;
                    ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index] =
                        ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index - 1];
                }
                p_pragma_token = pragma_declaration_match(p_pragma_token);
            }
            else if (strcmp(p_pragma_token->lexeme, "pop") == 0)
            {
                // #pragma CAKE diagnostic pop
                if (ctx->options.diagnostic_stack.top_index > 0)
                {
                    ctx->options.diagnostic_stack.top_index--;
                }
                p_pragma_token = pragma_declaration_match(p_pragma_token);
            }
            else if (strcmp(p_pragma_token->lexeme, "error") == 0 ||
                strcmp(p_pragma_token->lexeme, "warning") == 0 ||
                strcmp(p_pragma_token->lexeme, "note") == 0 ||
                strcmp(p_pragma_token->lexeme, "ignored") == 0)
            {
                const bool is_error = strcmp(p_pragma_token->lexeme, "error") == 0;
                const bool is_warning = strcmp(p_pragma_token->lexeme, "warning") == 0;
                const bool is_note = strcmp(p_pragma_token->lexeme, "note") == 0;
                const bool is_ignored = strcmp(p_pragma_token->lexeme, "ignored") == 0;

                p_pragma_token = pragma_declaration_match(p_pragma_token);
                if (p_pragma_token == NULL)
                    throw;

                if (p_pragma_token->type != TK_PPNUMBER)
                {
                    diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected a number");
                    throw;
                }

                while (p_pragma_token != NULL && p_pragma_token->type == TK_PPNUMBER)
                {
                    const unsigned long long w = (unsigned long long)atoi(p_pragma_token->lexeme);

                    if (is_error)
                        options_set_error(&ctx->options, w, true);
                    else if (is_warning)
                        options_set_warning(&ctx->options, w, true);
                    else if (is_note)
                        options_set_note(&ctx->options, w, true);
                    else if (is_ignored)
                    {
                        options_set_error(&ctx->options, w, false);
                        options_set_warning(&ctx->options, w, false);
                        options_set_note(&ctx->options, w, false);
                    }
                    p_pragma_token = pragma_declaration_match(p_pragma_token);
                }
            }
            else
            {
                diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "unknown diagnostic command '%s'", p_pragma_token->lexeme);
                throw;
            }
        }
        else if (p_pragma_token && strcmp(p_pragma_token->lexeme, "flow") == 0)
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "limit") == 0)
            {
                /* #pragma flow limit N: objects tracked per function before warning 97 (tests use a small one) */
                p_pragma_token = pragma_declaration_match(p_pragma_token);
                if (p_pragma_token == NULL || p_pragma_token->type != TK_PPNUMBER)
                {
                    diagnostic(W_ATTRIBUTES, ctx, p_pragma_token ? p_pragma_token : ctx->current, NULL, "expected a number");
                    throw;
                }
                ctx->options.flow_max_tracked_objects = atoi(p_pragma_token->lexeme);
                p_pragma_token = pragma_declaration_match(p_pragma_token);
            }
            else
            {
                if (strcmp(p_pragma_token->lexeme, "enable") != 0 &&
                    strcmp(p_pragma_token->lexeme, "disable") != 0)
                {
                    diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected 'enable', 'disable' or 'limit'");
                    throw;
                }

                const bool flow1_enable = strcmp(p_pragma_token->lexeme, "enable") == 0;

                p_pragma_token = pragma_declaration_match(p_pragma_token);

                ctx->options.flow_analysis = flow1_enable;
            }
        }
        else if (p_pragma_token && strcmp(p_pragma_token->lexeme, "safety") == 0)
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "enable") != 0 &&
                strcmp(p_pragma_token->lexeme, "disable") != 0)
            {
                diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected 'enable' or 'disable'");
                throw;
            }

            const bool safety_enable = strcmp(p_pragma_token->lexeme, "enable") == 0;

            p_pragma_token = pragma_declaration_match(p_pragma_token);

            /* Cake contracts + flow */
            ctx->options.enable_cake_contracts = safety_enable;
            ctx->options.flow_analysis = safety_enable;
        }
        else if (p_pragma_token && strcmp(p_pragma_token->lexeme, "pack") == 0)
        {
            /*
              #pragma pack(push, n)  #pragma pack(push)  #pragma pack(pop)
              #pragma pack(n)        #pragma pack()
            */
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL || p_pragma_token->type != '(')
                throw;

            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (p_pragma_token->type == ')')
            {
                ctx->pack_alignment = 0;
            }
            else if (strcmp(p_pragma_token->lexeme, "pop") == 0)
            {
                if (ctx->pack_stack_top > 0)
                {
                    ctx->pack_stack_top--;
                    ctx->pack_alignment = ctx->pack_stack[ctx->pack_stack_top];
                }
                else
                {
                    ctx->pack_alignment = 0;
                }
            }
            else
            {
                if (strcmp(p_pragma_token->lexeme, "push") == 0)
                {
                    if (ctx->pack_stack_top < _Countof(ctx->pack_stack))
                    {
                        ctx->pack_stack[ctx->pack_stack_top] = ctx->pack_alignment;
                        ctx->pack_stack_top++;
                    }

                    p_pragma_token = pragma_declaration_match(p_pragma_token);
                    if (p_pragma_token == NULL)
                        throw;

                    if (p_pragma_token->type == ',')
                    {
                        p_pragma_token = pragma_declaration_match(p_pragma_token);
                        if (p_pragma_token == NULL)
                            throw;
                    }
                }

                if (p_pragma_token->type == TK_PPNUMBER)
                {
                    ctx->pack_alignment = atoi(p_pragma_token->lexeme);
                }
            }
        }
        else if (is_standard_pragma && p_pragma_token &&
            (strcmp(p_pragma_token->lexeme, "FP_CONTRACT") == 0 ||
                strcmp(p_pragma_token->lexeme, "FENV_ACCESS") == 0 ||
                strcmp(p_pragma_token->lexeme, "CX_LIMITED_RANGE") == 0))
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "ON") != 0 &&
                strcmp(p_pragma_token->lexeme, "OFF") != 0 &&
                strcmp(p_pragma_token->lexeme, "DEFAULT") != 0)
            {
                diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected ON, OFF or DEFAULT");
                throw;
            }
        }
        else if (is_standard_pragma && p_pragma_token && strcmp(p_pragma_token->lexeme, "FENV_DEC_ROUND") == 0)
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "FE_DEC_DOWNWARD") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DEC_TONEAREST") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DEC_TONEARESTFROMZERO") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DEC_TOWARDZERO") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DEC_UPWARD") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DEC_DYNAMIC") != 0)
            {
                diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected FE_DEC_DOWNWARD, FE_DEC_TONEAREST, FE_DEC_TONEARESTFROMZERO, FE_DEC_TOWARDZERO, FE_DEC_UPWARD or FE_DEC_DYNAMIC");
                throw;
            }
        }
        else if (is_standard_pragma && p_pragma_token && strcmp(p_pragma_token->lexeme, "FENV_ROUND") == 0)
        {
            p_pragma_token = pragma_declaration_match(p_pragma_token);
            if (p_pragma_token == NULL)
                throw;

            if (strcmp(p_pragma_token->lexeme, "FE_DOWNWARD") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_TONEAREST") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_TONEARESTFROMZERO") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_TOWARDZERO") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_UPWARD") != 0 &&
                strcmp(p_pragma_token->lexeme, "FE_DYNAMIC") != 0)
            {
                diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "expected 'enable' or 'disable'");
                throw;
            }
        }
        else if (strcmp(p_pragma_token->lexeme, "comment") == 0)
        {
            // MSVC pragma comment
        }
        else if (strcmp(p_pragma_token->lexeme, "warning") == 0)
        {
            // MSVC pragma warning
        }
        else if (strcmp(p_pragma_token->lexeme, "once") == 0)
        {

        }
        else
        {
            /*
            * TODO
            * #pragma warning(push)
            * #pragma warning(disable:4001)
            */
            diagnostic(W_ATTRIBUTES, ctx, p_pragma_token, NULL, "unknown pragma '%s'", p_pragma_token->lexeme);
            // throw;
        }
    }
    catch
    {
    }
}

struct pragma_declaration* _Owner pragma_declaration(struct parser_ctx* ctx)
{
    struct pragma_declaration* _Owner p_pragma_declaration = NULL;
    try
    {
        if (ctx->current == NULL || ctx->current->type != TK_PRAGMA)
        {
            assert(false);
            throw;
        }

        p_pragma_declaration = calloc(1, sizeof(struct pragma_declaration));
        if (p_pragma_declaration == NULL)
            throw;

        p_pragma_declaration->first_token = ctx->current;
        parser_match(ctx);

        while (ctx->current && ctx->current->type != TK_PRAGMA_END)
        {
            ctx->current = ctx->current->next;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_pragma_declaration->last_token = ctx->current;
        parser_match(ctx);

        execute_pragma_declaration(ctx, p_pragma_declaration);
    }
    catch
    {
        pragma_declaration_delete(p_pragma_declaration);
        p_pragma_declaration = NULL;
    }

    return p_pragma_declaration;
}

struct static_assertion* _Owner static_assertion(struct parser_ctx* ctx)
{

    /*
    * static_assert-declaration:
    * "static_assert" ( constant-expression , string-literal ) ;
    * "static_assert" ( constant-expression ) ;
    */

    struct static_assertion* _Owner p_static_assertion = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_static_assertion = calloc(1, sizeof(struct static_assertion));
        if (p_static_assertion == NULL)
            throw;

        p_static_assertion->first_token = ctx->current;
        struct token* position = ctx->current;

        parser_match(ctx);

        if (parser_match_tk(ctx, '(') != 0)
            throw;

        /* flow analysis does not evaluate _Static_assert: always require a constant */
        bool show_error_if_not_constant = false;
        if (p_static_assertion->first_token->type == TK_KEYWORD__STATIC_ASSERT)
        {
            show_error_if_not_constant = true;
        }

        /* static_debug() prints the whole flow map */
        const bool is_static_debug = position->type == TK_KEYWORD_CAKE_STATIC_DEBUG ||
            position->type == TK_KEYWORD_CAKE_STATIC_DEBUG_EX;
        if (!(is_static_debug && ctx->current != NULL && ctx->current->type == ')'))
        {
            struct expression* _Owner p_constant_expression = constant_expression(ctx, show_error_if_not_constant, false);
            if (p_constant_expression == NULL)
                throw;

            p_static_assertion->constant_expression = p_constant_expression;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == ',')
        {
            parser_match(ctx);
            p_static_assertion->string_literal_opt = ctx->current;
            if (parser_match_tk(ctx, TK_STRING_LITERAL) != 0)
                throw;
        }

        if (parser_match_tk(ctx, ')') != 0)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_static_assertion->last_token = ctx->current;

        if (position->type == TK_KEYWORD__STATIC_ASSERT &&
            p_static_assertion->constant_expression != NULL)
        {
            if (object_has_constant_value(&p_static_assertion->constant_expression->object) &&
                !object_is_true(&p_static_assertion->constant_expression->object))
            {
                if (p_static_assertion->string_literal_opt)
                {
                    diagnostic(C_ERROR_STATIC_ASSERT_FAILED, ctx, position, NULL, "static_assert failed %s",
                        p_static_assertion->string_literal_opt->lexeme);
                }
                else
                {
                    diagnostic(C_ERROR_STATIC_ASSERT_FAILED, ctx, position, NULL, "static_assert failed");
                }
            }
        }
    }
    catch
    {
        static_assertion_delete(p_static_assertion);
        p_static_assertion = NULL;
    }

    return p_static_assertion;
}

void attribute_specifier_sequence_add(struct attribute_specifier_sequence* list, struct attribute_specifier* _Owner p_item)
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

void attribute_specifier_sequence_delete(struct attribute_specifier_sequence* _Owner _Opt p)
{
    if (p)
    {
        struct attribute_specifier* _Owner item = p->head;
        while (item)
        {
            struct attribute_specifier* _Owner next = item->next;
            item->next = NULL;
            attribute_specifier_delete(item);
            item = next;
        }
        free(p);
    }
}

struct attribute_specifier_sequence* _Owner attribute_specifier_sequence_opt(struct parser_ctx* ctx)
{
    struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (first_of_attribute_specifier(ctx))
        {
            p_attribute_specifier_sequence = calloc(1, sizeof(struct attribute_specifier_sequence));
            if (p_attribute_specifier_sequence == NULL)
                throw;

            p_attribute_specifier_sequence->first_token = ctx->current;

            while (ctx->current != NULL && first_of_attribute_specifier(ctx))
            {
                if (ctx->current->type == TK_KEYWORD_GCC__ATTRIBUTE)
                {
                    gcc_attribute_specifier_opt(ctx, p_attribute_specifier_sequence);
                }
                else if (ctx->current->type == TK_KEYWORD_MSVC__DECLSPEC)
                {
                    p_attribute_specifier_sequence->msvc_declspec_flags |= msvc_declspec_sequence_opt(ctx);
                }
                else if (ctx->current->type == TK_KEYWORD__ASM)
                {
                    if (ctx->options.platform.dialect_gcc_like_asm_label)
                    {
                        /* GCC also uses asm as attribute */
                        struct asm_statement* _Owner p3 = gcc_asm(ctx, false);
                        asm_statement_delete(p3);
                    }
                }
                else
                {
                    struct attribute_specifier* _Owner p_attribute_specifier = attribute_specifier(ctx);
                    if (p_attribute_specifier == NULL)
                        throw;

                    p_attribute_specifier_sequence->last_token = p_attribute_specifier->last_token;

                    assert(p_attribute_specifier->attribute_list != NULL);
                    p_attribute_specifier_sequence->attributes_flags |=
                        p_attribute_specifier->attribute_list->attributes_flags; //lint 33 assert line 11587

                    attribute_specifier_sequence_add(p_attribute_specifier_sequence, p_attribute_specifier);
                }

            }


            if (ctx->current == NULL)
            {
                //TODO
            }
            else
            {
                //should not fail , but it can fail if ctx->current is EOF
                p_attribute_specifier_sequence->last_token = previous_parser_token(ctx->current);
            }
        }
    }
    catch
    {
        attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
        p_attribute_specifier_sequence = NULL;
    }

    return p_attribute_specifier_sequence;
}

static struct attribute_specifier_sequence* _Owner attribute_specifier_sequence(struct parser_ctx* ctx)
{
    // attribute_specifier_sequence_opt attribute_specifier
    struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence = NULL;
    try
    {
        p_attribute_specifier_sequence = calloc(1, sizeof(struct attribute_specifier_sequence));
        if (p_attribute_specifier_sequence == NULL)
            throw;

        while (first_of_attribute_specifier(ctx))
        {
            struct attribute_specifier* _Owner p_attribute_specifier = attribute_specifier(ctx);
            if (p_attribute_specifier == NULL) throw;

            attribute_specifier_sequence_add(p_attribute_specifier_sequence, p_attribute_specifier);
        }
    }
    catch
    {
        attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
        p_attribute_specifier_sequence = NULL;
    }

    return p_attribute_specifier_sequence;
}

void attribute_specifier_delete(struct attribute_specifier* _Owner _Opt p)
{
    if (p)
    {
        attribute_list_delete(p->attribute_list);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 11644
    }
}

struct attribute_specifier* _Owner attribute_specifier(struct parser_ctx* ctx)
{
    struct attribute_specifier* _Owner p_attribute_specifier = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_attribute_specifier = calloc(1, sizeof(struct attribute_specifier));
        if (p_attribute_specifier == NULL)
            throw;

        p_attribute_specifier->first_token = ctx->current;

        // '[' '[' attribute_list ']' ']'
        if (parser_match_tk(ctx, '[') != 0)
            throw;
        if (parser_match_tk(ctx, '[') != 0)
            throw;

        struct attribute_list* _Owner p_attribute_list = attribute_list(ctx);

        if (p_attribute_list == NULL)
            throw;

        attribute_list_delete(p_attribute_specifier->attribute_list);
        p_attribute_specifier->attribute_list = p_attribute_list;

        if (parser_match_tk(ctx, ']') != 0)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_attribute_specifier->last_token = ctx->current;
        if (parser_match_tk(ctx, ']') != 0)
            throw;
    }
    catch
    {
        attribute_specifier_delete(p_attribute_specifier);
        p_attribute_specifier = NULL;
    }
    
    return p_attribute_specifier;
}

void attribute_delete(struct attribute* _Owner _Opt p)
{
    if (p)
    {
        attribute_argument_clause_delete(p->attribute_argument_clause);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 11706
    }
}

void attribute_list_add(struct attribute_list* list, struct attribute* _Owner p_item)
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

void attribute_list_destroy(_Dtor struct attribute_list* p)
{
    struct attribute* _Owner item = p->head;
    while (item)
    {
        struct attribute* _Owner next = item->next;
        item->next = NULL;
        attribute_delete(item);
        item = next;
    }
}

void attribute_list_delete(struct attribute_list* _Owner _Opt p)
{
    if (p)
    {
        attribute_list_destroy(p);
        free(p);
    }
}

struct attribute_list* _Owner attribute_list(struct parser_ctx* ctx)
{
    struct attribute_list* _Owner p_attribute_list = NULL;
    try
    {
        p_attribute_list = calloc(1, sizeof(struct attribute_list));
        if (p_attribute_list == NULL)
            throw;

        // attribute_list ',' attribute_opt
        while (ctx->current != NULL && (first_of_attribute(ctx) ||
            ctx->current->type == ','))
        {
            if (first_of_attribute(ctx))
            {
                struct attribute* _Owner p_attribute = attribute(ctx);
                if (p_attribute == NULL) throw;

                p_attribute_list->attributes_flags |= p_attribute->attributes_flags;
                attribute_list_add(p_attribute_list, p_attribute);
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == ',')
            {
                parser_match(ctx);
            }
        }
    }
    catch
    {
        attribute_list_delete(p_attribute_list);
        p_attribute_list = NULL;
    }

    return p_attribute_list;
}

bool first_of_attribute(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (ctx->current->type == TK_IDENTIFIER)
        return true;

    if (is_keyword(ctx->current->lexeme, &ctx->options.platform) != 0)
        return true;

    return false;
}

enum attribute_flags attribute_token(struct parser_ctx* ctx, struct attribute* p_attribute)
{
    enum attribute_flags attribute_flags = STD_ATTRIBUTE_NONE;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        struct token* attr_token = ctx->current;

        p_attribute->attribute_token = attr_token;

        bool is_standard_attribute = false;
        if (strcmp(attr_token->lexeme, "deprecated") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_DEPRECATED;
        }
        else if (strcmp(attr_token->lexeme, "fallthrough") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_FALLTHROUGH;
        }
        else if (strcmp(attr_token->lexeme, "maybe_unused") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_MAYBE_UNUSED;
        }
        else if (strcmp(attr_token->lexeme, "noreturn") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_NORETURN;
        }
        else if (strcmp(attr_token->lexeme, "reproducible") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_REPRODUCIBLE;
        }
        else if (strcmp(attr_token->lexeme, "unsequenced") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_UNSEQUENCED;
        }
        else if (strcmp(attr_token->lexeme, "nodiscard") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = STD_ATTRIBUTE_NODISCARD;
        }
        else if (strcmp(attr_token->lexeme, "dtor") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = CAKE_ATTRIBUTE_DTOR;
        }
        else if (strcmp(attr_token->lexeme, "ctor") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = CAKE_ATTRIBUTE_CTOR;
        }
        else if (strcmp(attr_token->lexeme, "uninitialized") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = CAKE_ATTRIBUTE_UNINIT;
        }
        else if (strcmp(attr_token->lexeme, "clear") == 0)
        {
            is_standard_attribute = true;
            attribute_flags = CAKE_ATTRIBUTE_CLEAR;
        }

        const bool is_cake_attr = strcmp(attr_token->lexeme, "cake") == 0;

        if (token_is_identifier_or_keyword(ctx->current->type))
        {
            parser_match(ctx);
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, attr_token, NULL, "expected identifier");
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '::')
        {
            p_attribute->attribute_prefix = p_attribute->attribute_token;

            parser_match(ctx);
            if (is_cake_attr)
            {
                if (strcmp(ctx->current->lexeme, "leak") == 0)
                {
                    attribute_flags = CAKE_ATTRIBUTE_LEAK;
                }
                else
                {
                    diagnostic(W_ATTRIBUTES, ctx, attr_token, NULL, "'%s' is not a cake attribute", ctx->current->lexeme);
                }
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (token_is_identifier_or_keyword(ctx->current->type))
            {
                p_attribute->attribute_token = ctx->current;
                parser_match(ctx);
            }
            else
            {
                diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, attr_token, NULL, "expected identifier");
            }
        }
        else
        {
            /*
            * Each implementation should choose a distinctive name for the attribute prefix in an attribute
            * prefixed token. Implementations should not define attributes without an attribute prefix unless it is
            * a standard attribute as specified in this document.
            */
            if (!is_standard_attribute)
            {
                diagnostic(W_ATTRIBUTES, ctx, attr_token, NULL, "'%s' is not a standard attribute", attr_token->lexeme);
            }
        }
    }
    catch
    {

    }

    return attribute_flags;
}

struct attribute* _Owner attribute(struct parser_ctx* ctx)
{
    struct attribute* _Owner p_attribute = NULL;
    try
    {
        p_attribute = calloc(1, sizeof(struct attribute));
        if (p_attribute == NULL)
            throw;

        enum attribute_flags attribute_flags = attribute_token(ctx, p_attribute);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_attribute->attributes_flags |= attribute_flags;
        
        if (ctx->current->type == '(') // first
        {
            struct attribute_argument_clause* _Owner p_attribute_argument_clause =
                attribute_argument_clause(ctx);
                
            if (p_attribute_argument_clause == NULL)
                throw;

            attribute_argument_clause_delete(p_attribute->attribute_argument_clause);
            p_attribute->attribute_argument_clause = p_attribute_argument_clause;
        }
    }
    catch
    {
        attribute_delete(p_attribute);
        p_attribute = NULL;
    }
    
    return p_attribute;
}

void attribute_argument_clause_delete(struct attribute_argument_clause* _Owner _Opt p)
{
    if (p)
    {
        balanced_token_sequence_delete(p->p_balanced_token_sequence);
        free(p);
    }
}

struct attribute_argument_clause* _Owner attribute_argument_clause(struct parser_ctx* ctx)
{
    struct attribute_argument_clause* _Owner p_attribute_argument_clause = calloc(1, sizeof(struct attribute_argument_clause));
    try
    {
        if (p_attribute_argument_clause == NULL)
            throw;

        // '(' balanced_token_sequence_opt ')'
        if (parser_match_tk(ctx, '(') != 0)
            throw;
        p_attribute_argument_clause->p_balanced_token_sequence = balanced_token_sequence_opt(ctx);
        if (parser_match_tk(ctx, ')') != 0)
            throw;
    }
    catch
    {
        attribute_argument_clause_delete(p_attribute_argument_clause);
        p_attribute_argument_clause = NULL;
    }
    
    return p_attribute_argument_clause;
}

void balanced_token_sequence_delete(struct balanced_token_sequence* _Owner _Opt p)
{
    if (p)
    {
        struct balanced_token* _Owner item = p->head;
        while (item)
        {
            struct balanced_token* _Owner next = item->next;
            free(item);
            item = next;
        }
        free(p);
    }
}

struct balanced_token_sequence* _Owner balanced_token_sequence_opt(struct parser_ctx* ctx)
{
    struct balanced_token_sequence* _Owner p_balanced_token_sequence = calloc(1, sizeof(struct balanced_token_sequence));
    try
    {
        if (p_balanced_token_sequence == NULL)
            throw;

        // balanced_token
        // balanced_token_sequence balanced_token
        int count1 = 0;
        int count2 = 0;
        int count3 = 0;
        for (; ctx->current;)
        {
            if (ctx->current->type == '(')
                count1++;
            else if (ctx->current->type == '[')
                count2++;
            else if (ctx->current->type == '{')
                count3++;
            else if (ctx->current->type == ')')
            {
                if (count1 == 0)
                {
                    // parser_match(ctx);
                    break;
                }
                count1--;
            }
            else if (ctx->current->type == ']')
                count2--;
            else if (ctx->current->type == '}')
                count3--;

            if (ctx->current->type != TK_COMMA)
            {
                struct balanced_token* _Owner new_token = calloc(1, sizeof(struct balanced_token));
                if (new_token == NULL) throw;

                new_token->token = ctx->current;
                if (p_balanced_token_sequence->tail == NULL)
                {
                    assert(p_balanced_token_sequence->head == NULL); // if tail is null head also is
                    p_balanced_token_sequence->head = new_token; //lint 26 assert line 12074
                }
                else
                {
                    p_balanced_token_sequence->tail->next = new_token;
                }
                p_balanced_token_sequence->tail = new_token;
            }

            parser_match(ctx);
        }
        
        if (count2 != 0)
        {
            diagnostic(C_ERROR_ATTR_UNBALANCED, ctx, ctx->current, NULL, "expected ']' before ')'");
        }
        
        if (count3 != 0)
        {
            diagnostic(C_ERROR_ATTR_UNBALANCED, ctx, ctx->current, NULL, "expected '}' before ')'");
        }
    }
    catch
    {
        balanced_token_sequence_delete(p_balanced_token_sequence);
        p_balanced_token_sequence = NULL;
    }
    
    return p_balanced_token_sequence;
}

void statement_delete(struct statement* _Owner _Opt p)
{
    if (p)
    {
        labeled_statement_delete(p->labeled_statement);
        unlabeled_statement_delete(p->unlabeled_statement);
        free(p);
    }
}

struct statement* _Owner statement(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{
    struct statement* _Owner p_statement = calloc(1, sizeof(struct statement));
    try
    {
        if (p_statement == NULL)
            throw;

        if (first_of_labeled_statement(ctx))
        {
            p_statement->labeled_statement = labeled_statement(ctx, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL;
            if (p_statement->labeled_statement == NULL)
                throw;
        }
        else
        {
            p_statement->unlabeled_statement = unlabeled_statement(ctx, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL;
            if (p_statement->unlabeled_statement == NULL)
                throw;
        }
    }
    catch
    {
        statement_delete(p_statement);
        p_statement = NULL;
    }
    
    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
    return p_statement;
}

struct primary_block* _Owner primary_block(struct parser_ctx* ctx)
{
    assert(ctx->current != NULL);
    struct primary_block* _Owner p_primary_block = calloc(1, sizeof(struct primary_block));
    
    try
    {
        if (p_primary_block == NULL)
            throw;

        if (first_of_compound_statement(ctx))
        {
            p_primary_block->compound_statement = compound_statement(ctx, false);
            if (p_primary_block->compound_statement == NULL)
                throw;
        }
        else if (first_of_selection_statement(ctx))
        {
            p_primary_block->selection_statement = selection_statement(ctx);
            if (p_primary_block->selection_statement == NULL)
                throw;
        }
        else if (first_of_iteration_statement(ctx))
        {
            p_primary_block->iteration_statement = iteration_statement(ctx);
            if (p_primary_block->iteration_statement == NULL)
                throw;
        }
        else if (ctx->current->type == TK_KEYWORD_CAKE_TRY ||
            ctx->current->type == TK_KEYWORD_MSVC__TRY) //lint 33 33 assert line 12147
        {
            p_primary_block->try_statement = try_statement(ctx);
            if (p_primary_block->try_statement == NULL)
                throw;
        }
        else if (ctx->current->type == TK_KEYWORD__ASM) //lint 33 assert line 12147
        {
            p_primary_block->asm_statement = asm_statement(ctx);
            if (p_primary_block->asm_statement == NULL)
                throw;
        }
        else
        {
            diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->current, NULL, "unexpected '%s'; expected a statement", get_diagnostic_token_text(ctx->current));
        }
    }
    catch
    {
        primary_block_delete(p_primary_block);
        p_primary_block = NULL;
    }
    
    return p_primary_block;
}

struct secondary_block* _Owner secondary_block(struct parser_ctx* ctx)
{
    struct secondary_block* _Owner p_secondary_block = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        check_open_brace_style(ctx, ctx->current);

        p_secondary_block = calloc(1, sizeof(struct secondary_block));
        if (p_secondary_block == NULL)
            throw;

        p_secondary_block->first_token = ctx->current;

        const bool needs_own_indent =
            ctx->current->type != '{' && ctx->current->type != TK_KEYWORD_IF;

        if (needs_own_indent)
        {
            ctx->format_indent_level++;
            check_indentation_style(ctx, ctx->current);
        }

        struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence =
            attribute_specifier_sequence_opt(ctx);

        struct statement* _Owner p_statement = statement(ctx, p_attribute_specifier_sequence);
        p_attribute_specifier_sequence = NULL; // MOVED

        if (needs_own_indent)
        {
            ctx->format_indent_level--;
            format_refix_preceding_comments(ctx, ctx->current);
        }

        if (p_statement == NULL)
            throw;

        p_secondary_block->statement = p_statement;


        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_secondary_block->last_token = previous_parser_token(ctx->current);

        check_close_brace_style(ctx, p_secondary_block->last_token);
    }
    catch
    {
        secondary_block_delete(p_secondary_block);
        p_secondary_block = NULL;
    }
    
    return p_secondary_block;
}

bool unlabeled_statement_ends_with_jump(const struct unlabeled_statement* p_unlabeled_statement)
{
    const struct expression* p_expression = NULL;

    if (p_unlabeled_statement->expression_statement)
    {
        p_expression = p_unlabeled_statement->expression_statement->expression_opt;
    }
    else if (p_unlabeled_statement->jump_statement)
    {
        return true;
    }
    else if (p_unlabeled_statement->primary_block &&
        p_unlabeled_statement->primary_block->selection_statement &&
        p_unlabeled_statement->primary_block->selection_statement->first_token->type == TK_KEYWORD_IF)
    {
        /*
            if/else: jumps when both arms jump
              if (a) return 1;
              else break;
        */
        const struct selection_statement* p_if = p_unlabeled_statement->primary_block->selection_statement;
        return p_if->else_secondary_block_opt != NULL &&
            secondary_block_ends_with_jump(p_if->secondary_block) &&
            secondary_block_ends_with_jump(p_if->else_secondary_block_opt);
    }
    else if (p_unlabeled_statement->primary_block &&
        p_unlabeled_statement->primary_block->compound_statement &&
        p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail &&
        p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail->unlabeled_statement &&
        p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail->unlabeled_statement->expression_statement)
    {
        p_expression =
            p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail->unlabeled_statement->expression_statement->expression_opt;
    }

    if (p_expression)
    {
        return p_expression->object.type.attributes_flags & STD_ATTRIBUTE_NORETURN;
    }

    if (p_unlabeled_statement->primary_block &&
        p_unlabeled_statement->primary_block->compound_statement &&
        p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail &&
        p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail->unlabeled_statement)
    {
        return unlabeled_statement_ends_with_jump(p_unlabeled_statement->primary_block->compound_statement->block_item_list.tail->unlabeled_statement);
    }

    return false;
}

bool secondary_block_ends_with_jump(const struct secondary_block* _Opt p_secondary_block)
{
    if (p_secondary_block &&
        p_secondary_block->statement->unlabeled_statement)
    {
        return unlabeled_statement_ends_with_jump(p_secondary_block->statement->unlabeled_statement);
    }
    return false;
}

void secondary_block_delete(struct secondary_block* _Owner _Opt p)
{
    if (p)
    {
        statement_delete(p->statement);
        free(p);
    }
}

void primary_block_delete(struct primary_block* _Owner _Opt p)
{
    if (p)
    {
        compound_statement_delete(p->compound_statement);
        iteration_statement_delete(p->iteration_statement);
        selection_statement_delete(p->selection_statement);
        try_statement_delete(p->try_statement);
        asm_statement_delete(p->asm_statement);
        free(p);
    }
}

static bool first_of_primary_block(const struct parser_ctx* ctx)
{
    if (ctx->current == NULL)
        return false;

    if (first_of_compound_statement(ctx) ||
        first_of_selection_statement(ctx) ||
        first_of_iteration_statement(ctx) ||
        ctx->current->type == TK_KEYWORD_CAKE_TRY /* extension */ ||
        ctx->current->type == TK_KEYWORD_MSVC__TRY ||
        ctx->current->type == TK_KEYWORD__ASM
        )
    {
        return true;
    }
    return false;
}

void unlabeled_statement_delete(struct unlabeled_statement* _Owner _Opt p)
{
    if (p)
    {
        expression_statement_delete(p->expression_statement);
        jump_statement_delete(p->jump_statement);
        primary_block_delete(p->primary_block);
        defer_statement_delete(p->defer_statement);
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        free(p);
    }
}

struct unlabeled_statement* _Owner unlabeled_statement(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{
    /*
      unlabeled-statement:
        expression-statement
        attribute-specifier-sequence opt primary-block
        attribute-specifier-sequence opt jump-statement
        attribute-specifier-sequence opt defer-statement
    */
    struct unlabeled_statement* _Owner p_unlabeled_statement = calloc(1, sizeof(struct unlabeled_statement));
    try
    {
        if (p_unlabeled_statement == NULL)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (first_of_primary_block(ctx))
        {
            /* TODO: push onto a stack in ctx */
            p_unlabeled_statement->p_attribute_specifier_sequence = p_attribute_specifier_sequence;
            p_attribute_specifier_sequence = NULL;

            p_unlabeled_statement->primary_block = primary_block(ctx);

            if (p_unlabeled_statement->primary_block == NULL)
                throw;

        }
        else if (first_of_jump_statement(ctx))
        {
            p_unlabeled_statement->p_attribute_specifier_sequence = p_attribute_specifier_sequence;
            p_attribute_specifier_sequence = NULL; /* MOVED */

            p_unlabeled_statement->jump_statement = jump_statement(ctx);

            if (p_unlabeled_statement->jump_statement == NULL)
                throw;
        }
        else if (ctx->current->type == TK_KEYWORD_DEFER)
        {
            p_unlabeled_statement->defer_statement = defer_statement(ctx);
            if (p_unlabeled_statement->defer_statement == NULL)
                throw;
        }
        else
        {
            p_unlabeled_statement->expression_statement = expression_statement(ctx, false, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL;

            if (p_unlabeled_statement->expression_statement == NULL)
                throw;

            if (p_unlabeled_statement->expression_statement->expression_opt)
            {
                if (!type_is_void(&p_unlabeled_statement->expression_statement->expression_opt->object.type) &&
                    type_is_nodiscard(&p_unlabeled_statement->expression_statement->expression_opt->object.type) &&
                    p_unlabeled_statement->expression_statement->expression_opt->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN)
                {

                    if (p_unlabeled_statement->expression_statement->expression_opt->first_token->level == 0)
                    {
                        diagnostic(W_ATTRIBUTES, ctx,
                            p_unlabeled_statement->expression_statement->expression_opt->first_token, NULL,
                            "ignoring return value of function declared with 'nodiscard' attribute");
                    }
                }
                if (type_is_owner(&p_unlabeled_statement->expression_statement->expression_opt->object.type) &&
                    p_unlabeled_statement->expression_statement->expression_opt->object.type.storage_class_specifier_flags & STORAGE_SPECIFIER_FUNCTION_RETURN)
                {

                    if (p_unlabeled_statement->expression_statement->expression_opt->first_token->level == 0)
                    {
                        diagnostic(W_ATTRIBUTES, ctx,
                            p_unlabeled_statement->expression_statement->expression_opt->first_token, NULL,
                            "ignoring the result of _Owner type");
                    }
                }
            }
            if (p_unlabeled_statement->expression_statement->expression_opt &&
                p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_POSTFIX_FUNCTION_CALL)
            {
            }
            else
            {
                /*
                   The objective here is to detect expression with not effect
                   a == b; etc
                */
                if (p_unlabeled_statement != NULL &&
                    p_unlabeled_statement->jump_statement == NULL &&
                    p_unlabeled_statement->expression_statement != NULL &&
                    p_unlabeled_statement->expression_statement->expression_opt)
                {
                    if (p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_PRIMARY_DECLARATOR ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_PRIMARY_NUMBER ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_RELATIONAL_BIGGER_THAN ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_RELATIONAL_LESS_THAN ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_RELATIONAL_BIGGER_OR_EQUAL_THAN ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_RELATIONAL_LESS_OR_EQUAL_THAN ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_EQUALITY_EQUAL ||
                        p_unlabeled_statement->expression_statement->expression_opt->expression_type == EXPR_EQUALITY_NOT_EQUAL)
                    {
                        if (ctx->current && ctx->current->level == 0)
                        {
                            diagnostic(W_EXPRESSION_RESULT_NOT_USED,
                                ctx,
                                p_unlabeled_statement->expression_statement->expression_opt->first_token,
                                NULL,
                                "expression result not used");

                        }
                    }
                }
            }

            if (p_unlabeled_statement->expression_statement->p_lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_unlabeled_statement->expression_statement->p_lint_token);
            }
        }
    }
    catch
    {
        unlabeled_statement_delete(p_unlabeled_statement);
        p_unlabeled_statement = NULL;
    }
    
    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
    return p_unlabeled_statement;
}

void label_delete(struct label* _Owner _Opt p)
{
    if (p)
    {
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        expression_delete(p->constant_expression);
        expression_delete(p->constant_expression_end);
        free(p);
    }
}

struct label* _Owner label(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{
    if (ctx->current == NULL)
    {
        attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
        return NULL;
    }

    struct label* _Owner p_label = calloc(1, sizeof(struct label));
    try
    {
        if (p_label == NULL)
            throw;

        p_label->p_attribute_specifier_sequence = p_attribute_specifier_sequence; // MOVED
        p_attribute_specifier_sequence = NULL;

        p_label->label_id = ctx->label_id++;

        p_label->p_first_token = ctx->current;

        if (ctx->current->type == TK_IDENTIFIER)
        {
            struct label_list_item* p_label_list_item =
                label_list_find(&ctx->label_list, ctx->current->lexeme);

            if (p_label_list_item == NULL)
            {
                struct label_list_item* _Owner p_label_list_item_new = calloc(1, sizeof * p_label_list_item_new);
                if (p_label_list_item_new)
                {
                    p_label_list_item_new->p_defined = ctx->current;
                    label_list_push(&ctx->label_list, p_label_list_item_new);
                }
            }
            else
            {
                if (p_label_list_item->p_defined)
                {
                    // already defined
                    diagnostic(C_ERROR_DUPLICATED_LABEL, ctx, ctx->current, NULL, "duplicate label '%s'", ctx->current->lexeme);
                    diagnostic(W_LOCATION, ctx, p_label_list_item->p_defined, NULL, "previous definition of '%s'", ctx->current->lexeme);
                }
                else
                {
                    p_label_list_item->p_defined = ctx->current;
                }
            }

            if (find_definition_is_cursor(ctx, ctx->current) ||
                (ctx->p_find_definition_label_use &&
                    strcmp(ctx->p_find_definition_label_use->lexeme, ctx->current->lexeme) == 0))
            {
                find_definition_set(ctx, ctx->current);
                throw; /* found: leave the parser like an error */
            }

            p_label->p_identifier_opt = ctx->current;
            parser_match(ctx);
            if (parser_match_tk(ctx, ':') != 0)
                throw;

        }
        else if (ctx->current->type == TK_KEYWORD_CASE)
        {

            if (ctx->p_current_switch_statement == NULL ||
                ctx->p_current_switch_statement->condition == NULL)
            {
                // unexpected because we are in case
                diagnostic(C_ERROR_CASE_NOT_IN_SWITCH,
                    ctx,
                    ctx->current,
                    NULL,
                    "case label not within a switch statement");

                /*
                * not fatal: consume the label and keep parsing, otherwise inside
                * a function literal the enclosing expression reports a second error
                * void f(int n) { switch (n) { case 1: (static void (void)){ case 2: ; }; } }
                */
                parser_match(ctx);
                p_label->constant_expression = constant_expression(ctx, true, false);
                if (p_label->constant_expression == NULL)
                    throw;
                if (ctx->current && ctx->current->type == '...')
                {
                    parser_match(ctx);
                    p_label->constant_expression_end = constant_expression(ctx, true, false);
                    if (p_label->constant_expression_end == NULL)
                        throw;
                }
                if (parser_match_tk(ctx, ':') != 0)
                    throw;
                return p_label;
            }

            parser_match(ctx);
            p_label->constant_expression = constant_expression(ctx, true, false);
            if (p_label->constant_expression == NULL)
                throw;

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == '...')
            {
                parser_match(ctx);
                p_label->constant_expression_end = constant_expression(ctx, true, false);
                if (p_label->constant_expression_end == NULL)
                    throw;
                /*
                * n3550.pdf
                * If the arithmetic value of the first constant expression is
                * greater than the one of the second, the range
                * described by the constant range expression is empty.
                */

                struct label* p_existing_label = case_label_list_find_range(ctx,
                    &ctx->p_current_switch_statement->label_list,
                    &p_label->constant_expression->object,
                    &p_label->constant_expression_end->object);

                if (p_existing_label)
                { // we have a case with a single value that is inside this begin...end
                    char str1[50] = { 0 };
                    object_to_str(&p_label->constant_expression->object, 50, str1);

                    char str2[50] = { 0 };
                    object_to_str(&p_label->constant_expression_end->object, 50, str2);

                    // current range x existing range
                    // current range x existing single value

                    diagnostic(C_ERROR_DUPLICATED_CASE,
                        ctx,
                        p_label->constant_expression->first_token, NULL,
                        "case range '%s' ... '%s' overlaps a previous case", str1, str2);

                    assert(p_label->constant_expression != NULL); // because case have values
                    /*
                        case_label_list_find_range only matches labels whose own
                        constant_expression is non-null (see the p->constant_expression
                        && guard there), so a match guarantees this.
                    */
                    assert(p_existing_label->constant_expression != NULL);
                    diagnostic(W_LOCATION,
                        ctx,
                        p_existing_label->constant_expression->first_token, NULL, "previous case"); //lint 33 assert line 12668
                }
            }
            else
            {
                struct label* p_existing_label =
                    case_label_list_find(ctx, &ctx->p_current_switch_statement->label_list, &p_label->constant_expression->object);

                if (p_existing_label)
                {

                    // current single value x existing single value
                    // current single value x existing range
                    char str[80] = { 0 };
                    object_to_str(&p_label->constant_expression->object, 50, str);

                    diagnostic(C_ERROR_DUPLICATED_CASE,
                        ctx,
                        p_label->constant_expression->first_token, NULL,
                        "duplicate case '%s'", str);

                    assert(p_label->constant_expression != NULL); // because case have values
                    /*
                        case_label_list_find only matches labels whose own
                        constant_expression is non-null (see the p->constant_expression
                        && guard there), so a match guarantees this.
                    */
                    assert(p_existing_label->constant_expression != NULL);
                    diagnostic(W_LOCATION,
                        ctx,
                        p_existing_label->constant_expression->first_token, NULL, "previous declaration"); //lint 33 assert line 12698
                }
            }

            if (parser_match_tk(ctx, ':') != 0)
                throw;

            case_label_list_push(&ctx->p_current_switch_statement->label_list, p_label);

            if (ctx->p_current_switch_statement &&
                ctx->p_current_switch_statement->condition &&
                ctx->p_current_switch_statement->condition->expression)
            {
                if (type_is_enum(&ctx->p_current_switch_statement->condition->expression->object.type))
                {
                    if (type_is_enum(&p_label->constant_expression->object.type))
                    {
                        if (p_label->constant_expression)
                        {
                            check_diferent_enuns(ctx,
                                p_label->constant_expression->first_token,
                                p_label->constant_expression,
                                ctx->p_current_switch_statement->condition->expression,
                                "mismatch in enumeration types");
                        }
                    }
                    else
                    {
                        // enum and something else...
                    }
                }


                const struct enum_specifier* p_enum_specifier = NULL;

                if (ctx->p_current_switch_statement->condition &&
                    ctx->p_current_switch_statement->condition->expression &&
                    ctx->p_current_switch_statement->condition->expression->object.type.enum_specifier)
                {
                    p_enum_specifier = get_enum_specifier_definition(ctx->p_current_switch_statement->condition->expression->object.type.enum_specifier);
                }

                if (p_enum_specifier)
                {
                    const struct enumerator* p_enumerator = find_enumerator_by_value(ctx, p_enum_specifier, &p_label->constant_expression->object);
                    if (p_enumerator == NULL)
                    {
                        char str[50] = { 0 };
                        object_to_str(&p_label->constant_expression->object, 50, str);

                        diagnostic(W_ENUN_CONVERSION,
                            ctx,
                            p_label->constant_expression->first_token, NULL,
                            "case value '%s' not in enumerated type 'enum %s'",
                            str,
                            p_enum_specifier->tag_name);
                    }
                    else
                    {

                    }
                }
                else if (p_label->constant_expression && object_has_constant_value(&p_label->constant_expression->object))
                {
                    long long range_min = 0;
                    unsigned long long range_max = 0;

                    type_get_integer_range(&ctx->p_current_switch_statement->condition->expression->object.type,
                        &ctx->options.platform,
                        &range_min,
                        &range_max);

                    const struct object* p_case_object = &p_label->constant_expression->object;

                    const bool is_negative =
                        object_type_is_signed_integer(p_case_object->value_type) &&
                        object_to_signed_long_long(p_case_object) < 0;

                    const bool out_of_range =
                        is_negative ?
                        (object_to_signed_long_long(p_case_object) < range_min) :
                        (object_to_unsigned_long_long(p_case_object) > range_max);

                    if (out_of_range)
                    {
                        char str[200] = { 0 };
                        object_to_str(p_case_object, sizeof str, str);

                        diagnostic(W_INTEGER_OVERFLOW,
                            ctx,
                            p_label->constant_expression->first_token, NULL,
                            "case constant '%s' too big for the type of the switch expression",
                            str);
                    }
                }
            }

        }
        else if (ctx->current->type == TK_KEYWORD_DEFAULT)
        {
            if (ctx->p_current_switch_statement == NULL ||
                ctx->p_current_switch_statement->condition == NULL)
            {
                // unexpected because we are in case
                diagnostic(C_ERROR_CASE_NOT_IN_SWITCH,
                    ctx,
                    ctx->current,
                    NULL,
                    "default case not within a switch statement");

                /* not fatal, see case above */
                parser_match(ctx);
                if (parser_match_tk(ctx, ':') != 0)
                    throw;
                return p_label;
            }

            struct label* p_existing_default_label = case_label_list_find_default(&ctx->p_current_switch_statement->label_list);

            if (p_existing_default_label)
            {
                if (diagnostic(C_ERROR_MULTIPLE_DEFAULT_LABELS_IN_ONE_SWITCH,
                    ctx,
                    p_label->p_first_token,
                    NULL,
                    "multiple default labels in one switch"))
                {

                    diagnostic(W_LOCATION,
                        ctx,
                        p_existing_default_label->p_first_token,
                        NULL,
                        "previous default");
                }

                /*
                    diagnostics continue, don't throw: mirror the duplicate-case
                    handling above and still push the label below.
                */
            }

            parser_match(ctx);
            if (parser_match_tk(ctx, ':') != 0)
                throw;

            case_label_list_push(&ctx->p_current_switch_statement->label_list, p_label);
        }
        // attribute_specifier_sequence_opt identifier ':'
        // attribute_specifier_sequence_opt 'case' constant_expression ':'
        // attribute_specifier_sequence_opt 'default' ':'
    }
    catch
    {
        label_delete(p_label);
        p_label = NULL;
    }
    assert(p_attribute_specifier_sequence == NULL);
    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);
    return p_label;
}

const struct label* case_label_list_find_default_const(const struct case_label_list* list)
{
    const struct label* p = list->head;
    while (p)
    {
        if (p->p_first_token->type == TK_KEYWORD_DEFAULT)
            return p;
        p = p->next;
    }
    return NULL;
}

struct label* case_label_list_find_default(struct case_label_list* list)
{
    return (struct label*)case_label_list_find_default_const(list);
}

const struct label* case_label_list_find_range_const(const struct parser_ctx* ctx, const struct case_label_list* list, const struct object* begin, const struct object* end)
{
    const struct label* p = list->head;
    while (p)
    {
        if (p->constant_expression_end == NULL)
        {
            /*
                single value (or a default label, which has no
                constant_expression at all -- skip it)
            */
            if (p->constant_expression &&
                object_is_greater_than_or_equal(&ctx->options.platform, &p->constant_expression->object, begin) &&
                object_is_smaller_than_or_equal(&ctx->options.platform, &p->constant_expression->object, end))
            {
                return p;
            }
        }
        else
        {
            // range with range intersection
            if (p->constant_expression &&
                object_is_smaller_than_or_equal(&ctx->options.platform, &p->constant_expression->object, end) &&
                object_is_smaller_than_or_equal(&ctx->options.platform, begin, &p->constant_expression_end->object))
                return p;
        }
        p = p->next;
    }
    return NULL;
}

struct label* case_label_list_find_range(const struct parser_ctx* ctx, struct case_label_list* list, const struct object* begin, const struct object* end)
{
    return (struct label*)case_label_list_find_range_const(ctx, list, begin, end);
}

const struct label* case_label_list_find_const(const struct parser_ctx* ctx, const struct case_label_list* list, const struct object* object)
{
    const struct label* p = list->head;
    while (p)
    {
        if (p->constant_expression_end == NULL)
        {
            if (p->constant_expression &&
                object_is_equal(&ctx->options.platform, &p->constant_expression->object, object))
            {
                return p;
            }
        }
        else
        {
            if (p->constant_expression &&
                object_is_greater_than_or_equal(&ctx->options.platform, object, &p->constant_expression->object) &&
                object_is_smaller_than_or_equal(&ctx->options.platform, object, &p->constant_expression_end->object))
            {
                return p;
            }
        }
        p = p->next;
    }
    return NULL;
}

struct label* case_label_list_find(const struct parser_ctx* ctx, struct case_label_list* list, const struct object* object)
{
    return (struct label*)case_label_list_find_const(ctx, list, object);
}

void case_label_list_push(struct case_label_list* list, struct label* pnew)
{
    if (list->head == NULL)
    {
        list->head = pnew;
        list->tail = pnew;
    }
    else
    {
        assert(list->tail != NULL);
        list->tail->next = pnew; //lint 33 assert line 12956
        list->tail = pnew;
    }
}

void labeled_statement_delete(struct labeled_statement* _Owner _Opt p)
{
    if (p)
    {
        label_delete(p->label);
        statement_delete(p->statement);
        free(p);
    }
}

struct labeled_statement* _Owner labeled_statement(struct parser_ctx* ctx, struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{
    struct labeled_statement* _Owner p_labeled_statement = calloc(1, sizeof(struct labeled_statement));
    try
    {
        if (p_labeled_statement == NULL)
            throw;

        // label statement
        struct label* _Owner p_label = label(ctx, p_attribute_specifier_sequence);
        p_attribute_specifier_sequence = NULL;

        if (p_label == NULL)
            throw;

        p_labeled_statement->label = p_label;

        struct statement* _Owner p_statement = statement(ctx, p_attribute_specifier_sequence);
        p_attribute_specifier_sequence = NULL;

        if (p_statement == NULL)
            throw;

        p_labeled_statement->statement = p_statement;
    }
    catch
    {
        labeled_statement_delete(p_labeled_statement);
        p_labeled_statement = NULL;
    }

    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);

    return p_labeled_statement;
}

void compound_statement_delete(struct compound_statement* _Owner _Opt p)
{
    if (p)
    {
        defer_list_destroy(&p->defer_list);
        block_item_list_destroy(&p->block_item_list);
        free(p);
    }
}

bool compound_statement_is_last_item_return(const struct compound_statement* p_compound_statement)
{
    if (p_compound_statement &&
            p_compound_statement->block_item_list.tail &&
            p_compound_statement->block_item_list.tail->unlabeled_statement &&
            p_compound_statement->block_item_list.tail->unlabeled_statement->jump_statement &&
            p_compound_statement->block_item_list.tail->unlabeled_statement->jump_statement->first_token &&
            p_compound_statement->block_item_list.tail->unlabeled_statement->jump_statement->first_token->type == TK_KEYWORD_RETURN)
    {
        return true;
    }
    return false;
}

struct compound_statement* _Owner compound_statement(struct parser_ctx* ctx, bool is_function_body)
{

    struct scope block_scope = { .variables.capacity = 10 };

    // '{' block_item_list_opt '}'
    struct compound_statement* _Owner p_compound_statement = NULL;

    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_compound_statement = calloc(1, sizeof(struct compound_statement));

        if (p_compound_statement == NULL)
            throw;

        p_compound_statement->diagnostic_flags = ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index];

        scope_list_push(&ctx->scopes, &block_scope);

        if (is_function_body && block_scope.previous != NULL)
        {
            /* the parameters and the body's outer block are one scope (6.2.1): a local redeclaring a parameter is an error, only a nested block shadows it */
            block_scope.scope_level = block_scope.previous->scope_level;
        }

        p_compound_statement->first_token = ctx->current;

        /*
            Every compound statement's braces, not just the ones
            check_open/close_brace_style already covers (if/while/for/switch
            bodies, function bodies) - a bare block used as a statement body,
            like `case X: { ... }`, has no other check reaching it. Own-line
            placement only (K&R braces are a different, narrower rule that
            only applies to the control-flow/function-signature cases).
        */
        char open_indent[256] = { 0 };
        format_indent_string(ctx, ctx->format_indent_level, open_indent, sizeof open_indent);
        const bool fix_open_brace = format_active_for(ctx, p_compound_statement->first_token);

        /*
            Bumped BEFORE matching '{', not after: parser_match_tk() calls
            parser_skip_blanks() immediately, which is what fixes a comment's
            indentation (see there) - a comment sitting right after '{' needs
            the deeper level already active when that scan reaches it, or it
            gets fixed to this block's outer level instead of its own.
        */
        ctx->format_indent_level++;

        if (parser_match_tk(ctx, '{') != 0)
            throw;

        if (fix_open_brace)
            format_ensure_brace_own_line_indented(p_compound_statement->first_token, open_indent);

        if (ctx->current == NULL)
        {
            diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, ctx->p_input_list->tail, NULL, "unexpected end of file");
            throw;
        }

        if (ctx->current->type != '}')
        {
            bool berror = false;
            p_compound_statement->block_item_list = block_item_list(ctx, &berror);
            if (berror)
                throw;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_compound_statement->last_token = ctx->current;
        ctx->format_indent_level--;

        if (format_active_for(ctx, p_compound_statement->last_token))
        {
            char close_indent[256] = { 0 };
            format_indent_string(ctx, ctx->format_indent_level, close_indent, sizeof close_indent);
            format_ensure_brace_own_line_indented(p_compound_statement->last_token, close_indent);
        }

        if (parser_match_tk_lint(ctx, '}', &p_compound_statement->lint_token) != 0)
            throw;

        /* TODO: check who was not used */

        for (int i = 0; i < block_scope.variables.capacity; i++)
        {
            if (block_scope.variables.table == NULL)
                continue;
            struct map_entry* entry = block_scope.variables.table[i];
            while (entry)
            {

                if (entry->type != TAG_TYPE_DECLARATOR &&
                    entry->type != TAG_TYPE_INIT_DECLARATOR)
                {
                    entry = entry->next;
                    continue;
                }

                struct declarator* p_declarator = NULL;
                struct init_declarator* p_init_declarator = NULL;
                if (entry->type == TAG_TYPE_INIT_DECLARATOR)
                {
                    assert(entry->data.p_init_declarator != NULL);
                    p_init_declarator = entry->data.p_init_declarator;
                    p_declarator = p_init_declarator->p_declarator; //lint 33 (assert)
                }
                else
                {
                    p_declarator = entry->data.p_declarator;
                }

                if (p_declarator &&
                    p_declarator->num_evaluated_uses > 0 &&
                    p_declarator->declaration_specifiers &&
                    (p_declarator->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC) &&
                    type_is_function(&p_declarator->object.type) &&
                    declarator_get_function_definition_const(p_declarator) == NULL &&
                    p_declarator->name_opt)
                {
                    /*
                    * void f() { static void g(void); g(); }
                    * N3884: a local function that is used must be defined in the same scope
                    */
                    diagnostic(C_ERROR_LOCAL_FUNCTION_STORAGE,
                        ctx,
                        p_declarator->name_opt, NULL,
                        "local function '%s' used but not defined",
                        p_declarator->name_opt->lexeme);
                }

                if (p_declarator)
                {

                    if (!type_is_maybe_unused(&p_declarator->object.type) &&
                        p_declarator->num_uses == 0)
                    {
                        if (p_declarator->name_opt && p_declarator->name_opt->token_origin && p_declarator->name_opt->token_origin->level == 0)
                        {
                            diagnostic(W_UNUSED_VARIABLE,
                                       ctx,
                                       p_declarator->name_opt, NULL,
                                       "variable '%s' is not used",
                                       p_declarator->name_opt->lexeme);
                        }
                    }
                    else if (declarator_is_set_but_not_used(p_declarator))
                    {
                        if (p_declarator->name_opt && p_declarator->name_opt->token_origin && p_declarator->name_opt->token_origin->level == 0)
                        {
                            diagnostic(W_SET_BUT_NOT_USED,
                                       ctx,
                                       p_declarator->name_opt, NULL,
                                       "variable '%s' is set but not used",
                                       p_declarator->name_opt->lexeme);
                        }
                    }
                }

                entry = entry->next;
            }
        }
    }
    catch
    {
        compound_statement_delete(p_compound_statement);
        p_compound_statement = NULL;
    }

    scope_list_pop(&ctx->scopes);

    scope_destroy(&block_scope);

    if (p_compound_statement && p_compound_statement->lint_token && !is_function_body)
    {
        /*
        * A FUNCTION BODY's trailing `//lint N` is deliberately left alone
        * here. The parameter checks (check_unused_parameters and
        * check_const_candidate_parameters) run in declaration_core AFTER this
        * function returns, so consuming the token now looked for diagnostics
        * that had not been queued yet: the suppression failed, reported
        * "diagnostic 'N' not recognized", and then declaration_core consumed
        * the same token a second time and succeeded. `//lint 6` had produced
        * that spurious warning 59 for as long as the check existed.
        */
        check_compiler_dianostic_suppression(ctx, p_compound_statement->lint_token);
    }
    return p_compound_statement;
}

void block_item_list_add(struct block_item_list* list, struct block_item* _Owner p_item)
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

void block_item_list_destroy(_Dtor struct block_item_list* list)
{
    struct block_item* _Owner item = list->head;
    while (item)
    {
        struct block_item* _Owner next = item->next;
        item->next = NULL;
        block_item_delete(item);
        item = next;
    }
}

struct block_item_list block_item_list(struct parser_ctx* ctx, bool* error)
{
    /*
    * block_item_list:
    * block_item
    * block_item_list block_item
    */
    *error = false;
    struct block_item_list block_item_list = { 0 };
    struct block_item* _Owner p_block_item = NULL;

    /*
        -format, cake style only: an unbraced case/default body (`case 1:
        stmt; break;`, no `{ }`) is indented one level deeper than its own
        label, for every block-item up to whatever ends it - the next
        case/default label at this same switch level, or the switch's own
        closing '}' (the while condition below already stops the loop there,
        so nothing needs to run the dedent for that side). A braced body
        (`case 1: { ... } break;`) needs none of this: compound_statement()
        places and levels its own braces, and break; sits right back at the
        label's level once it closes.
    */
    bool case_indent_pending = false;
    try
    {
        for (;;)
        {
            if (case_indent_pending && ctx->current &&
                (ctx->current->type == TK_KEYWORD_CASE ||
                    ctx->current->type == TK_KEYWORD_DEFAULT ||
                    ctx->current->type == TK_KEYWORD_BREAK))
            {
                /*
                    break; is also a boundary, not just the next label: a
                    block-item that starts with the bare keyword 'break' here
                    can only be this switch's own break (a loop's break is
                    nested inside the loop's own body/block_item_list, never
                    a direct block-item of the switch's), so it always ends
                    the case's indent - dedent BEFORE parsing it so its own
                    line prints back at the label's level, same as case/default.
                */
                ctx->format_indent_level--;
                case_indent_pending = false;
            }

            p_block_item = block_item(ctx);
            if (p_block_item == NULL)
                throw;

            if (p_block_item->label &&
                p_block_item->label->p_first_token &&
                (p_block_item->label->p_first_token->type == TK_KEYWORD_CASE ||
                    p_block_item->label->p_first_token->type == TK_KEYWORD_DEFAULT) &&
                format_active_for(ctx, p_block_item->label->p_first_token) &&
                ctx->current && ctx->current->type != '{' &&
                ctx->current->type != TK_KEYWORD_CASE && ctx->current->type != TK_KEYWORD_DEFAULT)
            {
                ctx->format_indent_level++;
                case_indent_pending = true;

                /*
                    Any comment sitting between the label's ':' and this
                    first block-item of its (unbraced) body was already
                    skipped - and indented - before this increment ran, so
                    it printed one level too shallow, at the label's own
                    indent. Re-fix it now that the right level is known.
                */
                format_refix_preceding_comments(ctx, ctx->current);
            }

            block_item_list_add(&block_item_list, p_block_item);

            p_block_item = NULL; /* MOVED */

            if (ctx->current == NULL || ctx->current->type == '}') // follow
                break;
        }

        if (case_indent_pending)
            ctx->format_indent_level--; /* ran out of block-items before the next label showed up - unwind at the switch's own '}' */
    }
    catch
    {
        *error = true;
    }

    return block_item_list;
}

void block_item_delete(struct block_item* _Owner _Opt p)
{
    if (p)
    {
        declaration_delete(p->declaration);
        label_delete(p->label);
        unlabeled_statement_delete(p->unlabeled_statement);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 13356
    }
}

struct block_item* _Owner block_item(struct parser_ctx* ctx)
{
    /*
    * block-item:
    * declaration
    * unlabeled-statement
    * label
    */

    struct block_item* _Owner p_block_item = NULL;
    struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_block_item = calloc(1, sizeof(struct block_item));
        if (p_block_item == NULL)
            throw;

        /*
        * Attributes can be first of declaration, labels etc..
        * so it is better to parse it in advance.
        */
        p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_block_item->first_token = ctx->current;

        check_indentation_style(ctx, ctx->current);

        if (first_of_label(ctx))
        {
            /*
            * check label first, because a typedef-name can be used as a label
            * "typedef int foo; foo:;"
            */
            p_block_item->label = label(ctx, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL; // MOVED

            if (p_block_item->label == NULL)
            {
                throw;
            }
        }
        else if (first_of_declaration_specifier(ctx) ||
            first_of_pragma_declaration(ctx) ||
            first_of_static_assertion_declaration(ctx))
        {
            p_block_item->declaration = declaration(ctx, p_attribute_specifier_sequence, STORAGE_SPECIFIER_BLOCK_SCOPE, false);
            p_attribute_specifier_sequence = NULL; /* MOVED */

            if (p_block_item->declaration == NULL)
                throw;

            struct init_declarator* p = p_block_item->declaration->init_declarator_list.head;
            while (p)
            {
                if (p->p_declarator->name_opt)
                {
                    naming_convention_local_var(ctx, p->p_declarator->name_opt);
                }

                p = p->next;
            }
        }
        else
        {
            /* identifier can be confused with an expression here */
            p_block_item->unlabeled_statement = unlabeled_statement(ctx, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL;
            if (p_block_item->unlabeled_statement == NULL)
            {
                throw;
            }
        }
        /*
        * declaration-specifiers init-declarator-list_opt;
        * attribute-specifier-sequence declaration-specifiers init-declarator-list;
        * static_assert-declaration attribute_declaration
        */
        /*
        * unlabeled-statement:
        * expression-statement
        * attribute-specifier-sequenceopt compound-statement
        * attribute-specifier-sequenceopt selection-statement
        * attribute-specifier-sequenceopt iteration-statement
        * attribute-specifier-sequenceopt jump-statement
        *
        * label:
        * attribute-specifier-sequenceopt identifier :
        * attribute-specifier-sequenceopt case constant-expression :
        * attribute-specifier-sequenceopt default :
        */

    }
    catch
    {
        block_item_delete(p_block_item);
        p_block_item = NULL;
    }

    // if not moved it will be deleted
    attribute_specifier_sequence_delete(p_attribute_specifier_sequence);

    return p_block_item;
}

void try_statement_delete(struct try_statement* _Owner _Opt p)
{
    if (p)
    {
        secondary_block_delete(p->catch_secondary_block_opt);
        secondary_block_delete(p->secondary_block);
        expression_delete(p->msvc_except_expression);
        free(p);
    }
}

void asm_statement_delete(struct asm_statement* _Owner _Opt p)
{
    if (p == NULL)
        return;

    free(p);
}

static struct asm_statement* _Owner msvc_asm_statement(struct parser_ctx* ctx)
{
    struct asm_statement* _Owner p_asm_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_asm_statement = calloc(1, sizeof(struct asm_statement));
        if (p_asm_statement == NULL)
            throw;

        p_asm_statement->p_first_token = ctx->current;

        if (parser_match_tk(ctx, TK_KEYWORD__ASM) != 0)
            throw;
        /*
        * https://learn.microsoft.com/en-us/cpp/assembler/inline/asm?view=msvc-170
        *
        * asm-block:
        * __asm assembly-instruction ;_Opt
        * __asm { assembly-instruction-list } ; opt
        *
        * assembly-instruction-list:
        * assembly-instruction ; opt
        * assembly-instruction ; assembly-instruction-list ;opt
        */

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == '{')
        {
            parser_match(ctx);

            while (ctx->current && ctx->current->type != '}')
            {
                parser_match(ctx);
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_asm_statement->p_last_token = ctx->current;

            if (parser_match_tk(ctx, '}'))
            {
                throw;
            }
        }
        else
        {
            while (ctx->current && ctx->current->type != TK_NEWLINE)
            {
                ctx->current = ctx->current->next;
            }

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_asm_statement->p_last_token = ctx->current;
            parser_match(ctx);
        }

        if (ctx->current && ctx->current->type == ';')
        {
            /* optional */
            p_asm_statement->p_last_token = ctx->current;
            parser_match(ctx);
        }
    }
    catch
    {
        asm_statement_delete(p_asm_statement);
        p_asm_statement = NULL;
    }

    return p_asm_statement;
}

static void gcc_asm_qualifier_opt(struct parser_ctx* ctx)
{
    /*
    * asm-qualifier:
    * volatile
    * __volatile__
    * goto
    * volatile goto
    * __volatile__ goto
    */
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == TK_KEYWORD_VOLATILE)
        {
            parser_match(ctx);
            if (ctx->current->type == TK_KEYWORD_GOTO)
            {
                parser_match(ctx);
            }
        }
        else if (ctx->current->type == TK_KEYWORD_GOTO)
        {
            parser_match(ctx);
        }
    }
    catch
    {
    }
}

static struct asm_statement* _Owner gcc_asm(struct parser_ctx* ctx, bool statement)
{
    /*
    * This is the grammar, but we are using a simple balanced asm ( )
    * //https://gcc.gnu.org/onlinedocs/gcc/Extended-Asm.html
    * asm-statement:
    * asm asm-qualifier[opt] ( asm-template asm-operands[opt] ) ;
    *
    * asm-qualifier:
    * volatile
    * __volatile__
    * goto
    * volatile goto
    * __volatile__ goto
    *
    * asm-template:
    * string-literal
    * asm-template string-literal
    *
    * asm-operands:
    * : output-operands[opt]
    * : input-operands[opt]
    * : clobbers[opt]
    * : goto-labels[opt]
    *
    * output-operands:
    * asm-operand
    * output-operands , asm-operand
    *
    * input-operands:
    * asm-operand
    * input-operands , asm-operand
    *
    * asm-operand:
    * constraint ( expression )
    * [ identifier ] constraint ( expression )
    *
    * clobbers:
    * string-literal
    * clobbers , string-literal
    *
    * goto-labels:
    * identifier
    * goto-labels , identifier
    *
    * constraint:
    * string-literal
    */
    struct asm_statement* _Owner p_asm_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }
        p_asm_statement = calloc(1, sizeof(struct asm_statement));
        if (p_asm_statement == NULL)
            throw;

        p_asm_statement->p_first_token = ctx->current;

        if (parser_match_tk(ctx, TK_KEYWORD__ASM) != 0)
            throw;

        gcc_asm_qualifier_opt(ctx);

        if (parser_match_tk(ctx, '(') != 0)
            throw;

        int count = 1;
        for (;;)
        {
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            if (ctx->current->type == ')')
            {
                count--;
                parser_match(ctx);

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                if (count == 0)
                {
                    p_asm_statement->p_last_token = ctx->current;
                    break;
                }
            }
            else if (ctx->current->type == '(')
            {
                count++;
                parser_match(ctx);
            }
            else
            {
                parser_match(ctx);
            }
        }

        if (statement)
        {
            if (parser_match_tk(ctx, ';') != 0)
                throw;
        }
    }
    catch
    {
        asm_statement_delete(p_asm_statement);
        p_asm_statement = NULL;
    }
    return p_asm_statement;
}

struct asm_statement* _Owner asm_statement(struct parser_ctx* ctx)
{
    if (ctx->options.platform.dialect_msvc_like_asm_statement)
        return msvc_asm_statement(ctx);

    // balanced tokens ( ... )
    return gcc_asm(ctx, true);
}

struct try_statement* _Owner try_statement(struct parser_ctx* ctx)
{
    struct try_statement* _Owner p_try_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_try_statement = calloc(1, sizeof(struct try_statement));

        if (p_try_statement == NULL)
            throw;

        p_try_statement->first_token = ctx->current;

        if (ctx->current->type != TK_KEYWORD_CAKE_TRY && ctx->current->type != TK_KEYWORD_MSVC__TRY)
        {
            throw;
        }

        struct try_statement* try_statement_copy_opt = ctx->p_current_try_statement_opt;
        ctx->p_current_try_statement_opt = p_try_statement;

        p_try_statement->catch_label_id = ctx->label_id++;

        check_indentation_style(ctx, ctx->current);
        parser_match(ctx);

        struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);
        if (p_secondary_block == NULL) throw;
        p_try_statement->secondary_block = p_secondary_block;

        /* restores the previous one */
        ctx->p_current_try_statement_opt = try_statement_copy_opt;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == TK_KEYWORD_CAKE_CATCH)
        {
            p_try_statement->catch_token_opt = ctx->current;
            check_indentation_style(ctx, ctx->current);
            parser_match(ctx);

            assert(p_try_statement->catch_secondary_block_opt == NULL);

            p_try_statement->catch_secondary_block_opt = secondary_block(ctx);
            if (p_try_statement->catch_secondary_block_opt == NULL) throw;

        }
        else if (ctx->current->type == TK_KEYWORD_MSVC__FINALLY)
        {
            p_try_statement->catch_token_opt = ctx->current;
            check_indentation_style(ctx, ctx->current);
            parser_match(ctx);

            assert(p_try_statement->catch_secondary_block_opt == NULL);

            p_try_statement->catch_secondary_block_opt = secondary_block(ctx);
            if (p_try_statement->catch_secondary_block_opt == NULL) throw;
        }
        else if (ctx->current->type == TK_KEYWORD_MSVC__EXCEPT)
        {

            // TODO
            p_try_statement->catch_token_opt = ctx->current;
            check_indentation_style(ctx, ctx->current);
            parser_match(ctx);

            if (parser_match_tk(ctx, '(') != 0) throw;

            p_try_statement->msvc_except_expression = expression(ctx, false);

            if (parser_match_tk(ctx, ')') != 0) throw;

            assert(p_try_statement->catch_secondary_block_opt == NULL);
            p_try_statement->catch_secondary_block_opt = secondary_block(ctx);
            if (p_try_statement->catch_secondary_block_opt == NULL) throw;
        }

        if (!p_try_statement->has_throw)
        {
            if (p_try_statement->catch_secondary_block_opt)
            {
                diagnostic(W_UNRECHEBABLE_CATCH,
                ctx,
                p_try_statement->secondary_block->last_token,
                NULL,
                "catch block is unreachable because the try block contains no throw statement");                
            }
            else
            {
                diagnostic(W_UNRECHEBABLE_CATCH,
                ctx,
                p_try_statement->secondary_block->last_token,
                NULL,
                "try block contains no throw statement");
            }            
        }

        if (p_try_statement->secondary_block &&
                p_try_statement->secondary_block->statement &&
                p_try_statement->secondary_block->statement->unlabeled_statement &&
                p_try_statement->secondary_block->statement->unlabeled_statement->primary_block &&
                p_try_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement &&
                p_try_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement->lint_token)
        {
            check_dianostic_suppression_after(ctx,
                p_try_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement->lint_token);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_try_statement->last_token = previous_parser_token(ctx->current);
    }
    catch
    {
        try_statement_delete(p_try_statement);
        p_try_statement = NULL;
    }
    return p_try_statement;
}

void selection_statement_delete(struct selection_statement* _Owner _Opt p)
{
    if (p)
    {
        secondary_block_delete(p->secondary_block);
        secondary_block_delete(p->else_secondary_block_opt);

        condition_delete(p->condition);
        expression_delete(p->p_hidden_expression);
        init_statement_delete(p->p_init_statement);
        defer_list_destroy(&p->defer_list);
        free(p);
    }
}

/* warning 44 naming the expression and, for an identifier, the line where it is defined */
static void warn_conditional_is_constant(const struct parser_ctx* ctx, const struct expression* p_expression)
{
    if (!object_has_constant_value(&p_expression->object))
        return;

    const struct token* p_defined = NULL;
    if (p_expression->expression_type == EXPR_PRIMARY_ENUMERATOR)
    {
        const struct enumerator* p_enumerator = find_enumerator(ctx, p_expression->first_token->lexeme, NULL);
        if (p_enumerator)
            p_defined = p_enumerator->token;
    }
    else if (p_expression->expression_type == EXPR_PRIMARY_DECLARATOR && p_expression->declarator)
    {
        p_defined = p_expression->declarator->name_opt;
    }

    char see_line_text[40] = { 0 };
    /* see line only makes sense in the same file */
    if (p_defined &&
        p_defined->token_origin == p_expression->first_token->token_origin &&
        p_defined->line != p_expression->first_token->line)
    {
        snprintf(see_line_text, sizeof see_line_text, " (see line %d)", p_defined->line);
    }

    struct osstream ss = { 0 };
    flow_expression_to_string(p_expression, &ss);

    diagnostic(W_CONDITIONAL_IS_CONSTANT,
        ctx,
        p_expression->first_token,
        NULL,
        "conditional expression '%s' is constant%s",
        ss.c_str ? ss.c_str : "",
        see_line_text);

    ss_close(&ss);
}

static void check_constant_condition(const struct parser_ctx* ctx, const struct expression* p_expression)
{
    if (p_expression->expression_type == EXPR_ASSIGNMENT_ASSIGN)
    {
        diagnostic(W_ASSIGNMENT_IN_CONDITION,
            ctx,
            p_expression->first_token,
            NULL,
            "assignment in condition, use '==' for comparison or extra parentheses to silence");
    }

    warn_conditional_is_constant(ctx, p_expression);
}
/*
* C23 6.8.4.1, 6.8.5.1 the controlling expression of an if, while, do or
* for statement shall have scalar type.
*/
static void check_controlling_expression(const struct parser_ctx* ctx, const struct expression* p_expression)
{
    if (!type_is_scalar_decay(&p_expression->object.type))
    {
        diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
            ctx,
            p_expression->first_token,
            NULL,
            "controlling expression must have scalar type");
    }

    check_constant_condition(ctx, p_expression);
}

static bool block_item_is_fallthrough_marker(const struct block_item* p_item)
{
    return p_item->unlabeled_statement &&
        p_item->unlabeled_statement->expression_statement &&
        p_item->unlabeled_statement->expression_statement->expression_opt == NULL &&
        p_item->unlabeled_statement->expression_statement->p_attribute_specifier_sequence &&
        (p_item->unlabeled_statement->expression_statement->p_attribute_specifier_sequence->attributes_flags & STD_ATTRIBUTE_FALLTHROUGH);
}

static void check_switch_fallthrough(const struct parser_ctx* ctx, const struct selection_statement* p_selection_statement)
{
    if (p_selection_statement->secondary_block == NULL ||
        p_selection_statement->secondary_block->statement == NULL ||
        p_selection_statement->secondary_block->statement->unlabeled_statement == NULL ||
        p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block == NULL ||
        p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement == NULL)
    {
        return;
    }

    const struct block_item_list* p_list =
        &p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement->block_item_list;

    const struct block_item* prev = NULL;
    const struct block_item* p_item = p_list->head;
    while (p_item)
    {
        if (p_item->label)
        {
            if (prev != NULL && prev->label == NULL)
            {
                const bool ends_with_jump =
                    prev->unlabeled_statement && unlabeled_statement_ends_with_jump(prev->unlabeled_statement);//lint 68 BUG 

                if (!ends_with_jump && !block_item_is_fallthrough_marker(prev))
                {
                    diagnostic(W_FLOW_FALLTHROUGH,
                        ctx,
                        p_item->label->p_first_token,
                        NULL,
                        "unannotated fall-through between switch labels; add a 'break' or '[[fallthrough]];'");
                }
            }
        }
        else if (block_item_is_fallthrough_marker(p_item))
        {
            if (p_item->next == NULL || p_item->next->label == NULL)
            {
                if (p_item->unlabeled_statement &&
                    p_item->unlabeled_statement->expression_statement &&
                    p_item->unlabeled_statement->expression_statement->p_attribute_specifier_sequence)
                {
                    diagnostic(W_FLOW_FALLTHROUGH,
                               ctx,
                               p_item->unlabeled_statement->expression_statement->p_attribute_specifier_sequence->first_token,
                               NULL,
                               "'[[fallthrough]]' attribute must appear as the last statement before a case or default label");
                }
            }
        }

        prev = p_item;
        p_item = p_item->next;
    }
}

struct selection_statement* _Owner selection_statement(struct parser_ctx* ctx)
{
    /*
    * selection-statement: //C23
    * "if" ( expression ) secondary-block
    * "if" ( expression ) secondary-block else secondary-block
    * "switch" ( expression ) secondary-block
    */

    /*
        Extension

        selection-statement: C2Y?
        "if" ( init-statement _Opt condition ) secondary-block
        "if" ( init-statement _Opt condition ) secondary-block "else" secondary-block
        switch ( init-statement _Opt condition ) secondary-block

        C2Y

        selection-statement:
        if ( selection-header ) secondary-block
        if ( selection-header ) secondary-block else secondary-block
        switch ( selection-header ) secondary-block

        selection-header:
        expression
        declaration expression
        simple-declaration

        simple-declaration:
        attribute-specifier-sequenceopt declaration-specifiers declarator = initializer

    */

    struct scope if_scope = { 0 };
    scope_list_push(&ctx->scopes, &if_scope);

    struct selection_statement* _Owner p_selection_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_selection_statement = calloc(1, sizeof(struct selection_statement));

        if (p_selection_statement == NULL)
        {
            throw;
        }

        p_selection_statement->label_id = ctx->label_id++;
        p_selection_statement->first_token = ctx->current;

        const bool is_if = (ctx->current->type == TK_KEYWORD_IF);
        if (ctx->current->type == TK_KEYWORD_IF ||
            ctx->current->type == TK_KEYWORD_SWITCH)
        {
            parser_match(ctx);
        }
        else
        {
            throw;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        check_keyword_space_style(ctx, ctx->current);

        p_selection_statement->open_parentesis_token = ctx->current;

        if (parser_match_tk(ctx, '(') != 0)
            throw;

        /*
        * init-statement and condition are  almost the same.
        * the diference is that init-statement has ;
        */
        p_selection_statement->p_init_statement = init_statement(ctx, true);

        if (p_selection_statement->p_init_statement == NULL)
            throw;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type == ';')
        {
            /*
            * We only know if we are at init-statement if we find ;
            */

            // fixing the last_token
            if (p_selection_statement->p_init_statement->p_simple_declaration)
                p_selection_statement->p_init_statement->p_simple_declaration->last_token = ctx->current;

            parser_match(ctx);
            p_selection_statement->condition = condition(ctx);
            if (is_if &&
                p_selection_statement->condition &&
                p_selection_statement->condition->expression)
            {
                check_constant_condition(ctx, p_selection_statement->condition->expression);
            }
        }
        else if (ctx->current->type == ')')
        {
            /*
            * We only know if we are at init-statement if we find ;
            * In this case it is NOT.
            * So we copy parts of init-statement to condition
            */

            /* ignore that init_statement */
            p_selection_statement->condition = calloc(1, sizeof * p_selection_statement->condition);
            if (p_selection_statement->condition == NULL)
                throw;

            // steal expression
            if (p_selection_statement->p_init_statement->p_expression_statement &&
                p_selection_statement->p_init_statement->p_expression_statement->expression_opt)
            {
                p_selection_statement->condition->first_token = p_selection_statement->p_init_statement->p_expression_statement->expression_opt->first_token;
                p_selection_statement->condition->last_token = p_selection_statement->p_init_statement->p_expression_statement->expression_opt->last_token;

                p_selection_statement->condition->expression =
                    p_selection_statement->p_init_statement->p_expression_statement->expression_opt;
                p_selection_statement->p_init_statement->p_expression_statement->expression_opt = NULL;

                if (is_if)
                {
                    check_controlling_expression(ctx, p_selection_statement->condition->expression);
                }
            }

            if (p_selection_statement->p_init_statement->p_simple_declaration)
            {
                p_selection_statement->condition->first_token = p_selection_statement->p_init_statement->p_simple_declaration->first_token;
                p_selection_statement->condition->last_token = p_selection_statement->p_init_statement->p_simple_declaration->last_token;

                struct init_declarator* p_first_init_declarator =
                    p_selection_statement->p_init_statement->p_simple_declaration->init_declarator_list.head;

                if (p_first_init_declarator == NULL)
                {
                    throw;
                }

                /*
                * Constraint: storage-class specifiers other than auto, constexpr or register
                * shall not appear in the declaration specifiers of a declaration-condition.
                */
                const enum storage_class_specifier_flags storage_flags =
                    p_selection_statement->p_init_statement->p_simple_declaration->p_declaration_specifiers ?
                    p_selection_statement->p_init_statement->p_simple_declaration->p_declaration_specifiers->storage_class_specifier_flags :
                    STORAGE_SPECIFIER_NONE;

                if (storage_flags & (STORAGE_SPECIFIER_TYPEDEF |
                    STORAGE_SPECIFIER_EXTERN |
                    STORAGE_SPECIFIER_STATIC |
                    STORAGE_SPECIFIER_THREAD_LOCAL))
                {
                    diagnostic(C_ERROR_INVALID_DECLARATION_CONDITION,
                        ctx,
                        p_selection_statement->condition->first_token,
                        NULL,
                        "storage-class specifiers other than 'auto', 'constexpr' or 'register' are not allowed in the controlling clause of '%s'",
                        is_if ? "if" : "switch");
                }

                /*
                * C2Y 6.8.5.1 (N3580) declaration-condition:
                *   attribute-specifier-sequence opt declaration-specifiers declarator = initializer
                * It declares exactly one object and the initializer is mandatory.
                */
                if (p_first_init_declarator->next != NULL)
                {
                    diagnostic(C_ERROR_INVALID_DECLARATION_CONDITION,
                        ctx,
                        p_first_init_declarator->next->p_declarator->first_token_opt,
                        NULL,
                        "a declaration in the controlling clause of '%s' must declare exactly one object",
                        is_if ? "if" : "switch");
                }

                if (p_first_init_declarator->initializer == NULL)
                {
                    diagnostic(C_ERROR_INVALID_DECLARATION_CONDITION,
                        ctx,
                        p_first_init_declarator->p_declarator->first_token_opt,
                        NULL,
                        "a declaration in the controlling clause of '%s' must have an initializer",
                        is_if ? "if" : "switch");
                }

                /*
                * The third form  T D = X  is treated as  T D = X; D  so the
                * declared object is the controlling expression and shall have scalar type.
                */
                if (!type_is_scalar_decay(&p_first_init_declarator->p_declarator->object.type))
                {
                    diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
                        ctx,
                        p_first_init_declarator->p_declarator->first_token_opt,
                        NULL,
                        "controlling expression must have scalar type");
                }

                /*
                * Only the first declarator is moved to the condition. Any extra
                * ones (already diagnosed) stay in the list and are freed with
                * the init-statement below.
                */
                if (p_first_init_declarator->next == NULL)
                {
                    p_selection_statement->p_init_statement->p_simple_declaration->init_declarator_list.tail = NULL;
                }

                p_selection_statement->condition->p_init_declarator =
                    p_selection_statement->p_init_statement->p_simple_declaration->init_declarator_list.head; /* MOVED */

                p_selection_statement->p_init_statement->p_simple_declaration->init_declarator_list.head =
                    p_first_init_declarator->next; /* MOVED */

                p_first_init_declarator->next = NULL;

                p_selection_statement->condition->p_declaration_specifiers =
                    p_selection_statement->p_init_statement->p_simple_declaration->p_declaration_specifiers; /* MOVED */

                p_selection_statement->p_init_statement->p_simple_declaration->p_declaration_specifiers = NULL; /* MOVED */
            }

            init_statement_delete(p_selection_statement->p_init_statement);
            p_selection_statement->p_init_statement = NULL;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (!is_if &&
            p_selection_statement->condition &&
            p_selection_statement->condition->expression)
        {
            warn_conditional_is_constant(ctx, p_selection_statement->condition->expression);
        }

        p_selection_statement->close_parentesis_token = ctx->current;
        if (parser_match_tk_lint(ctx, ')', &p_selection_statement->lint_token) != 0)
            throw;

        if (p_selection_statement &&
            p_selection_statement->lint_token)
        {
            check_compiler_dianostic_suppression(ctx, p_selection_statement->lint_token);
        }

        // if (object_has_constant_value(&p_selection_statement->init_statement_expression->object))
        // {
        // diagnostic(W_CONDITIONAL_IS_CONSTANT, ctx, p_selection_statement->init_statement_expression->first_token, "conditional expression is constant");
        // }

        if (!is_if && p_selection_statement && p_selection_statement->condition &&
            p_selection_statement->condition->expression)
        {
            if (type_is_bool(&p_selection_statement->condition->expression->object.type) ||
                type_is_essential_bool(&p_selection_statement->condition->expression->object.type))
            {
                diagnostic(W_SWITCH,
                    ctx,
                    p_selection_statement->condition->first_token,
                    NULL,
                    "switch condition has boolean value"); // [-Wswitch-bool]
            }

            /*
            * C11 6.8.4.2/1 — the controlling expression of a switch statement
            * shall have integer type (not merely scalar — float is not allowed).
            */
            if (!type_is_integer(&p_selection_statement->condition->expression->object.type))
            {
                diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
                    ctx,
                    p_selection_statement->condition->first_token,
                    NULL,
                    "switch controlling expression must have integer type");
            }
        }

        struct selection_statement* previous = ctx->p_current_switch_statement;

        if (p_selection_statement->first_token->type == TK_KEYWORD_SWITCH)
        {
            ctx->p_current_switch_statement = p_selection_statement;
        }

        struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);

        if (p_secondary_block == NULL)
        {
            throw;
        }

        if (p_secondary_block->statement->unlabeled_statement &&
            p_secondary_block->statement->unlabeled_statement->expression_statement &&
            p_secondary_block->statement->unlabeled_statement->expression_statement->expression_opt == NULL &&
            !(is_if && ctx->current && ctx->current->type == TK_KEYWORD_ELSE))
        {
            /* if (cond) ; else ...  is a common idiom (e.g. assert()-style macros), not a mistake */
            diagnostic(W_SWITCH,
                ctx,
                p_secondary_block->first_token,
                NULL,
                "empty controlled statement found; is this the intent?");

        }

        assert(p_selection_statement->secondary_block == NULL);

        p_selection_statement->secondary_block = p_secondary_block;

        ctx->p_current_switch_statement = previous;

        if (is_if && ctx->current && ctx->current->type == TK_KEYWORD_ELSE)
        {
            check_else_placement_style(ctx, ctx->current);
            p_selection_statement->else_token_opt = ctx->current;
            parser_match(ctx);
            assert(p_selection_statement->else_secondary_block_opt == NULL);

            struct secondary_block* _Owner p_secondary_block2 = secondary_block(ctx);
            if (p_secondary_block2 == NULL) throw;

            p_selection_statement->else_secondary_block_opt = p_secondary_block2;
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }



        p_selection_statement->last_token = previous_parser_token(ctx->current);

        if (p_selection_statement->first_token->type == TK_KEYWORD_SWITCH)
        {
            check_switch_fallthrough(ctx, p_selection_statement);

            // switch of enum without default, then we check if all items were used
            if (case_label_list_find_default(&p_selection_statement->label_list) == NULL)
            {
                const struct enum_specifier* p_enum_specifier = NULL;

                if (p_selection_statement->condition &&
                    p_selection_statement->condition->expression &&
                    p_selection_statement->condition->expression->object.type.enum_specifier)
                {
                    p_enum_specifier = get_enum_specifier_definition(p_selection_statement->condition->expression->object.type.enum_specifier);
                }

                if (p_enum_specifier)
                {
                    const struct enumerator* p = p_enum_specifier->enumerator_list.head;
                    while (p)
                    {
                        struct label* p_used = case_label_list_find(ctx, &p_selection_statement->label_list, &p->value);

                        if (p_used == NULL)
                        {
                            diagnostic(W_SWITCH,
                                ctx,
                                p_selection_statement->last_token,
                                NULL,
                                "enumeration '%s' not handled in switch", p->token->lexeme);
                        }
                        p = p->next;
                    }
                }
            }

            if (p_selection_statement->secondary_block &&
                p_selection_statement->secondary_block->statement &&
                p_selection_statement->secondary_block->statement->unlabeled_statement &&
                p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block &&
                p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement &&
                p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement->lint_token)
            {
                // switch case non used...
                check_dianostic_suppression_after(ctx,
                    p_selection_statement->secondary_block->statement->unlabeled_statement->primary_block->compound_statement->lint_token);
            }
        }

    }
    catch
    {
        selection_statement_delete(p_selection_statement);
        p_selection_statement = NULL;
    }
    scope_list_pop(&ctx->scopes);
    scope_destroy(&if_scope);

    return p_selection_statement;
}

struct defer_statement* _Owner defer_statement(struct parser_ctx* ctx)
{
    struct defer_statement* _Owner p_defer_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type != TK_KEYWORD_DEFER)
            throw;

        p_defer_statement = calloc(1, sizeof(struct defer_statement));

        if (p_defer_statement == NULL)
            throw;

        p_defer_statement->first_token = ctx->current;
        parser_match(ctx);

        const struct defer_statement* p_previous_defer_statement_opt = ctx->p_current_defer_statement_opt;

        ctx->p_current_defer_statement_opt = p_defer_statement;

        struct unlabeled_statement* _Owner p_unlabeled_statement = unlabeled_statement(ctx, NULL); // TODO unlabeled_statement
        if (p_unlabeled_statement == NULL) throw;

        p_defer_statement->unlabeled_statement = p_unlabeled_statement;

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_defer_statement->last_token = previous_parser_token(ctx->current);

        ctx->p_current_defer_statement_opt = p_previous_defer_statement_opt;
    }
    catch
    {
        defer_statement_delete(p_defer_statement);
        p_defer_statement = NULL;
    }
    return p_defer_statement;
}

void iteration_statement_delete(struct iteration_statement* _Owner _Opt p)
{
    if (p)
    {
        expression_delete(p->expression0);
        expression_delete(p->expression1);
        expression_delete(p->expression2);
        declaration_delete(p->declaration);
        secondary_block_delete(p->secondary_block);
        defer_list_destroy(&p->defer_list);
        free(p);
    }
}

struct iteration_statement* _Owner iteration_statement(struct parser_ctx* ctx)
{
    /*
    * iteration-statement:
    * while ( expression ) statement
    * do statement while ( expression ) ;
    * for ( expressionopt ; expressionopt ; expressionopt ) statement
    * for ( declaration expressionopt ; expressionopt ) statement
    */
    const struct iteration_statement* const p_current_iteration_statement = ctx->p_current_iteration_statement;
    struct iteration_statement* _Owner p_iteration_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_iteration_statement = calloc(1, sizeof(struct iteration_statement));

        if (p_iteration_statement == NULL)
            throw;

        p_iteration_statement->first_token = ctx->current;
        ctx->p_current_iteration_statement = p_iteration_statement;

        if (ctx->current->type == TK_KEYWORD_DO)
        {
            parser_match(ctx);

            struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);
            if (p_secondary_block == NULL) throw;

            p_iteration_statement->secondary_block = p_secondary_block;

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            p_iteration_statement->second_token = ctx->current;

            if (parser_match_tk(ctx, TK_KEYWORD_WHILE) != 0)
                throw;
            if (parser_match_tk(ctx, '(') != 0)
                throw;

            p_iteration_statement->expression1 = expression(ctx, false);
            if (p_iteration_statement->expression1 != NULL &&
                !type_is_scalar_decay(&p_iteration_statement->expression1->object.type))
            {
                diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
                    ctx,
                    p_iteration_statement->expression1->first_token,
                    NULL,
                    "controlling expression must have scalar type");
            }
            if (parser_match_tk(ctx, ')') != 0)
                throw;

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            check_no_space_before_semicolon_style(ctx, ctx->current);
            if (parser_match_tk_lint(ctx, ';', &p_iteration_statement->p_lint_token) != 0)
                throw;

            if (p_iteration_statement->p_lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_iteration_statement->p_lint_token);
            }
        }
        else if (ctx->current->type == TK_KEYWORD_WHILE)
        {
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            check_keyword_space_style(ctx, ctx->current);

            if (parser_match_tk(ctx, '(') != 0)
                throw;

            p_iteration_statement->expression1 = expression(ctx, false);
            if (p_iteration_statement->expression1 != NULL)
            {
                if (!type_is_scalar_decay(&p_iteration_statement->expression1->object.type))
                {
                    diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
                        ctx,
                        p_iteration_statement->expression1->first_token,
                        NULL,
                        "controlling expression must have scalar type");
                }

                /*
                * `while (1)` is a well-known idiom for an infinite loop,
                * so it is exempted from the constant-condition warning
                * (same convention as MSVC's C4127 for this literal).
                */
                const bool is_while_1 =
                    p_iteration_statement->expression1->first_token ==
                    p_iteration_statement->expression1->last_token &&
                    strcmp(p_iteration_statement->expression1->first_token->lexeme, "1") == 0;

                if (!is_while_1)
                {
                    check_constant_condition(ctx, p_iteration_statement->expression1);
                }
            }
            if (parser_match_tk_lint(ctx, ')', &p_iteration_statement->p_lint_token) != 0)
                throw;

            if (p_iteration_statement &&
                p_iteration_statement->p_lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_iteration_statement->p_lint_token);
            }

            struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);
            if (p_secondary_block == NULL) throw;
            p_iteration_statement->secondary_block = p_secondary_block;
        }
        else if (ctx->current->type == TK_KEYWORD_FOR)
        {
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            check_keyword_space_style(ctx, ctx->current);

            if (parser_match_tk(ctx, '(') != 0)
                throw;
            if (first_of_declaration_specifier(ctx))
            {
                struct scope for_scope = { 0 };
                scope_list_push(&ctx->scopes, &for_scope);

                p_iteration_statement->declaration = declaration(ctx, NULL, STORAGE_SPECIFIER_BLOCK_SCOPE, false);

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);

                    scope_list_pop(&ctx->scopes);
                    scope_destroy(&for_scope);
                    throw;
                }

                if (ctx->current->type != ';')
                {
                    p_iteration_statement->expression1 = expression(ctx, false);
                    if (p_iteration_statement->expression1 == NULL)
                    {
                        scope_list_pop(&ctx->scopes);
                        scope_destroy(&for_scope);
                        throw;
                    }

                    check_controlling_expression(ctx, p_iteration_statement->expression1);
                }

                if (parser_match_tk(ctx, ';') != 0)
                {
                    scope_list_pop(&ctx->scopes);
                    scope_destroy(&for_scope);
                    throw;
                }

                if (ctx->current == NULL)
                {

                    unexpected_end_of_file(ctx);

                    scope_list_pop(&ctx->scopes);
                    scope_destroy(&for_scope);
                    throw;
                }

                if (ctx->current->type != ')')
                {
                    p_iteration_statement->expression2 = expression(ctx, false);

                    /* `for (...; ...; i++)` -- the third clause is discarded too. */
                    expression_mark_discarded_write(p_iteration_statement->expression2);
                }

                if (parser_match_tk(ctx, ')') != 0)
                {
                    scope_list_pop(&ctx->scopes);
                    scope_destroy(&for_scope);
                    throw;
                }

                struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);
                if (p_secondary_block == NULL)
                {
                    scope_list_pop(&ctx->scopes);
                    scope_destroy(&for_scope);
                    throw;
                }

                p_iteration_statement->secondary_block = p_secondary_block;

                scope_list_pop(&ctx->scopes);

                scope_destroy(&for_scope);
            }
            else
            {
                /*
                *   int i;
                *   for (i = 0; i < 10; i++)
                *   {
                *   }
                */

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                if (ctx->current->type != ';')
                    p_iteration_statement->expression0 = expression(ctx, false);
                if (parser_match_tk(ctx, ';') != 0)
                    throw;

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                if (ctx->current->type != ';')
                {
                    p_iteration_statement->expression1 = expression(ctx, false);
                    if (p_iteration_statement->expression1 == NULL) throw;
                    check_controlling_expression(ctx, p_iteration_statement->expression1);
                }

                if (parser_match_tk(ctx, ';') != 0)
                    throw;

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                if (ctx->current->type != ')')
                {
                    p_iteration_statement->expression2 = expression(ctx, false);

                    /* `for (...; ...; i++)` -- the third clause is discarded too. */
                    expression_mark_discarded_write(p_iteration_statement->expression2);
                }

                if (parser_match_tk(ctx, ')') != 0)
                    throw;

                if (ctx->current == NULL)
                {
                    unexpected_end_of_file(ctx);
                    throw;
                }

                struct secondary_block* _Owner p_secondary_block = secondary_block(ctx);
                if (p_secondary_block == NULL) throw;

                p_iteration_statement->secondary_block = p_secondary_block;
            }
        }
    }
    catch
    {
        iteration_statement_delete(p_iteration_statement);
        p_iteration_statement = NULL;
    }

    ctx->p_current_iteration_statement = p_current_iteration_statement; /* restore */

    return p_iteration_statement;
}

void jump_statement_delete(struct jump_statement* _Owner _Opt p)
{
    if (p)
    {
        defer_list_destroy(&p->defer_list);
        expression_delete(p->expression_opt);
        free(p);
    }
}

struct jump_statement* _Owner jump_statement(struct parser_ctx* ctx)
{
    /*
    * jump-statement:
    * goto identifier ;
    * continue ;
    * break ;
    * return expressionopt ;
    */

    /*
    * throw; (extension)
    */

    struct jump_statement* _Owner p_jump_statement = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_jump_statement = calloc(1, sizeof(struct jump_statement));

        if (p_jump_statement == NULL)
            throw;

        p_jump_statement->first_token = ctx->current;

        if (ctx->current->type == TK_KEYWORD_GOTO)
        {
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            struct label_list_item* p_label_list_item =
                label_list_find(&ctx->label_list, ctx->current->lexeme);

            if (p_label_list_item == NULL)
            {
                struct label_list_item* _Owner p_label_list_item_new = calloc(1, sizeof * p_label_list_item_new);
                if (p_label_list_item_new)
                {
                    p_label_list_item_new->p_last_usage = ctx->current;
                    label_list_push(&ctx->label_list, p_label_list_item_new);
                }
            }
            else
            {
                p_label_list_item->p_last_usage = ctx->current;
            }

            if (find_definition_is_cursor(ctx, ctx->current))
            {
                if (p_label_list_item && p_label_list_item->p_defined)
                {
                    find_definition_set(ctx, p_label_list_item->p_defined);
                    throw; /* found: leave the parser like an error */
                }

                /* the label comes later in the function: keep parsing until it */
                ctx->p_find_definition_label_use = ctx->current;
            }

            p_jump_statement->label = ctx->current;
            if (parser_match_tk(ctx, TK_IDENTIFIER) != 0)
                throw;
        }
        else if (ctx->current->type == TK_KEYWORD_CONTINUE)
        {
            if (ctx->p_current_iteration_statement == NULL)
            {
                /* not fatal, like break: keep parsing so a trailing //lint is seen */
                diagnostic(C_ERROR_CONTINUE_NOT_WITHIN_ITERATION, ctx, ctx->current, NULL, "'continue' statement not in loop statement");
            }
            parser_match(ctx);
        }
        else if (ctx->current->type == TK_KEYWORD_BREAK)
        {
            const bool in_switch =
                ctx->p_current_switch_statement && ctx->p_current_switch_statement->first_token->type == TK_KEYWORD_SWITCH;

            if (ctx->p_current_iteration_statement == NULL && !in_switch)
            {
                diagnostic(C_ERROR_BREAK_NOT_WITHIN_ITERATION,
                    ctx,
                    ctx->current,
                    NULL,
                    "'break' statement not in loop or switch statement");
            }
            parser_match(ctx);
        }
        else if (ctx->current->type == TK_KEYWORD_CAKE_THROW)
        {
            if (ctx->p_current_try_statement_opt == NULL)
            {
                diagnostic(C_ERROR_THROW_STATEMENT_NOT_WITHIN_TRY_BLOCK, ctx, ctx->current, NULL, "throw statement not within try block");
            }
            else
            {
                p_jump_statement->label_id = ctx->p_current_try_statement_opt->catch_label_id;
                ctx->p_current_try_statement_opt->has_throw = true;
            }

            parser_match(ctx);
        }
        else if (ctx->current->type == TK_KEYWORD_RETURN)
        {
            if (ctx->p_current_defer_statement_opt != NULL)
            {
                diagnostic(C_ERROR_RETURN_CANNOT_BE_USED_INSIDE_DEFER,
                    ctx,
                    ctx->current,
                    NULL,
                    "%s",
                    "return cannot be used inside defer statement");
            }

            check_return_space_style(ctx, ctx->current);

            const struct token* const p_return_token = ctx->current;
            parser_match(ctx);

            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            /*
            * Check if return type is compatible with function return
            */
            struct type return_type =
                get_function_return_type(&ctx->p_current_function_opt->object.type);

            if (ctx->current->type != ';')
            {
                p_jump_statement->expression_opt = expression(ctx, false);

                if (p_jump_statement->expression_opt)
                {
                    if (type_is_void(&return_type))
                    {
                        const char* func_name =
                            ctx->p_current_function_opt->name_opt ?
                            ctx->p_current_function_opt->name_opt->lexeme :
                            "unnamed";

                        diagnostic(C_ERROR_VOID_FUNCTION_SHOULD_NOT_RETURN_VALUE,
                            ctx,
                            p_return_token, NULL,
                            "void function '%s' should not return a value",
                            func_name);
                    }
                    else
                    {
                        check_assigment(ctx,
                            &return_type,
                            p_jump_statement->expression_opt,
                            ASSIGMENT_TYPE_RETURN);
                    }
                }
            }
            else
            {
                if (!type_is_void(&return_type))
                {
                    const char* func_name =
                        ctx->p_current_function_opt->name_opt ?
                        ctx->p_current_function_opt->name_opt->lexeme :
                        "unnamed";

                    diagnostic(C_ERROR_NON_VOID_FUNCTION_SHOULD_RETURN_VALUE,
                        ctx,
                        p_return_token, NULL,
                        "non-void function '%s' should return a value",
                        func_name);
                }
            }
            type_destroy(&return_type);
        }
        else
        {
            assert(false);
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_jump_statement->last_token = ctx->current;
        check_no_space_before_semicolon_style(ctx, ctx->current);
        if (parser_match_tk_lint(ctx, ';', &p_jump_statement->p_lint_token) != 0)
            throw;
        if (p_jump_statement &&
            p_jump_statement->p_lint_token)
        {
            check_compiler_dianostic_suppression(ctx, p_jump_statement->p_lint_token);
        }
    }
    catch
    {
        jump_statement_delete(p_jump_statement);
        p_jump_statement = NULL;
    }
    return p_jump_statement;
}

void expression_statement_delete(struct expression_statement* _Owner _Opt p)
{
    if (p)
    {
        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        expression_delete(p->expression_opt);
        free(p);
    }
}

struct expression_statement* _Owner expression_statement(struct parser_ctx* ctx, bool ignore_semicolon, struct attribute_specifier_sequence* _Owner _Opt p_attribute_specifier_sequence)
{
    struct expression_statement* _Owner p_expression_statement = calloc(1, sizeof(struct expression_statement));
    try
    {
        /*
        * expression-statement:
        * expression _Opt ;
        * attribute-specifier-sequence expression ;
        */
        if (p_expression_statement == NULL)
            throw;

        p_expression_statement->p_attribute_specifier_sequence = p_attribute_specifier_sequence; /* MOVED */
        p_attribute_specifier_sequence = NULL; /* MOVED */

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        if (ctx->current->type != ';')
        {
            p_expression_statement->expression_opt = expression(ctx, false);

            if (p_expression_statement->expression_opt == NULL)
                throw;

            /* Discarded value: `n++;` here is a pure set (W_SET_BUT_NOT_USED). */
            expression_mark_discarded_write(p_expression_statement->expression_opt);
        }

        if (!ignore_semicolon)
        {
            if (ctx->current == NULL)
            {
                unexpected_end_of_file(ctx);
                throw;
            }

            check_no_space_before_semicolon_style(ctx, ctx->current);
            if (parser_match_tk_lint(ctx, ';', &p_expression_statement->p_lint_token) != 0)
                throw;
        }
    }
    catch
    {
        expression_statement_delete(p_expression_statement);
        p_expression_statement = NULL;
    }

    attribute_specifier_sequence_delete(p_attribute_specifier_sequence); /* normally null */

    return p_expression_statement;
}

void declaration_list_add(struct declaration_list* list, struct declaration* _Owner p_declaration)
{
    if (list->head == NULL)
    {
        list->head = p_declaration;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);
        list->tail->next = p_declaration; //lint 26 33
    }
    list->tail = p_declaration;
}

void simple_declaration_delete(struct simple_declaration* _Owner _Opt p_simple_declaration)
{
    if (p_simple_declaration)
    {
        declaration_specifiers_delete(p_simple_declaration->p_declaration_specifiers);
        init_declarator_list_destroy(&p_simple_declaration->init_declarator_list);
        attribute_specifier_sequence_delete(p_simple_declaration->p_attribute_specifier_sequence);

        free(p_simple_declaration);
    }
}

void condition_delete(struct condition* _Owner _Opt p_condition)
{
    if (p_condition)
    {
        init_declarator_release(p_condition->p_init_declarator);
        expression_delete(p_condition->expression);

        attribute_specifier_sequence_delete(p_condition->p_attribute_specifier_sequence);
        declaration_specifiers_delete(p_condition->p_declaration_specifiers);
        free(p_condition);
    }
}

struct condition* _Owner condition(struct parser_ctx* ctx)
{
    /*
    * condition :
    * expression
    * attribute-specifier-seq opt decl-specifier-seq declarator initializer
    */
    struct condition* _Owner p_condition = NULL;
    try
    {
        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }

        p_condition = calloc(1, sizeof * p_condition);
        if (p_condition == NULL)
            throw;

        p_condition->first_token = ctx->current;
        if (first_of_declaration_specifier(ctx))
        {
            /*
            * C2Y 6.8.5.1 (N3580): the clause after the init-statement is an
            * expression only. The C++ "condition" form, that allows a second
            * declaration here (if (int x = 0; int y = x + 1)), was intentionally
            * left out of C2Y.
            */
            diagnostic(C_ERROR_INVALID_DECLARATION_CONDITION,
                ctx,
                ctx->current,
                NULL,
                "expected an expression; a declaration is not allowed after the init-statement");

            /* error recovery: parse the declaration anyway to keep going */
            p_condition->p_attribute_specifier_sequence = attribute_specifier_sequence(ctx);

            p_condition->p_declaration_specifiers = declaration_specifiers(ctx, STORAGE_SPECIFIER_BLOCK_SCOPE);
            if (p_condition->p_declaration_specifiers == NULL)
                throw;

            struct init_declarator* _Owner p_init_declarator =
                init_declarator(ctx, p_condition->p_declaration_specifiers);

            if (p_init_declarator == NULL)
                throw;

            p_condition->p_init_declarator = p_init_declarator;
        }
        else
        {
            p_condition->expression = expression(ctx, false);
            if (p_condition->expression == NULL)
                throw;

            /*
            * C11 6.8.4.1/1, 6.8.5/2 — the controlling expression of an
            * if/switch/while/for/do statement shall have scalar type.
            */
            if (!type_is_scalar_decay(&p_condition->expression->object.type))
            {
                diagnostic(C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE,
                    ctx,
                    p_condition->expression->first_token,
                    NULL,
                    "controlling expression must have scalar type");
            }
        }

        if (ctx->current == NULL)
        {
            unexpected_end_of_file(ctx);
            throw;
        }



        p_condition->last_token = previous_parser_token(ctx->current);
    }
    catch
    {
        condition_delete(p_condition);
        p_condition = NULL;
    }
    return p_condition;
}

void init_statement_delete(struct init_statement* _Owner _Opt p_init_statement)
{
    if (p_init_statement)
    {
        expression_statement_delete(p_init_statement->p_expression_statement);
        simple_declaration_delete(p_init_statement->p_simple_declaration);
        free(p_init_statement);
    }
}

struct init_statement* _Owner init_statement(struct parser_ctx* ctx, bool ignore_semicolon)
{
    /*
    * expression-statement
    * simple-declaration
    */
    struct init_statement* _Owner p_init_statement = NULL;
    try
    {
        p_init_statement = calloc(1, sizeof * p_init_statement);

        if (p_init_statement == NULL)
            throw;

        struct attribute_specifier_sequence* _Owner p_attribute_specifier_sequence = attribute_specifier_sequence_opt(ctx);

        if (first_of_declaration_specifier(ctx))
        {
            p_init_statement->p_simple_declaration = simple_declaration(ctx, ignore_semicolon, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL; // MOVED
        }
        else
        {
            p_init_statement->p_expression_statement = expression_statement(ctx, ignore_semicolon, p_attribute_specifier_sequence);
            p_attribute_specifier_sequence = NULL; // MOVED

            if (p_init_statement->p_expression_statement &&
                p_init_statement->p_expression_statement->p_lint_token)
            {
                check_compiler_dianostic_suppression(ctx, p_init_statement->p_expression_statement->p_lint_token);
            }
        }
    }
    catch
    {
        init_statement_delete(p_init_statement);
        p_init_statement = NULL;
    }
    return p_init_statement;
}

void declaration_delete(struct declaration* _Owner _Opt p)
{
    if (p)
    {

        attribute_specifier_sequence_delete(p->p_attribute_specifier_sequence);
        static_assertion_delete(p->static_assertion);

        declaration_specifiers_delete(p->declaration_specifiers);

        compound_statement_delete(p->function_body);
        pragma_declaration_delete(p->pragma_declaration);

        init_declarator_list_destroy(&p->init_declarator_list);
        defer_list_destroy(&p->defer_list);
        assert(p->next == NULL);
        free(p); //lint 29 assert line 15251
    }
}

void declaration_list_destroy(_Dtor struct declaration_list* list)
{
    struct declaration* _Owner p = list->head;
    while (p)
    {
        struct declaration* _Owner next = p->next;
        p->next = NULL;
        declaration_delete(p);
        p = next;
    }
}


void global_unused_functions_clear(_Clear struct global_unused_list* p)
{
    for (int i = 0; i < p->size; i++)
    {
        free(p->data[i].name); //lint 33
        free(p->data[i].file); //lint 33
    }
    free(p->data); //lint 29 29 (name and file are freed per element above)
    p->data = NULL;
    p->size = 0;
    p->capacity = 0;
    free(p->root_dir);
    p->root_dir = NULL;
}

static int global_unused_find(const struct global_unused_list* p, enum global_unused_kind kind, const char* name, const char* file, int line)
{
    int index = -1;
    for (int i = 0; i < p->size && index < 0; i++)
    {
        const struct global_unused_entry* e = &p->data[i]; //lint 33
        if (e->kind == kind &&
            strcmp(e->name, name) == 0 &&
            (kind == GLOBAL_UNUSED_FUNCTION || (e->line == line && strcmp(e->file, file) == 0)))
        {
            index = i;
        }
    }
    return index;
}

void global_unused_register(struct global_unused_list* p, enum global_unused_kind kind, const char* name, const char* file, int line, bool used_here, bool has_definition_here)
{
    try
    {
        int index = global_unused_find(p, kind, name, file, line);
        if (index < 0)
        {
            if (p->size >= p->capacity)
            {
                int new_capacity = p->capacity < 16 ? 16 : p->capacity * 2;
                void* _Owner new_data = realloc(p->data, ((size_t)new_capacity) * sizeof(struct global_unused_entry));
                if (new_data == NULL)
                {
                    throw; /* best effort, tracking is not load-bearing */
                }
                p->data = new_data; //lint 26 (realloc semantics)
                p->capacity = new_capacity;
            }

            char* _Owner new_name = strdup(name);
            char* _Owner new_file = strdup(file);
            if (new_name == NULL || new_file == NULL)
            {
                free(new_name);
                free(new_file);
                throw;
            }

            index = p->size;
            p->size++;

            struct global_unused_entry* p_new = &p->data[index]; //lint 33
            p_new->kind = kind;
            p_new->name = new_name;
            p_new->file = new_file;
            p_new->line = line;
            p_new->used = false;
            p_new->has_definition = false;
        }

        struct global_unused_entry* e = &p->data[index]; //lint 33

        if (used_here)
        {
            e->used = true;
        }

        if (has_definition_here)
        {
            /* keep the first place we saw the definition, that is the most useful location to show */
            if (!e->has_definition)
            {
                char* _Owner new_file = strdup(file);
                if (new_file == NULL)
                {
                    throw;
                }
                free(e->file);
                e->file = new_file;
                e->line = line;
            }
            e->has_definition = true;
        }
    }
    catch
    {
    }
}

void global_unused_functions_report(_Clear struct global_unused_list* p, const struct options* options, struct report* report)
{
    int reported_count = 0;
    const char* last_file = "";
    int last_line = 0;

    for (int i = 0; i < p->size; i++)
    {
        const struct global_unused_entry* e = &p->data[i]; //lint 33

        /*
            only report functions that are actually defined somewhere in this
            build and were never called in any file compiled in this run
        */
        if (!e->has_definition || e->used)
            continue;

        enum diagnostic_id w = W_UNUSED_EXTERN_FUNCTION;
        const char* fmt = "function '%s' is not used";
        if (e->kind == GLOBAL_UNUSED_MACRO)
        {
            w = W_UNUSED_MACRO;
            fmt = "macro '%s' is not used";
        }
        else if (e->kind == GLOBAL_UNUSED_ENUMERATOR)
        {
            w = W_UNUSED_ENUMERATOR;
            fmt = "enumerator '%s' is not used";
        }

        if (pos_diagnostic(w, options, report, e->file, e->line, 1, fmt, e->name))
        {
            reported_count++;
            last_file = e->file;
            last_line = e->line;
        }
    }

    if (reported_count > 0)
    {
        /* notes anchored at the last finding */
        pos_diagnostic(W_INFO,
            options,
            report,
            last_file,
            last_line,
            1,
            "only the files passed, and only the active code (#if), were checked");
        pos_diagnostic(W_INFO,
            options,
            report,
            last_file,
            last_line,
            1,
            "these items cannot be removed without further analysis");
    }

    global_unused_functions_clear(p);
}

/* [[maybe_unused]] on a function declaration opts it out of the unused reports (static and cross-file) */
static bool declaration_is_maybe_unused(const struct declaration* p)
{
    bool result = false;

    if (p->p_attribute_specifier_sequence &&
        (p->p_attribute_specifier_sequence->attributes_flags & STD_ATTRIBUTE_MAYBE_UNUSED))
    {
        result = true;
    }
    else if (p->declaration_specifiers &&
             (p->declaration_specifiers->attributes_flags & STD_ATTRIBUTE_MAYBE_UNUSED))
    {
        result = true;
    }
    else if (p->declaration_specifiers &&
             p->declaration_specifiers->p_attribute_specifier_sequence &&
             (p->declaration_specifiers->p_attribute_specifier_sequence->attributes_flags & STD_ATTRIBUTE_MAYBE_UNUSED))
    {
        result = true;
    }
    else if (p->init_declarator_list.head &&
             p->init_declarator_list.head->p_declarator &&
             type_is_maybe_unused(&p->init_declarator_list.head->p_declarator->object.type))
    {
        result = true;
    }
    else if (p->init_declarator_list.head &&
             p->init_declarator_list.head->p_declarator &&
             p->init_declarator_list.head->p_declarator->direct_declarator &&
             p->init_declarator_list.head->p_declarator->direct_declarator->p_attribute_specifier_sequence &&
             (p->init_declarator_list.head->p_declarator->direct_declarator->p_attribute_specifier_sequence->attributes_flags & STD_ATTRIBUTE_MAYBE_UNUSED))
    {
        result = true;
    }

    return result;
}

static void check_unused_declarators(struct parser_ctx* ctx, struct declaration_list* declaration_list)
{
    struct declaration* p = declaration_list->head;
    while (p)
    {
        const bool is_static =
            p->declaration_specifiers &&
            (p->declaration_specifiers->storage_class_specifier_flags & STORAGE_SPECIFIER_STATIC);

        if (is_static)
        {
            if (p->init_declarator_list.head &&
                p->init_declarator_list.head->p_declarator &&
                p->init_declarator_list.head->p_declarator->name_opt)
            {
                struct map_entry* p_entry = find_variables(ctx, p->init_declarator_list.head->p_declarator->name_opt->lexeme, NULL);
                if (p_entry && (p_entry->type == TAG_TYPE_DECLARATOR || p_entry->type == TAG_TYPE_INIT_DECLARATOR))
                {
                    /*
                    * Consider
                    * static void f();
                    * static void f(){}
                    * int main(){
                    * f();
                    * }
                    * num_uses if incremented only at the pointer returned by find_variables
                    */
                    struct declarator* p_declarator_local = NULL;
                    if (p_entry->type == TAG_TYPE_INIT_DECLARATOR)
                    {
                        assert(p_entry->data.p_init_declarator != NULL);
                        p_declarator_local = p_entry->data.p_init_declarator->p_declarator; //lint 33 assert line 15498
                    }
                    else
                    {
                        p_declarator_local = p_entry->data.p_declarator;
                    }

                    assert(p_declarator_local);

                    if (type_is_function(&p->init_declarator_list.head->p_declarator->object.type) &&
                        declarator_get_function_definition_const(p_declarator_local) == NULL) //lint 35 assert line 15506
                    {
                        diagnostic(W_STATIC_FUNCTION_NOT_DEFINED,
                            ctx,
                            p->init_declarator_list.head->p_declarator->name_opt,
                            NULL,
                            "static function '%s' declared but not defined",
                            p->init_declarator_list.head->p_declarator->name_opt->lexeme);
                    }

                    int num_uses = p_declarator_local->num_uses; //lint 33 assert line 15506
                    if (num_uses == 0 && !declaration_is_maybe_unused(p))
                    {
                        if (type_is_function(&p->init_declarator_list.head->p_declarator->object.type))
                        {
                            diagnostic(W_UNUSED_FUNCTION,
                                ctx,
                                p->init_declarator_list.head->p_declarator->name_opt,
                                NULL,
                                "static function '%s' not used",
                                p->init_declarator_list.head->p_declarator->name_opt->lexeme);
                        }
                        else
                        {
                            diagnostic(W_UNUSED_VARIABLE,
                                ctx,
                                p->init_declarator_list.head->p_declarator->name_opt,
                                NULL,
                                "variable '%s' is not used",
                                p->init_declarator_list.head->p_declarator->name_opt->lexeme);
                        }
                    }
                }
            }
        }
        else if (ctx->options.p_unused_functions &&
                 p->init_declarator_list.head &&
                 p->init_declarator_list.head->p_declarator &&
                 p->init_declarator_list.head->p_declarator->name_opt &&
                 strcmp(p->init_declarator_list.head->p_declarator->name_opt->lexeme, "main") != 0 &&
                 type_is_function(&p->init_declarator_list.head->p_declarator->object.type))
        {
            const struct token* name_token = p->init_declarator_list.head->p_declarator->name_opt;
            assert(name_token != NULL); /* checked in the condition above */

            struct map_entry* p_entry = find_variables(ctx, name_token->lexeme, NULL);
            struct declarator* p_declarator_local = NULL;
            if (p_entry && p_entry->type == TAG_TYPE_INIT_DECLARATOR)
            {
                assert(p_entry->data.p_init_declarator != NULL);
                p_declarator_local = p_entry->data.p_init_declarator->p_declarator; //lint 33 assert line 15558
            }
            else if (p_entry && p_entry->type == TAG_TYPE_DECLARATOR)
            {
                p_declarator_local = p_entry->data.p_declarator;
            }

            if (p_declarator_local)
            {
                /* [[maybe_unused]] opts the function out, as for static functions */
                const bool used_here =
                    p_declarator_local->num_uses > 0 ||
                    declaration_is_maybe_unused(p);

                /*
                    the definition's name token when the body is in this file
                    (level 0 excludes headers), otherwise this declaration's
                */
                const struct token* location_token = name_token;
                bool has_definition_here = false;

                const struct declarator* p_definition = declarator_get_function_definition_const(p_declarator_local);
                if (p_definition != NULL &&
                    p_definition->name_opt != NULL &&
                    p_definition->name_opt->level == 0)
                {
                    has_definition_here = true;
                    location_token = p_definition->name_opt;
                }

                const char* file = "";
                if (location_token->token_origin != NULL)
                {
                    file = location_token->token_origin->lexeme;
                }

                global_unused_register(ctx->options.p_unused_functions, GLOBAL_UNUSED_FUNCTION, name_token->lexeme, file, location_token->line, used_here, has_definition_here);
            }
        }
        p = p->next;
    }
}

/* -unused-extern-report: the file scope enumerators of this file */
static void register_unused_enumerators(const struct parser_ctx* ctx, struct global_unused_list* p)
{
    const struct scope* p_file_scope = ctx->scopes.head;
    if (p_file_scope == NULL || p_file_scope->variables.table == NULL)
        return;

    const struct hash_map* map = &p_file_scope->variables;
    for (int i = 0; i < map->capacity; i++)
    {
        for (const struct map_entry* pentry = map->table[i]; pentry != NULL; pentry = pentry->next)
        {
            if (pentry->type != TAG_TYPE_ENUMERATOR || pentry->data.p_enumerator == NULL)
                continue;

            const struct enumerator* p_enumerator = pentry->data.p_enumerator;
            const struct token* p_name = p_enumerator->token;
            if (p_name->token_origin == NULL)
                continue;

            const char* file = p_name->token_origin->lexeme;
            if (!is_file_under_project_folder(p, file))
                continue; /* never reported, so not kept */

            global_unused_register(p, GLOBAL_UNUSED_ENUMERATOR, p_name->lexeme, file, p_name->line,
                p_enumerator->used, true);
        }
    }
}

struct declaration* _Owner external_declaration(struct parser_ctx* ctx)
{
    /*
    * function_definition
    * declaration
    */
    ctx->vm_dim_id = 0; /* reset vm dim generator ids */
    return function_definition_or_declaration(ctx);
}

struct declaration_list translation_unit(struct parser_ctx* ctx, bool* berror)
{
    *berror = false;
    struct declaration_list declaration_list = { 0 };
    /*
    * translation_unit:
    * external_declaration
    * translation_unit external_declaration
    */
    try
    {
        while (ctx->current != NULL)
        {
            if (ctx->current->type == TK_KEYWORD__ASM)
            {
                // TODO
                /*
                * __asm__(".globl my_symbol\nmy_symbol:");
                */
                struct asm_statement* _Owner p3 = gcc_asm(ctx, true);
                asm_statement_delete(p3);
            }

            struct declaration* _Owner p = external_declaration(ctx);
            if (p == NULL)
                throw;
            if (ctx->options.find_definition_name[0] != '\0')
                find_definition_by_name(ctx, p);

            if (ctx->find_definition_is_declaration &&
                p->function_body &&
                p->init_declarator_list.head &&
                p->init_declarator_list.head->p_declarator->name_opt == ctx->p_find_definition)
            {
                ctx->find_definition_is_declaration = false;
            }

            declaration_list_add(&declaration_list, p);

            if (options_is_find_request(&ctx->options) &&
                (ctx->p_find_definition != NULL || find_definition_passed_cursor(ctx)))
            {
                break;
            }

            /* -complete: the cursor was not in an expression */
            if (ctx->options.request == REQUEST_COMPLETE && find_definition_passed_cursor(ctx))
                break;
        }

        /* what no declaration reported (e.g. a type name in sizeof): _Opt is accepted only on a parameter */
        report_misplaced_opt(ctx, ctx->p_input_list->head);

        /* -find-definition reports nothing else, so these end-of-file checks are not needed */
        if (!options_is_find_request(&ctx->options))
            check_unused_declarators(ctx, &declaration_list);

        if (ctx->options.p_unused_functions)
            register_unused_enumerators(ctx, ctx->options.p_unused_functions);

        // check that all enums that have objects are defined
        struct block_item* decl = options_is_find_request(&ctx->options) ? NULL : ctx->used_incomplete_enums.head;
        while (decl)
        {
            const struct enum_specifier* declared_enum =
                decl->declarator ? decl->declarator->object.type.enum_specifier : NULL;

            if (declared_enum != NULL &&
                get_enum_specifier_definition(declared_enum) == NULL)
            {
                diagnostic(C_ERROR_STRUCT_IS_INCOMPLETE, ctx, declared_enum->first_token, NULL, "enum type is incomplete");
            }
            decl = decl->next;
        }
    }
    catch
    {
        *berror = true;
    }

    find_definition_report(ctx);

    diagnostic_queue_flush(&ctx->diagnostic_queue, ctx);

    if (ctx->p_report->error_count == 0 && ctx->options.flow_analysis && !ctx->options.format && !options_is_report_mode(&ctx->options))
    {
        struct flow_ctx ctx4 = { .ctx = ctx };
        struct declaration* it = declaration_list.head;
        while (it)
        {
            struct diagnostic before_function_diagnostics = ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index];
            flow_start_visit_declaration(&ctx4, it);

            /* visiting the function again; restore the same diagnostic state */
            ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index] = before_function_diagnostics;
            it = it->next;
            diagnostic_queue_flush(&ctx->diagnostic_queue, ctx);
        }
        flow_visit_ctx_destroy(&ctx4);
    }

    return declaration_list;
}

struct label_list_item* label_list_find(struct label_list* list, const char* label_name)
{
    struct label_list_item* item = list->head;
    while (item)
    {
        if (item->p_defined && strcmp(item->p_defined->lexeme, label_name) == 0)
        {
            return item;
        }
        else if (item->p_last_usage && strcmp(item->p_last_usage->lexeme, label_name) == 0)
        {
            return item;
        }

        item = item->next;
    }
    return NULL;
}

void label_list_swap(struct label_list* a, struct label_list* b)
{
    struct label_list temp = *a;
    *a = *b;
    *b = temp;
}

void label_list_destroy(_Dtor struct label_list* list)
{
    struct label_list_item* _Owner item = list->head;
    while (item)
    {
        struct label_list_item* _Owner next = item->next;
        item->next = NULL;
        free(item);
        item = next;
    }
}

void label_list_clear(_Clear struct label_list* list)
{
    label_list_destroy(list);
    list->head = NULL;
    list->tail = NULL;
}

void label_list_push(struct label_list* list, struct label_list_item* _Owner pitem)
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

void check_labels(struct parser_ctx* ctx)
{
    struct label_list_item* item = ctx->label_list.head;
    while (item)
    {
        if (item->p_defined == NULL && item->p_last_usage != NULL)
        {
            diagnostic(C_ERROR_LABEL_NOT_DEFINED, ctx, item->p_last_usage, NULL, "label '%s' used but not defined", item->p_last_usage->lexeme);
        }
        else if (item->p_defined != NULL && item->p_last_usage == NULL)
        {
            diagnostic(W_UNUSED_LABEL, ctx, item->p_defined, NULL, "label '%s' defined but not used", item->p_defined->lexeme);
        }
        item = item->next;
    }
}

struct compound_statement* _Owner function_body(struct parser_ctx* ctx)
{

    /*
    * Used to give an unique index (inside the function)
    * for try-catch blocks
    */

    struct try_statement* p_current_try_statement_opt = ctx->p_current_try_statement_opt;
    ctx->p_current_try_statement_opt = NULL;

    int label_id = ctx->label_id;
    ctx->label_id = 0; /* reset */

    const struct defer_statement* p_current_defer_statement_opt = ctx->p_current_defer_statement_opt;
    ctx->p_current_defer_statement_opt = NULL;

    struct selection_statement* p_current_switch_statement = ctx->p_current_switch_statement;
    ctx->p_current_switch_statement = NULL;

    /* break/continue cannot leave a local function (N3884) */
    const struct iteration_statement* p_current_iteration_statement = ctx->p_current_iteration_statement;
    ctx->p_current_iteration_statement = NULL;

    struct label_list label_list = { 0 };
    label_list_swap(&label_list, &ctx->label_list);

    struct compound_statement* _Owner p_compound_statement = compound_statement(ctx, true);
    if (p_compound_statement)
    {
        check_labels(ctx);

        if (p_compound_statement->lint_token)
        {
            check_dianostic_suppression_after(ctx, p_compound_statement->lint_token);
        }
    }

    label_list_swap(&label_list, &ctx->label_list);

    ctx->label_id = label_id;
    ctx->p_current_try_statement_opt = p_current_try_statement_opt;
    ctx->p_current_defer_statement_opt = p_current_defer_statement_opt;
    ctx->p_current_switch_statement = p_current_switch_statement;
    ctx->p_current_iteration_statement = p_current_iteration_statement;

    label_list_destroy(&label_list);
    return p_compound_statement;
}

struct declaration_list parse(struct parser_ctx* ctx, struct token_list* list, struct scope* _Opt p_file_scope_out, bool* berror)
{
    *berror = false;

    struct declaration_list l = { 0 };
    struct scope file_scope = { 0 };

    try
    {
        scope_list_push(&ctx->scopes, &file_scope);

        bool local_error = false;
        assert(ctx->p_input_list == list);
        ctx->current = list->head;
        parser_skip_blanks(ctx, NULL);

        l = translation_unit(ctx, &local_error);
        if (local_error)
            throw;
    }
    catch
    {
        *berror = true;
    }

    if (p_file_scope_out)
    {
        scope_swap(p_file_scope_out, &file_scope);
    }

    scope_destroy(&file_scope);
    return l;
}

struct ast get_ast(const struct options* options,
    const char* filename,
    const char* source,
    struct report* report)
{
    struct ast ast = { 0 };
    struct tokenizer_ctx tctx = { 0 };

    struct token_list list = tokenizer(&tctx, source, filename, 0, TK_FLAG_NONE);

    struct preprocessor_ctx prectx = { 0 };

    struct parser_ctx ctx = { .p_input_list = &ast.token_list };
    ctx.p_report = report;

    try
    {
        prectx.options = *(struct options*)options; /* shares the options strings */
        prectx.macros.capacity = 5000;

        add_standard_macros(&prectx, &options->platform);

#ifdef __EMSCRIPTEN__
        /* we mock web version to include from c */
        include_dir_add(&prectx.include_dir, "c:/");
#endif

        ast.token_list = preprocessor(&prectx, &list, 0);
        if (prectx.n_errors != 0)
            throw;

        ctx.options = *(struct options*)options; /* shares the options strings */

        bool berror = false;
        ast.declaration_list = parse(&ctx, &ast.token_list, &ast.file_scope, &berror);
        if (berror)
            throw;
    }
    catch
    {
    }
    parser_ctx_destroy(&ctx);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&prectx);

    return ast;
}

int fill_preprocessor_options(int argc, const char* const* argv, struct preprocessor_ctx* prectx);

void ast_destroy(_Dtor struct ast* ast)
{
    scope_destroy(&ast->file_scope);
    token_list_destroy(&ast->token_list);
    declaration_list_destroy(&ast->declaration_list);
}

static bool is_all_upper(const char* text)
{
    const char* p = text;
    while (*p)
    {
        if (*p != toupper(*p))
        {
            return false;
        }
        p++;
    }
    return true;
}

static bool is_snake_case(const char* text)
{
    if (!(*text >= 'a' && *text <= 'z'))
    {
        return false;
    }

    while (*text)
    {
        if ((*text >= 'a' && *text <= 'z') ||
            *text == '_' ||
            (*text >= '0' && *text <= '9'))

        {
            // ok
        }
        else
            return false;
        text++;
    }

    return true;
}

static bool is_camel_case(const char* text)
{
    if (!(*text >= 'a' && *text <= 'z'))
    {
        return false;
    }

    while (*text)
    {
        if ((*text >= 'a' && *text <= 'z') ||
            (*text >= 'A' && *text <= 'Z') ||
            (*text >= '0' && *text <= '9'))
        {
            // ok
        }
        else
            return false;
        text++;
    }

    return true;
}

static bool is_pascal_case(const char* text)
{
    if (!(text[0] >= 'A' && text[0] <= 'Z'))
    {
        /* first letter uppepr case */
        return false;
    }

    while (*text)
    {
        if ((*text >= 'a' && *text <= 'z') ||
            (*text >= 'A' && *text <= 'Z') ||
            (*text >= '0' && *text <= '9'))
        {
            // ok
        }
        else
            return false;
        text++;
    }

    return true;
}

static void check_case_style(const struct parser_ctx* ctx, enum case_style s, const struct token* token, const char* thing)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    if (s == CASE_SNAKE)
    {
        if (!is_snake_case(token->lexeme))
        {
            diagnostic(W_STYLE, ctx, token, NULL, "use snake_case for %s", thing);
        }
    }
    else if (s == CASE_PASCALCASE)
    {
        if (!is_pascal_case(token->lexeme))
        {
            diagnostic(W_STYLE, ctx, token, NULL, "use PascalCase for %s", thing);
        }
    }
    else if (s == CASE_CAMELCASE)
    {
        if (!is_camel_case(token->lexeme))
        {
            diagnostic(W_STYLE, ctx, token, NULL, "use camelCase for %s", thing);
        }
    }
    else if (s == CASE_UPPERCASE)
    {
        if (!is_all_upper(token->lexeme))
        {
            diagnostic(W_STYLE, ctx, token, NULL, "use UPPERCASE for %s", thing);
        }
    }
}

/*
* This naming conventions are not ready yet...
* but not dificult to implement.maybe options to choose style
*/
void naming_convention_struct_tag(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.struct_name_case, token, "struct/union");
}

void naming_convention_enum_tag(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.enum_name_case, token, "enum");
}

void naming_convention_function(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }
    if (strcmp(token->lexeme, "main") == 0)
        return;

    check_case_style(ctx, ctx->options.style.function_name_case, token, "function");
}

void naming_convention_global_var(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }
    check_case_style(ctx, ctx->options.style.global_name_case, token, "global variable");
}

void naming_convention_local_var(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.local_name_case, token, "local");
}

void naming_convention_enumerator(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.enumerator_name_case, token, "enumerator");
}

void naming_convention_struct_member(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.member_name_case, token, "member");
}

void naming_convention_parameter(const struct parser_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    check_case_style(ctx, ctx->options.style.parameter_name_case, token, "parameter");
}

static struct object* find_first_subobject_old(struct object* p_object, struct type* p_type_out, bool* sub_object_of_union)
{
    p_object = (struct object*)object_get_referenced(p_object);

    if (p_object->members.head == NULL)
    {
        *sub_object_of_union = false;

        struct type t = type_dup(&p_object->type);
        type_swap(&t, p_type_out);
        type_destroy(&t);

        return p_object; // tODO
    }

    *sub_object_of_union = type_is_union(&p_object->type);
    struct type t = type_dup(&p_object->members.head->type);
    type_swap(&t, p_type_out);
    type_destroy(&t);

    return p_object->members.head; // tODO
}

/* unnamed bit-fields are not initialized (6.7.11): the initializer goes to the next member */
static bool object_is_unnamed_bitfield(const struct object* p_object)
{
    return type_is_bitfield(&p_object->type) &&
        (p_object->member_designator == NULL || p_object->member_designator[0] == '\0');
}

static struct object* find_next_subobject_old(struct object* _Opt it, struct type* p_type_out, bool* sub_object_of_union);

static struct object* find_first_subobject(struct object* p_object, struct type* p_type_out, bool* sub_object_of_union)
{
    struct object* p = find_first_subobject_old(p_object, p_type_out, sub_object_of_union);
    while (p && object_is_unnamed_bitfield(p))
        p = find_next_subobject_old(p, p_type_out, sub_object_of_union);
    return p;
}

static struct object* find_last_suboject_of_suboject_old(struct type* p_type_not_used, struct object* p_object, struct type* p_type_out)
{
    p_object = (struct object*)object_get_referenced(p_object);

    if (p_object->members.head == NULL)
    {
        struct type t = type_dup(&p_object->type);
        type_swap(&t, p_type_out);
        type_destroy(&t);
        return p_object; // tODO
    }

    struct object* it = p_object->members.head;
    while (it->next)
        it = it->next;

    return find_last_suboject_of_suboject_old(p_type_not_used, it, p_type_out);
}

static struct object* find_last_suboject_of_suboject(struct type* p_type_not_used, struct object* p_object, struct type* p_type_out)
{
    return find_last_suboject_of_suboject_old(p_type_not_used, p_object, p_type_out);
}

static struct object* find_next_subobject_old(
    struct object* _Opt it,
    struct type* p_type_out,
    bool* sub_object_of_union)
{
    type_clear(p_type_out);

    if (it == NULL)
        return NULL;

    if (it->members.head)
    {
        *sub_object_of_union = type_is_union(&it->type);

        it = it->members.head;

        struct type t = type_dup(&it->type);
        type_swap(&t, p_type_out);
        type_destroy(&t);

        return it;
    }

    for (;;)
    {
        if (it == NULL)
            break;

        struct object* next = it->next;

        if (next != NULL)
        {
            if (it->parent)
                *sub_object_of_union = type_is_union(&it->parent->type);
            it = next;
            break;
        }

        it = it->parent;
    }

    if (it != NULL)
    {
        struct type t = type_dup(&it->type);
        type_swap(&t, p_type_out);
        type_destroy(&t);
    }

    return it;
}

static struct object* find_next_subobject(
    struct object* _Opt it,
    struct type* p_type_out,
    bool* sub_object_of_union)
{
    struct object* p = find_next_subobject_old(
        it,
        p_type_out,
        sub_object_of_union);
    while (p && object_is_unnamed_bitfield(p))
        p = find_next_subobject_old(p, p_type_out, sub_object_of_union);
    return p;
}

struct find_object_result
{
    struct object* object;
    struct type type;
};

static struct object* find_designated_subobject(struct parser_ctx* ctx,
    const struct type* p_current_object_type,
    struct object* current_object,
    const struct designator* p_designator,
    bool is_constant,
    struct type* p_type_out2,
    bool not_error,
    const struct platform* target)
{
    try
    {
        if (type_is_struct_or_union(p_current_object_type))
        {
            assert(p_current_object_type->struct_or_union_specifier);

            struct struct_or_union_specifier* p_struct_or_union_specifier =
                get_complete_struct_or_union_specifier(p_current_object_type->struct_or_union_specifier); //lint 35 assert line 16325

            if (p_struct_or_union_specifier == NULL)
            {
                throw;
            }

            struct member_declaration* p_member_declaration =
                p_struct_or_union_specifier->member_declaration_list.head;

            struct member_declarator* p_member_declarator = NULL;

            if (p_designator->token == NULL)
            {
                /* `struct S s = { [0] = 1 };` */
                diagnostic(C_ERROR_ARRAY_DESIGNATOR_IN_NON_ARRAY,
                    ctx,
                    p_designator->constant_expression_opt ? p_designator->constant_expression_opt->first_token : NULL,
                    NULL,
                    "array designator in a struct or union initializer");
                throw;
            }

            const struct token* p_designator_token = p_designator->token;
            const char* name = p_designator_token->lexeme;
            struct object* p_member_object = current_object->members.head;
            while (p_member_declaration)
            {
                if (p_member_declaration->member_declarator_list_opt)
                {
                    p_member_declarator = p_member_declaration->member_declarator_list_opt->head;

                    while (p_member_declarator)
                    {
                        if (p_member_object == NULL)
                        {
                            // BUG
                            break;
                        }
                        if (p_member_declarator->declarator)
                        {
                            if (p_member_declarator->declarator->name_opt &&
                                strcmp(p_member_declarator->declarator->name_opt->lexeme, name) == 0)
                            {
                                rename_record(&ctx->options, p_designator_token, p_member_declarator->declarator->name_opt);
                                if (find_definition_is_cursor(ctx, p_designator_token))
                                {
                                    find_definition_set(ctx, p_member_declarator->declarator->name_opt);
                                }

                                if (p_designator->next != NULL)
                                    return find_designated_subobject(ctx, &p_member_declarator->declarator->object.type, p_member_object, p_designator->next, is_constant, p_type_out2, false, &ctx->options.platform);
                                else
                                {
                                    struct type t = type_dup(&p_member_declarator->declarator->object.type);
                                    type_swap(&t, p_type_out2);
                                    type_destroy(&t);

                                    return p_member_object;
                                }
                            }
                        }
                        p_member_object = p_member_object->next;
                        p_member_declarator = p_member_declarator->next;
                    }
                }
                else if (p_member_declaration->specifier_qualifier_list)
                {
                    if (p_member_object == NULL)
                    {
                        // BUG
                        break;
                    }

                    if (p_member_declaration->specifier_qualifier_list->struct_or_union_specifier)
                    {
                        struct struct_or_union_specifier* p_complete =
                            get_complete_struct_or_union_specifier(p_member_declaration->specifier_qualifier_list->struct_or_union_specifier);

                        if (p_complete)
                        {
                            struct type t = { 0 };
                            t.category = TYPE_CATEGORY_ITSELF;
                            t.struct_or_union_specifier = p_complete;
                            t.type_specifier_flags = TYPE_SPECIFIER_STRUCT_OR_UNION;

                            struct object* p = find_designated_subobject(ctx,
                                &t,
                                p_member_object,
                                p_designator,
                                is_constant,
                                p_type_out2,
                                true, &ctx->options.platform);
                            if (p)
                            {
                                type_destroy(&t);
                                return p;
                            }
                            p_member_object = p_member_object->next;
                            type_destroy(&t);
                        }
                    }
                }
                else
                {
                    // static_assert pragma...
                }
                p_member_declaration = p_member_declaration->next;
            }

            if (!not_error)
            {
                diagnostic(
                    C_ERROR_STRUCT_MEMBER_NOT_FOUND,
                    ctx,
                    p_designator->token,
                    NULL,
                    "member '%s' not found in '%s %s'", name, p_struct_or_union_specifier->first_token->lexeme, p_struct_or_union_specifier->tag_name);
            }
            return NULL;
        }
        else if (type_is_array(p_current_object_type))
        {
            const bool compute_array_size = p_current_object_type->p_array_num_elements_expression == NULL;
            long long index = -1;
            long long max_index = -1;
            struct type array_item_type = get_array_item_type(p_current_object_type);

            struct object* member_obj = current_object->members.head;

            if (p_designator->constant_expression_opt)
            {
                index = object_to_signed_long_long(&p_designator->constant_expression_opt->object);

                if (index > max_index)
                {
                    max_index = index;
                    if (compute_array_size)
                    {
                        member_obj = object_extend_array_to_index(&array_item_type, current_object, (size_t)max_index, is_constant, target);
                    }
                }

                member_obj = object_get_member(current_object, (size_t)index);
                if (member_obj == NULL)
                {
                    if (index < 0)
                    {
                        diagnostic(
                            C_ERROR_STRUCT_MEMBER_NOT_FOUND,
                            ctx,
                            p_designator->constant_expression_opt->first_token,
                            NULL,
                            "array designator value '%d' is negative", index);
                    }
                    else if (index > (int)p_current_object_type->array_num_elements)
                    {
                        diagnostic(
                            C_ERROR_STRUCT_MEMBER_NOT_FOUND,
                            ctx,
                            p_designator->constant_expression_opt->first_token,
                            NULL,
                            "array index '%d' in initializer exceeds array bounds", index);
                    }

                    type_destroy(&array_item_type);
                    return NULL;
                }

                if (p_designator->next != NULL)
                {
                    struct object* p =
                        find_designated_subobject(ctx, &array_item_type, member_obj, p_designator->next, is_constant, p_type_out2, false, &ctx->options.platform);

                    type_destroy(&array_item_type);
                    return p;
                }
                else
                {
                    type_swap(p_type_out2, &array_item_type);
                    type_destroy(&array_item_type);
                }

                return member_obj;
            }
            else
            {
                // oops
            }
            type_destroy(&array_item_type);
        }
    }
    catch
    {

    }
    return NULL;
}

int initializer_init_new(struct parser_ctx* ctx,
    struct type* p_type, /* in (in/out for arrays []) */
    struct object* object, /* in (in/out for arrays []) */
    struct initializer* initializer, /* rtocar para initializer item?? */
    bool is_constant,
    bool requires_constant_initialization);

static const struct initializer_list_item* find_innner_initializer_list_item_const(const struct braced_initializer* braced_initializer)
{
    assert(braced_initializer->initializer_list);

    const struct initializer_list_item* p_initializer_list_item = braced_initializer->initializer_list->head; //lint 33 assert line 16536

    while (p_initializer_list_item &&
            p_initializer_list_item->initializer->braced_initializer)
    {
        // int i = {{1}};
        p_initializer_list_item = p_initializer_list_item->initializer->braced_initializer->initializer_list ?
            p_initializer_list_item->initializer->braced_initializer->initializer_list->head : NULL;

        if (p_initializer_list_item == NULL)
        {
            assert(false);
            return NULL;
        }

        if (p_initializer_list_item->next == NULL)
            return p_initializer_list_item;

        p_initializer_list_item = p_initializer_list_item->next;
    }

    return p_initializer_list_item;
}

static bool is_zero_braced_initializer(const struct braced_initializer* braced_initializer,
    const struct initializer_list_item* p_initializer_list_item)
{
    return p_initializer_list_item->designation == NULL &&
        braced_initializer->initializer_list != NULL &&
        braced_initializer->initializer_list->head == p_initializer_list_item &&
        p_initializer_list_item->next == NULL &&
        p_initializer_list_item->initializer->assignment_expression &&
        p_initializer_list_item->initializer->assignment_expression->expression_type == EXPR_PRIMARY_NUMBER &&
        object_is_zero(&p_initializer_list_item->initializer->assignment_expression->object);
}

NODISCARD
static int braced_initializer_new(struct parser_ctx* ctx,
    struct type* p_current_object_type,
    struct object* current_object,
    const struct braced_initializer* braced_initializer,
    bool is_constant,
    bool requires_constant_initialization)
{
    try
    {
        if (braced_initializer->initializer_list == NULL)
        {
            object_default_initialization(current_object, is_constant);
            return 0;
        }

        if (!type_is_union(p_current_object_type))
        {
            object_default_initialization(current_object, is_constant);
        }

        if (type_is_scalar(p_current_object_type))
        {
            const struct initializer_list_item* p_initializer_list_item =
                find_innner_initializer_list_item_const(braced_initializer);

            if (p_initializer_list_item == NULL)
            {
                return 0;
            }

            if (p_initializer_list_item->initializer->assignment_expression != NULL)
            {
                /*
                    `T x = { expr };` is still an initialization of x, so it gets
                    the same checks as `T x = expr;` -- which the braced form
                    used to skip entirely (object_set does not type-check).
                    e.g. `char* s = {""};` under -const-literal.
                    `T x = {0};` is the idiomatic zero-initializer though, so it
                    is exempt just like the aggregate-member case below.
                */
                if (!is_zero_braced_initializer(braced_initializer, p_initializer_list_item))
                {
                    check_assigment(ctx,
                        p_current_object_type,
                        p_initializer_list_item->initializer->assignment_expression,
                        ASSIGMENT_TYPE_INIT);
                }

                if (object_set(ctx,
                    current_object, p_initializer_list_item->initializer->assignment_expression,
                    &p_initializer_list_item->initializer->assignment_expression->object,
                    is_constant,
                    requires_constant_initialization) != 0)
                {
                    throw;
                }
            }

            p_initializer_list_item = p_initializer_list_item->next;

            if (p_initializer_list_item != NULL)
            {
                diagnostic(W_TO_MANY_INITIALIZERS,
                    ctx,
                    p_initializer_list_item->initializer->first_token,
                    NULL,
                    "excess elements in initializer");
            }
            return 0;
        }

        // TODO Array char

        struct object* const parent_copy = current_object->parent;
        current_object->parent = NULL; // to be only here
        struct object* const next_copy = current_object->next;
        current_object->next = NULL; //lint 26
        // once this object's own subobjects are exhausted)
        const struct initializer_list_item* p_initializer_list_item = braced_initializer->initializer_list->head;
        ptrdiff_t array_to_expand_index = -1;
        ptrdiff_t array_to_expand_max_index = -1;
        bool compute_array_size = false;
        struct type array_item_type = { 0 };
        if (type_is_array(p_current_object_type))
        {
            array_item_type = get_array_item_type(p_current_object_type);
            compute_array_size = p_current_object_type->p_array_num_elements_expression == NULL;
            if (type_is_char(&array_item_type))
            {
                const struct initializer_list_item* p_initializer_list_item2 = find_innner_initializer_list_item_const(braced_initializer);
                if (p_initializer_list_item2 == NULL)
                {
                    type_destroy(&array_item_type);
                    return 0;
                }
                if (p_initializer_list_item2->initializer->assignment_expression != NULL)
                {
                    if (p_initializer_list_item2->initializer->assignment_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
                    {
                        size_t num_of_elements =
                            p_initializer_list_item2->initializer->assignment_expression->object.type.array_num_elements;

                        if (compute_array_size)
                        {
                            object_extend_array_to_index(&array_item_type, current_object, num_of_elements - 1, is_constant, &ctx->options.platform);
                        }

                        if (object_set(ctx,
                            current_object,
                            p_initializer_list_item2->initializer->assignment_expression,
                            &p_initializer_list_item2->initializer->assignment_expression->object,
                            is_constant,
                            requires_constant_initialization) != 0)
                        {
                            type_destroy(&array_item_type);
                            throw;
                        }
                        // current_object->type2.num_of_elements = num_of_elements;
                        if (compute_array_size)
                        {
                            p_current_object_type->array_num_elements = num_of_elements;
                        }
                        else
                        {
                            if (num_of_elements > p_current_object_type->array_num_elements)
                            {
                                diagnostic(W_ARRAY_SIZE, ctx,
                                    p_initializer_list_item2->initializer->assignment_expression->first_token,
                                    NULL,
                                    "initializer-string for char array is too long");
                            }
                        }

                        // printf("\n");
                        // object_print_to_debug(current_object);
                        type_destroy(&array_item_type);
                        return 0;
                    }
                }
            }
        }

        struct object* p_subobject = NULL;

        for (;;)
        {
            bool is_subobject_of_union = false;
            struct type subobject_type = { 0 };

            if (p_initializer_list_item == NULL)
            {
                break;
            }

            if (p_initializer_list_item->designation &&
                p_initializer_list_item->designation->designator_list->head != NULL)
            {
                const struct designator* p_first_designator = p_initializer_list_item->designation->designator_list->head;

                if (compute_array_size && p_first_designator->constant_expression_opt != NULL)
                {
                    array_to_expand_index = (ptrdiff_t)object_to_signed_long_long(&p_first_designator->constant_expression_opt->object);

                    if (array_to_expand_index > array_to_expand_max_index)
                        array_to_expand_max_index = array_to_expand_index;

                    object_extend_array_to_index(&array_item_type, current_object, array_to_expand_max_index, is_constant, &ctx->options.platform);
                }
                is_subobject_of_union = type_is_union(&subobject_type);
                p_subobject = find_designated_subobject(ctx, p_current_object_type, current_object, p_first_designator, is_constant, &subobject_type, false, &ctx->options.platform);
                if (p_subobject == NULL)
                {
                    // already have the error, need not say that it was not consumed
                    p_initializer_list_item = p_initializer_list_item->next;
                    type_destroy(&subobject_type);
                    break;
                }
            }
            else
            {
                if (compute_array_size)
                {

                    struct object* po = find_next_subobject(p_subobject, &subobject_type, &is_subobject_of_union);
                    if (po == NULL)
                    {
                        array_to_expand_index++;
                        if (array_to_expand_index > array_to_expand_max_index)
                            array_to_expand_max_index = array_to_expand_index;

                        object_extend_array_to_index(&array_item_type, current_object, array_to_expand_max_index, is_constant, &ctx->options.platform);
                    }
                }

                if (p_subobject == NULL)
                {

                    p_subobject = find_first_subobject(current_object, &subobject_type, &is_subobject_of_union);
                }
                else
                {
                    p_subobject = find_next_subobject(p_subobject, &subobject_type, &is_subobject_of_union);
                }
            }

            if (p_subobject == NULL)
            {
                type_destroy(&subobject_type);
                break;
            }

            if (p_initializer_list_item->initializer->braced_initializer)
            {
                if (braced_initializer_new(ctx,
                    &subobject_type,
                    p_subobject,
                    p_initializer_list_item->initializer->braced_initializer,
                    is_constant,
                    requires_constant_initialization) != 0)
                {
                    type_destroy(&array_item_type);
                    type_destroy(&subobject_type);
                    throw;
                }

                struct type t = { 0 };

                is_subobject_of_union = type_is_union(&subobject_type);
                p_subobject = find_last_suboject_of_suboject(&subobject_type, p_subobject, &t);
                type_swap(&t, &subobject_type);
                type_destroy(&t);
            }
            else if (p_initializer_list_item->initializer->assignment_expression)
            {
                bool entire_object_initialized = false;

                {
                    /*
                       Brace elision (6.7.11): the expression initializes the
                       first scalar inside the subobject, going down through
                       arrays and structs in any order:

                       struct M { int b; char s[4]; };
                       struct X { int a[2]; struct M m[2]; };
                       struct X x = { 1, 2, 3, "abc", 4 };

                       It stops at a struct when the expression is a struct
                       (struct X b = { other_struct }) and at an array of
                       characters reached with a string literal, also a wide
                       or UTF one (wchar_t str[5][64] = { L"a", L"b" }). An
                       array of pointers is not one: in
                       "const char* names[2][2] = { "a", "b", "c", "d" }" each
                       literal initializes a pointer.
                    */
                    const struct expression* const p_init_expression =
                        p_initializer_list_item->initializer->assignment_expression;

                    while (p_subobject != NULL)
                    {
                        if (type_is_array(&subobject_type))
                        {
                            if (p_init_expression->expression_type == EXPR_PRIMARY_STRING_LITERAL)
                            {
                                struct type item_type = get_array_item_type(&subobject_type);
                                const bool is_array_of_characters = type_is_integer(&item_type);
                                type_destroy(&item_type);

                                if (is_array_of_characters)
                                {
                                    entire_object_initialized = true;
                                    break;
                                }
                            }
                        }
                        else if (type_is_struct_or_union(&subobject_type))
                        {
                            if (type_is_struct_or_union(&p_init_expression->object.type))
                            {
                                // mesmo tipo
                                entire_object_initialized = true;
                                break;
                            }
                        }
                        else
                        {
                            break; /* scalar */
                        }

                        p_subobject = find_next_subobject(p_subobject, &subobject_type, &is_subobject_of_union);
                    }
                }

                if (p_subobject == NULL)
                {
                    type_destroy(&array_item_type);
                    type_destroy(&subobject_type);
                    throw;
                }

                /*
                    Same for each member/element initialized by an expression:
                    `struct { char* s; } x = {""};` must report the discarded
                    const that `struct { char* s; } x; x.s = "";` reports.
                */
                if (!is_zero_braced_initializer(braced_initializer, p_initializer_list_item))
                {
                    /*
                        `T x = {0};` is the idiomatic way to zero-initialize an
                        entire aggregate; the literal 0 lands on the first
                        subobject only incidentally, so it should not be judged
                        as if the user wrote `first_member = 0` by hand.
                    */
                    check_assigment(ctx,
                        &subobject_type,
                        p_initializer_list_item->initializer->assignment_expression,
                        ASSIGMENT_TYPE_INIT);
                }

                if (object_set(ctx,
                    p_subobject,
                    p_initializer_list_item->initializer->assignment_expression,
                    &p_initializer_list_item->initializer->assignment_expression->object,
                    is_constant,
                    requires_constant_initialization) != 0)
                {
                    type_destroy(&array_item_type);
                    type_destroy(&subobject_type);
                    throw;
                }

                if (is_subobject_of_union)
                {
                    struct type t = { 0 };
                    is_subobject_of_union = true;

                    p_subobject = p_subobject && p_subobject->parent ? find_last_suboject_of_suboject(&p_subobject->parent->type,
                        p_subobject->parent,
                        &t) : NULL;

                    type_swap(&t, &subobject_type);
                    type_destroy(&t);
                    if (p_subobject)
                    {
                        type_destroy(&subobject_type);
                        subobject_type = type_dup(&p_subobject->type);
                    }

                }
                else if (entire_object_initialized)
                {
                    struct type t = { 0 };
                    is_subobject_of_union = type_is_union(p_current_object_type);
                    p_subobject = find_last_suboject_of_suboject(&subobject_type, p_subobject, &t);
                    type_swap(&t, &subobject_type);
                    type_destroy(&t);
                    if (p_subobject)
                    {
                        type_destroy(&subobject_type);
                        subobject_type = type_dup(&p_subobject->type);
                    }
                }
            }
            p_initializer_list_item = p_initializer_list_item->next;
            type_destroy(&subobject_type);
        }

        if (p_initializer_list_item != NULL)
        {
            diagnostic(W_TO_MANY_INITIALIZERS,
                ctx,
                p_initializer_list_item->initializer->first_token,
                NULL,
                "excess elements in initializer");

        }
        if (compute_array_size)
        {
            current_object->type.array_num_elements = array_to_expand_max_index + 1;
            p_current_object_type->array_num_elements = array_to_expand_max_index + 1;
        }

        current_object->parent = parent_copy; /* restore */
        current_object->next = next_copy; //lint 78 26 /* restore */
        type_destroy(&array_item_type);
    }
    catch
    {
        return 1;
    }

    return 0;
}

int initializer_init_new(struct parser_ctx* ctx,
    struct type* p_type,
    struct object* object, /* in (in/out for arrays []) */
    struct initializer* initializer, /* rtocar para initializer item?? */
    bool is_constant,
    bool requires_constant_initialization)
{
    try
    {
        if (initializer->assignment_expression != NULL)
        {
            // types must be compatible
            /* object_set already emitted a diagnostic on failure; continue parsing so the terminating token (and any //lint annotation on it) is still reached. */
            if (object_set(ctx,
                object,
                initializer->assignment_expression,
                &initializer->assignment_expression->object,
                is_constant,
                requires_constant_initialization) != 0)
            {
                throw;
            }
        }
        else if (initializer->braced_initializer)
        {
            if (braced_initializer_new(ctx,
                p_type,
                object,
                initializer->braced_initializer,
                is_constant,
                requires_constant_initialization) != 0)
            {
                throw;
            }
        }
    }
    catch
    {
        return 1;
    }

    return 0;
}
