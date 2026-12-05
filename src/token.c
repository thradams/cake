/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#pragma safety enable

#include "cake_compat.h"
#include <assert.h>
#include <limits.h>
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "console.h"
#include "error.h"
#include "fs.h"
#include "osstream.h"
#include "tokenizer.h"


#ifdef _WIN32
#include <Windows.h>
#endif

#if defined _MSC_VER && !defined __POCC__
#include <crtdbg.h>
#endif

#if defined _MSC_VER && !defined __POCC__
#include <crtdbg.h>
#include <debugapi.h>
#endif


bool token_is_newline(const struct token* _Opt token)
{
    if (token == NULL)
        return false;

    return token->type == TK_NEWLINE;
}

bool token_is_one_space(const struct token* _Opt token)
{
    if (token == NULL)
        return false;

    if (token->type != TK_BLANKS)
        return false;

    return token->lexeme[0] == ' ' && token->lexeme[1] == '\0'; 
}

void print_literal2(const char* s);

void token_list_clear(_Clear struct token_list* list)
{
    struct token* _Owner p = list->head;
    while (p)
    {
        struct token* _Owner next = p->next;
        p->next = NULL;
        token_delete(p);
        p = next;
    }

    list->head = NULL;
    list->tail = NULL;
}

void token_list_pop_back(struct token_list* list)
{
    if (list->head == NULL)
        return;

    if (list->head == list->tail)
    {
        token_delete(list->head);
        list->head = NULL;
        list->tail = NULL;
    }
    else
    {
        assert(list->tail != NULL && list->tail->prev != NULL);
        
        list->tail = list->tail->prev;  //lint 33 
        token_delete(list->tail->next); //lint 33
        list->tail->next = NULL;        //lint 33
        if (list->tail == list->head)
        {
            list->tail->prev = NULL;
        }
    }
    assert(list->head == NULL || list->head->prev == NULL);
}

void token_list_pop_front(struct token_list* list)
{
    if (list->head == NULL)
        return;

    struct token* _Owner p = list->head;
    assert(p->prev == NULL);

    if (list->head == list->tail)
    {
        list->head = NULL;
        list->tail = NULL;
    }
    else
    {
        list->head = p->next;
        if (list->head)
            list->head->prev = NULL;
    }
    p->next = NULL;
    p->prev = NULL;
    token_delete(p);

    assert(list->head == NULL || list->head->prev == NULL);
}

struct token* _Owner token_list_pop_front_get(struct token_list* list)
{
    if (list->head == NULL)
        return NULL;

    struct token* _Owner old_head = list->head;

    list->head = old_head->next; // move head forward

    if (list->head != NULL)
    {
        list->head->prev = NULL;
    }
    else
    {
        list->tail = NULL;
    }

    assert(list->head == NULL || list->head->prev == NULL);

    old_head->prev = NULL;
    old_head->next = NULL;
    return old_head;
}

void token_list_swap(struct token_list* a, struct token_list* b)
{
    struct token_list temp = *a;
    *a = *b;
    *b = temp;
}

void token_delete(_Dtor struct token* _Owner _Opt p)
{
    if (p)
    {
        /*
         * ownership warning here is about the p->next
         * we need a way to remove only this specific warning
        */
        assert(p->next == NULL);
        free(p->lexeme);
        free(p); //lint 29 assert line 167
    }
}

void token_list_set_file(struct token_list* list, const struct token* _Opt filetoken, int line, int col)
{
    struct token* p = list->head;
    while (p)
    {
        p->token_origin = filetoken;
        p->line = line;
        p->col = col;
        p = p->next;
    }
}

void token_list_destroy(_Dtor struct token_list* list)
{
    struct token* _Owner p = list->head;
    while (p)
    {
        struct token* _Owner next = p->next;
        p->next = NULL;
        token_delete(p);
        p = next;
    }
}

char* _Owner token_list_join_tokens(struct token_list* list, bool bliteral)
{
    struct osstream ss = { 0 };
    if (bliteral)
        ss_fprintf(&ss, "\"");
    bool has_space = false;
    struct token* current = list->head;

    while (current)
    {
        if (token_is_blank(current))
        {
            has_space = true;
            current = current->next;
            continue;
        }

        if (has_space)
            ss_fprintf(&ss, " ");

        /* C 6.10.5.2p2: a \ is inserted only before " and \ of a string literal or character constant */
        const bool escape = current->type == TK_STRING_LITERAL || current->type == TK_CHAR_CONSTANT;
        const char* p = current->lexeme;
        while (*p)
        {
            if (escape && *p == '"')
            {
                ss_fprintf(&ss, "\\\"");
            }
            else if (escape && *p == '\\')
            {
                ss_fprintf(&ss, "\\\\");
            }
            else
            {
                ss_fprintf(&ss, "%c", *p);
            }
            p++;
        }


        current = current->next;
        if (current)
            has_space = current->flags & TK_FLAG_HAS_SPACE_BEFORE;
    }

    if (bliteral)
        ss_fprintf(&ss, "\"");

    char* _Owner cstr = ss.c_str;
    ss.c_str = NULL; /*MOVED*/

    ss_close(&ss);

    return cstr;
}

bool token_list_is_equal(const struct token_list* list_a, const struct token_list* list_b)
{
    const struct token* p_tka = list_a->head;
    const struct token* p_tkb = list_b->head;

    while (p_tka && p_tkb)
    {
        if (p_tka->type != p_tkb->type)
            return false;

        if (strcmp(p_tka->lexeme, p_tkb->lexeme) != 0)
            return false;

        p_tka = p_tka->next;
        p_tkb = p_tkb->next;
    }

    return p_tka == NULL && p_tkb == NULL;
}

struct token* _Notnull token_list_add(struct token_list* list, struct token* _Owner pnew)
{
    assert(pnew->next == NULL);
    assert(pnew->prev == NULL);

    if (list->head == NULL)
    {
        pnew->prev = NULL;
        pnew->next = NULL; //lint 26 assert line 268
        list->head = pnew;
        list->tail = pnew;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);

        pnew->prev = list->tail;
        list->tail->next = pnew; //lint 26 33 assert line 280
        list->tail = pnew;
    }
    assert(list->tail != NULL && list->tail->next == NULL);

    assert(list->head == NULL || list->head->prev == NULL);

    return list->tail;

}

int is_digit(const struct stream* p)
{
    /*
     digit : one of
     0 1 2 3 4 5 6 7 8 9
    */
    return (p->current[0] >= '0' && p->current[0] <= '9');
}

bool token_is_identifier_or_keyword(enum token_type t)
{
    switch (t)
    {
    case TK_IDENTIFIER: return true;

    case TK_KEYWORD_AUTO:
    case TK_KEYWORD_BREAK:
    case TK_KEYWORD_CASE:
    case TK_KEYWORD_CONSTEXPR:
    case TK_KEYWORD_CHAR:
    case TK_KEYWORD_CONST:
    case TK_KEYWORD_CONTINUE:
    case TK_KEYWORD_CAKE_CATCH: /*extension*/
    case TK_KEYWORD_DEFAULT:
    case TK_KEYWORD_DO:
    case TK_KEYWORD_DEFER: /*extension*/
    case TK_KEYWORD_DOUBLE:
    case TK_KEYWORD_ELSE:
    case TK_KEYWORD_ENUM:
    case TK_KEYWORD_EXTERN:
    case TK_KEYWORD_FLOAT:
    case TK_KEYWORD_FOR:
    case TK_KEYWORD_GOTO:
    case TK_KEYWORD_IF:
    case TK_KEYWORD_INLINE:
    case TK_KEYWORD_INT:
    case TK_KEYWORD_LONG:
    case TK_KEYWORD_MSVC__INT8:
    case TK_KEYWORD_MSVC__INT16:
    case TK_KEYWORD_MSVC__INT32:
    case TK_KEYWORD_MSVC__INT64:
    case TK_KEYWORD_GCC__INT128:

    case TK_KEYWORD_REGISTER:
    case TK_KEYWORD_RESTRICT:
    case TK_KEYWORD_RETURN:
    case TK_KEYWORD_SHORT:
    case TK_KEYWORD_SIGNED:
    case TK_KEYWORD_SIZEOF:

    case TK_KEYWORD_STATIC:
    case TK_KEYWORD_STRUCT:
    case TK_KEYWORD_SWITCH:
    case TK_KEYWORD_TYPEDEF:
    case TK_KEYWORD_CAKE_TRY: /*extension*/
    case TK_KEYWORD_CAKE_THROW: /*extension*/
    case TK_KEYWORD_UNION:
    case TK_KEYWORD_UNSIGNED:
    case TK_KEYWORD_VOID:
    case TK_KEYWORD_VOLATILE:
    case TK_KEYWORD_WHILE:

    case TK_KEYWORD__ALIGNAS:
    case TK_KEYWORD__ALIGNOF:
    case TK_KEYWORD__ATOMIC:
        //microsoft
        //KEYWORD__FASTCALL:
        //KEYWORD__STDCALL
        // 
    case TK_KEYWORD__ASM:
        //end microsoft
    case TK_KEYWORD__BOOL:
    case TK_KEYWORD__COMPLEX:
    case TK_KEYWORD__DECIMAL128:
    case TK_KEYWORD__DECIMAL32:
    case TK_KEYWORD__DECIMAL64:
    case TK_KEYWORD__GENERIC:
    case TK_KEYWORD__IMAGINARY:
    case TK_KEYWORD__NORETURN:
    case TK_KEYWORD__STATIC_ASSERT:
    case TK_KEYWORD__COMPILE_ASSERT:    
    case TK_KEYWORD__THREAD_LOCAL:

    case TK_KEYWORD_TYPEOF: /*C23*/

    case TK_KEYWORD_TRUE:  /*C23*/
    case TK_KEYWORD_FALSE:  /*C23*/
    case TK_KEYWORD_NULLPTR:  /*C23*/
    case TK_KEYWORD_TYPEOF_UNQUAL: /*C23*/
    case TK_KEYWORD__BITINT /*C23*/:



        /*cake extension*/
    case TK_KEYWORD_CAKE_OWNER:
    case TK_KEYWORD_CAKE_OUT:
    case TK_KEYWORD_CAKE_DTOR:
    case TK_KEYWORD_CAKE_UNINITIALIZED:
    case TK_KEYWORD_CAKE_CLEAR:
    case TK_KEYWORD_CAKE_VIEW:
    case TK_KEYWORD_CAKE_OPT:
    case TK_KEYWORD_CAKE_NONNULL:


        /*extension compile time functions*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG: /*extension*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG_EX: /*extension*/
    case TK_KEYWORD_STATIC_STATE: /*extension*/

        /*https://en.cppreference.com/w/cpp/header/type_traits*/

    case TK_KEYWORD_IS_POINTER:
    case TK_KEYWORD_IS_LVALUE:
    case TK_KEYWORD_IS_CONST:
    case TK_KEYWORD_IS_OWNER:
    case TK_KEYWORD_IS_ARRAY:
    case TK_KEYWORD_IS_FUNCTION:
    case TK_KEYWORD_IS_SCALAR:
    case TK_KEYWORD_IS_ARITHMETIC:
    case TK_KEYWORD_IS_FLOATING_POINT:
    case TK_KEYWORD_IS_INTEGRAL:
        return true;
    default:
        break;
    }

    return false;
}



bool token_is_final(const struct token* _Opt p)
{
    if (p == NULL)
        return false;

    return p->flags & TK_FLAG_FINAL;
}

bool token_is_blank(const struct token* p)
{
    return p->type == TK_BEGIN_OF_FILE ||
        p->type == TK_BLANKS ||
        p->type == TK_LINE_COMMENT ||
        p->type == TK_COMMENT;
}

struct token* token_list_clone_and_add(struct token_list* list, const struct token* pnew)
{
    struct token* _Owner clone = clone_token(pnew);

    if (clone == NULL)
        return NULL;

    return token_list_add(list, clone);
}

void token_list_append_list_at_beginning(struct token_list* restrict dest, struct token_list* restrict source)
{
    if (source->head == NULL)
    {
        return;
    }

    if (dest->head == NULL)
    {
        dest->head = source->head;
        dest->tail = source->tail;
    }
    else
    {
        assert(source->tail != NULL && source->tail->next == NULL);
        source->tail->next = dest->head; //lint 26 33 assert line 463
        dest->head = source->head;
    }

    source->head = NULL;
    source->tail = NULL;
    assert(dest->head == NULL || dest->head->prev == NULL);
}

void token_list_append_list(struct token_list* restrict dest, _Clear struct token_list* restrict source)
{
    if (source->head == NULL)
    {
        assert(source->tail == NULL);
        return; //lint 69 assert line 477
    }

    if (dest->head == NULL)
    {
        dest->head = source->head;
        dest->tail = source->tail;
    }
    else
    {
        assert(dest->tail != NULL && dest->tail->next == NULL);
        dest->tail->next = source->head; //lint 26 33 assert line 488
        source->head->prev = dest->tail;
        dest->tail = source->tail;
    }
    source->head = NULL;
    source->tail = NULL;
    assert(dest->head == NULL || dest->head->prev == NULL);
}


struct token* _Owner clone_token(const struct token* p)
{
    struct token* _Owner token = calloc(1, sizeof * token);
    if (token == NULL)
        return NULL;

    char* _Owner lexeme = strdup(p->lexeme);
    if (lexeme == NULL)
    {
        free(token);
        return NULL;
    }

    *token = *p; //lint 120 shallow clone, not playing with the rules
    token->lexeme = lexeme; //lint 26
    token->next = NULL; //lint 26
    token->prev = NULL;

    return token; //lint 72 72 not playing with the rules 
}


struct token_list token_list_remove_get(struct token_list* list, struct token* first, struct token* last)
{
    /*
       token_list_remove_get removes a range of tokens from a doubly - linked token list and
       returns them as a new list.  It does not delete the tokens; it just detaches them from
       the original list.
    */

    struct token_list r = { 0 };

    struct token* before_first = first->prev;
    struct token* _Owner after_last = last->next; /*MOVED*/

    if (before_first)
    {
        before_first->next = after_last; //lint 26 not playing with the rules
    }
    else
    {
        list->head = after_last; //lint 26 not playing with the rules
    }

    if (after_last)
    {
        after_last->prev = before_first;
    }
    else
    {
        list->tail = before_first;
    }

    last->next = NULL; /*MOVED*/

    r.head = first; //lint 78
    first->prev = NULL;
    r.tail = last;


    return r;
}

void token_list_remove(struct token_list* list, struct token* first, struct token* last)
{
    struct token_list r = token_list_remove_get(list, first, last);
    token_list_destroy(&r);
}


bool token_list_is_empty(const struct token_list* p)
{
    assert((p->head == NULL && p->tail == NULL) ||
        (p->head != NULL && p->tail != NULL));

    return p->head == NULL;
}

void print_literal2(const char* s)
{
    while (*s)
    {
        switch (*s)
        {
        case '\n':
            printf("\\n");
            break;
        default:
            printf("%c", *s);
        }
        s++;
    }
    //printf("`");
}


void print_token(bool color_enabled, const struct token* p_token)
{
    for (int i = 0; i < p_token->level; i++)
    {
        printf("  ");
    }
    if (p_token->flags & TK_FLAG_FINAL)
    {
        if (color_enabled)
            printf(LIGHTGREEN);
    }
    else
    {
        if (color_enabled)
            printf(LIGHTGRAY);
    }
    char buffer0[50] = { 0 };
    snprintf(buffer0, sizeof buffer0, "%d:%d", p_token->line, p_token->col);
    printf("%-6s ", buffer0);
    printf("%-20s ", get_token_name(p_token->type));
    if (p_token->flags & TK_FLAG_MACRO_EXPANDED)
    {
        if (color_enabled)
            printf(LIGHTCYAN);
    }
    char buffer[50] = { 0 };
    strcat(buffer, "[");
    if (p_token->flags & TK_FLAG_FINAL)
    {
        strcat(buffer, "final ");
    }
    if (p_token->flags & TK_C_BACKEND_FLAG_HIDE)
    {
        strcat(buffer, "hide ");
    }
    if (p_token->flags & TK_FLAG_ACTIVE)
    {
        strcat(buffer, "active ");
    }
    if (p_token->flags & TK_FLAG_MACRO_EXPANDED)
    {
        strcat(buffer, "expanded ");
    }
    if (p_token->flags & TK_FLAG_HAS_SPACE_BEFORE)
    {
        strcat(buffer, "space ");
    }
    if (p_token->flags & TK_FLAG_HAS_NEWLINE_BEFORE)
    {
        strcat(buffer, "newline ");
    }
    strcat(buffer, "]");
    printf("%-20s ", buffer);
    print_literal2(p_token->lexeme);
    printf("\n");
    if (color_enabled)
        printf(COLOR_RESET);
}

void print_tokens(bool color_enabled, const struct token* _Opt p_token)
{
    printf("~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");

    if (color_enabled)
        printf(COLOR_RESET);

    const struct token* current = p_token;
    while (current)
    {
        print_token(color_enabled, current);
        current = current->next;
    }
    printf("\n");
    printf("~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");

    if (color_enabled)
        printf(COLOR_RESET);
}


/* -find-definition: p_token comes from the file the cursor is in (the main file or a header) */
bool token_is_in_find_definition_file(const struct token* p_token, const struct options* options)
{
    const char* a = options->find_definition_file;
    if (a[0] == '\0')
        return p_token->level == 0;

    if (p_token->token_origin == NULL)
        return false;

    const char* b = p_token->token_origin->lexeme;
    for (; *a && *b; a++, b++)
    {
        const bool slash_a = *a == '/' || *a == '\\';
        const bool slash_b = *b == '/' || *b == '\\';
        if (slash_a && slash_b)
            continue;
#ifdef _WIN32
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
#else
        if (*a != *b)
            return false;
#endif
    }
    return *a == *b;
}

bool token_is_find_definition_cursor(const struct token* p_token, const struct options* options)
{
    if (!options_is_find_request(options) ||
        (p_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        p_token->line != options->find_definition_line)
    {
        return false;
    }

    const int col = options->find_definition_col;
    if (col < p_token->col || col > p_token->col + (int)strlen(p_token->lexeme))
        return false;

    return token_is_in_find_definition_file(p_token, options);
}

void print_position(const char* _Opt path, int line, int col, enum diagnostic_ouput_format format, bool color_enabled, bool fullpath)
{
    struct osstream ss = { 0 };
    ss_print_position(&ss,
                       path,
                       line, col,
                       format,
                       color_enabled,
                       fullpath);
    if (ss.c_str)
        fputs(ss.c_str, stdout);
    ss_close(&ss);
}

void print_line_and_token(struct marker* p_marker, bool color_enabled)
{
    struct osstream ss = { 0 };
    ss_print_line_and_token(&ss, p_marker, color_enabled);
    if (ss.c_str)
        puts(ss.c_str);
    ss_close(&ss);
}

/* expanded tokens are not followed by blank tokens; their spacing is only a flag */
static bool expanded_has_space(const struct token* p_token)
{
    return (p_token->flags & TK_FLAG_MACRO_EXPANDED) &&
           (p_token->flags & (TK_FLAG_HAS_SPACE_BEFORE | TK_FLAG_HAS_NEWLINE_BEFORE));
}

static void ss_print_path(struct osstream* ss, const char* path, bool fullpath)
{
    const char* p = path;

    if (!fullpath)
    {
        const char* last = NULL;
        while (*p)
        {
            if (*p == '/' || *p == '\\')
                last = p;
            p++;
        }
        p = last ? last + 1 : path;
    }

    while (*p)
    {
#ifdef _WIN32
        if (*p == '/')
            ss_fprintf(ss, "\\");
        else
            ss_fprintf(ss, "%c", *p);
#else
        ss_fprintf(ss, "%c", *p);
#endif
        p++;
    }
}

void ss_print_position(struct osstream* ss,
                       const char* _Opt path,
                       int line, int col,
                       enum diagnostic_ouput_format format,
                       bool color_enabled,
                       bool fullpath)
{
    if (path == NULL)
        path = "";

    if (format == DIAGNOSTIC_OUTPUT_FORMAT_MSVC)
    {
        ss_print_path(ss, path, fullpath);
        ss_fprintf(ss, "(%d,%d): ", line, col);
    }
    else
    {
        if (color_enabled)
            ss_fprintf(ss, WHITE);

        ss_print_path(ss, path, fullpath);

        if (color_enabled)
            ss_fprintf(ss, WHITE ":%d:%d: ", line, col);
        else
            ss_fprintf(ss, ":%d:%d: ", line, col);
    }
}

void ss_print_diagnostic_header(struct osstream* ss,
                                const char* _Opt path,
                                int line, int col,
                                enum diagnostic_ouput_format format,
                                bool color_enabled,
                                bool fullpath,
                                int id,
                                bool is_error,
                                bool is_warning,
                                bool is_note,
                                const char* text)
{
    /* the main source file prints only the file name, includes print the full path */
    ss_print_position(ss, path, line, col, format, color_enabled, fullpath);

    if (format == DIAGNOSTIC_OUTPUT_FORMAT_MSVC)
    {
        if (is_error) ss_fprintf(ss, "error %d: ", id);
        else if (is_warning) ss_fprintf(ss, "warning %d: ", id);
        else if (is_note) ss_fprintf(ss, "note: ");
        else ss_fprintf(ss, ": ");
        ss_fprintf(ss, "%s", text);
    }
    else
    {
        if (is_error)
        {
            if (color_enabled)
                ss_fprintf(ss, LIGHTRED "error " WHITE "%d: %s" COLOR_RESET, id, text);
            else
                ss_fprintf(ss, "error %d: %s", id, text);
        }
        else if (is_warning)
        {
            if (color_enabled)
                ss_fprintf(ss, LIGHTMAGENTA "warning " WHITE "%d: %s" COLOR_RESET, id, text);
            else
                ss_fprintf(ss, "warning %d: %s", id, text);
        }
        else
        {
            /* note, or a W_LOCATION annotating the diagnostic above it */
            if (color_enabled)
                ss_fprintf(ss, LIGHTCYAN "note: " WHITE "%s" COLOR_RESET, text);
            else
                ss_fprintf(ss, "note: %s", text);
        }
    }

    ss_fprintf(ss, "\n");
}

void ss_print_line_and_token(struct osstream* ss,
                             struct marker* p_marker,
                             bool color_enabled)
{
    try
    {
        const struct token* p_token = p_marker->p_token_caret ? p_marker->p_token_caret : p_marker->p_token_begin;

        if (p_token == NULL)
            throw;

        const int line = p_marker->line;

        if (color_enabled)
            ss_fprintf(ss, COLOR_RESET);

        char nbuffer[20] = { 0 };
        int n = snprintf(nbuffer, sizeof nbuffer, "%d", line);
        ss_fprintf(ss, " %s |", nbuffer);

        /* find the begin of line */
        const struct token* p_line_begin = p_token;
        while (p_line_begin->prev && (p_line_begin->prev->type != TK_NEWLINE && p_line_begin->prev->type != TK_BEGIN_OF_FILE && p_line_begin->prev->type != TK_PRAGMA_END))
        {
            p_line_begin = p_line_begin->prev;
        }

        const struct token* p_token_begin = p_marker->p_token_begin ? p_marker->p_token_begin : p_marker->p_token_caret;
        const struct token* p_token_end = p_marker->p_token_end ? p_marker->p_token_end : p_marker->p_token_caret;

        if (p_token_begin == NULL)
            throw;

        const bool expand_macro = p_token_begin->flags & TK_FLAG_MACRO_EXPANDED;

        /* without colors the expansion cannot be told apart from the source, so it is wrapped in a comment */
        const bool mark_expansion = expand_macro && !color_enabled;
        const char* const expansion_open = " /* ";
        const char* const expansion_close = " */";

        if (color_enabled)
            ss_fprintf(ss, LIGHTBLUE);

        bool in_expansion = false;
        const struct token* p_item = p_line_begin;
        while (p_item)
        {
            if (mark_expansion)
            {
                const bool expanded = p_item->flags & TK_FLAG_MACRO_EXPANDED;
                if (expanded && !in_expansion)
                    ss_fprintf(ss, "%s", expansion_open);
                else if (!expanded && in_expansion)
                    ss_fprintf(ss, "%s", expansion_close);
                in_expansion = expanded;
            }

            if (color_enabled)
            {
                if (p_item->flags & TK_FLAG_MACRO_EXPANDED)
                {
                    ss_fprintf(ss, DARKGRAY);
                }
                else if (p_item->type >= TK_KEYWORD_AUTO &&
                         p_item->type <= TK_KEYWORD_IS_INTEGRAL)
                {
                    ss_fprintf(ss, BLUE);
                }
                else if (p_item->type == TK_COMMENT ||
                         p_item->type == TK_LINE_COMMENT)
                {
                    ss_fprintf(ss, YELLOW);
                }
            }

            if (!(p_item->flags & TK_FLAG_MACRO_EXPANDED) || expand_macro)
            {
                if (expanded_has_space(p_item))
                    ss_fprintf(ss, " ");

                const char* p = p_item->lexeme;

                if (p_item->type == TK_LINE_COMMENT)
                {
                    while (*p && *p != '\n' && *p != '\r')
                    {
                        ss_fprintf(ss, "%c", *p);
                        p++;
                    }
                }
                else
                {
                    while (*p)
                    {
                        ss_fprintf(ss, "%c", *p);
                        p++;
                    }
                }
            }

            if (color_enabled)
                ss_fprintf(ss, COLOR_RESET);

            if (p_item->type == TK_NEWLINE)
                break;

            if (p_item->type == TK_PRAGMA_END)
                break;

            p_item = p_item->next;
        }

        if (color_enabled)
            ss_fprintf(ss, COLOR_RESET);

        if (p_item == NULL) ss_fprintf(ss, "\n");

        ss_fprintf(ss, " %*s |", n, " ");

        /*
          Columns reported back (SARIF) are positions in the source file, so
          they count only the characters of tokens that are really there -- not
          the expansion printed for context. A range inside an expansion is
          reported on the macro name that produced it.
        */
        int source_col = 1;
        int last_source_start = 1;
        int last_source_end = 1;
        int start_col = 1;
        int end_col = 1;
        bool onoff = false;
        in_expansion = false;
        p_item = p_line_begin;
        while (p_item)
        {
            const bool expanded = p_item->flags & TK_FLAG_MACRO_EXPANDED;

            if (mark_expansion)
            {
                const char* p_mark =
                    expanded && !in_expansion ? expansion_open :
                    !expanded && in_expansion ? expansion_close : "";
                for (const char* p = p_mark; *p; p++)
                    ss_fprintf(ss, "%c", onoff ? '~' : ' ');
                in_expansion = expanded;
            }

            if (p_item == p_token_begin)
            {
                if (color_enabled)
                    ss_fprintf(ss, LIGHTGREEN);
                onoff = true;
                start_col = expanded ? last_source_start : source_col;
            }

            if (!expanded || expand_macro)
            {
                if (expanded_has_space(p_item))
                    ss_fprintf(ss, "%c", onoff && p_item != p_token_begin ? '~' : ' ');

                const char* p = p_item->lexeme;
                while (*p)
                {
                    if (onoff)
                        ss_fprintf(ss, "~");
                    else if (*p == '\t')
                        ss_fprintf(ss, "\t");
                    else
                        ss_fprintf(ss, " ");
                    p++;
                }
            }

            if (!expanded)
            {
                last_source_start = source_col;
                source_col += (int)strlen(p_item->lexeme);
                last_source_end = source_col;
            }

            if (p_item->type == TK_NEWLINE)
                break;

            if (p_item == p_token_end)
            {
                onoff = false;
                end_col = expanded ? last_source_end : source_col;
                if (color_enabled)
                    ss_fprintf(ss, COLOR_RESET);
            }

            p_item = p_item->next;
        }

        if (color_enabled)
            ss_fprintf(ss, COLOR_RESET);

        ss_fprintf(ss, "\n");
        p_marker->start_col = start_col;
        p_marker->end_col = end_col;
    }
    catch
    {
    }
}

static bool is_decimal_digit(const struct stream* stream)
{
    return is_digit(stream);
}

/*
  matches the digit separator ' only when it is followed by a digit,
  otherwise the ' is not part of the constant.
*/
static bool digit_separator_opt(struct stream* stream, bool (*is_valid_digit)(const struct stream*))
{
    if (stream->current[0] != '\'')
    {
        return false;
    }

    struct stream peek = *stream;
    peek.current = stream->current + 1;

    if (!is_valid_digit(&peek))
    {
        return false;
    }

    stream_match(stream); //'
    return true;
}

/*returns the number of digits matched*/
static int digit_sequence_opt(struct stream* stream)
{
    int count = 0;
    while (is_digit(stream) || digit_separator_opt(stream, is_decimal_digit))
    {
        stream_match(stream);
        count++;
    }
    return count;
}

static bool binary_exponent_part(struct stream* stream, _Out char errmsg[100])
{
    // p signopt digit - sequence
    // P   signopt digit - sequence

    stream_match(stream); // p or P
    if (stream->current[0] == '+' || stream->current[0] == '-')
    {
        stream_match(stream); // sign
    }

    if (digit_sequence_opt(stream) == 0)
    {
        snprintf(errmsg, 100, "exponent has no digits");
        return false;
    }

    return true;
}

static bool is_hexadecimal_digit(const struct stream* stream)
{
    return (stream->current[0] >= '0' && stream->current[0] <= '9') ||
        (stream->current[0] >= 'a' && stream->current[0] <= 'f') ||
        (stream->current[0] >= 'A' && stream->current[0] <= 'F');
}

static bool is_octal_digit(const struct stream* stream)
{
    return stream->current[0] >= '0' && stream->current[0] <= '7';
}

static void hexadecimal_digit_sequence(struct stream* stream)
{
    /*
     hexadecimal-digit-sequence:
     hexadecimal-digit
     hexadecimal-digit ’_Opt hexadecimal-digit
    */

    stream_match(stream);
    while (is_hexadecimal_digit(stream) ||
        digit_separator_opt(stream, is_hexadecimal_digit))
    {
        stream_match(stream);
    }
}

static bool microsoft_integer_suffix_opt(struct stream* stream, char suffix[4], bool is_unsigned)
{
    /*
      Microsoft extension:
        i8 i16 i32 i64  (also uppercase I8 I16 I32 I64)

      Following the documented grammar, it can be preceded by the
      unsigned-suffix. (sample: 1ui64, 0x1Ui64)

      The suffix is normalized to the standard equivalent, so the rest of the
      compiler does not need to know about this extension.
    */

    if (stream->current[0] != 'i' && stream->current[0] != 'I')
        return false;

    int size;
    if (stream->current[1] == '8')
        size = 8;
    else if (stream->current[1] == '1' && stream->current[2] == '6')
        size = 16;
    else if (stream->current[1] == '3' && stream->current[2] == '2')
        size = 32;
    else if (stream->current[1] == '6' && stream->current[2] == '4')
        size = 64;
    else
        return false;

    stream_match(stream); //i I
    stream_match(stream); //8 1 3 6
    if (size != 8)
    {
        stream_match(stream); //6 2 4
    }

    suffix[0] = '\0';
    suffix[1] = '\0';
    suffix[2] = '\0';
    suffix[3] = '\0';

    int i = 0;
    if (is_unsigned)
    {
        suffix[i++] = 'U';
    }

    /*
      __int8 and __int16 are promoted to int, so no suffix is required, and
      __int32 is a synonym for int -- normalizing it to 'L' made 0xffffffffui32
      (which is how the ucrt headers spell UINT32_MAX) an unsigned long, so
      `printf("%" PRIu32, UINT32_MAX)` was reported as a format mismatch.
      On a target whose int is narrower than the constant, the type is picked
      from the value, which reaches long on its own.
    */
    if (size == 64)
    {
        suffix[i++] = 'L';
        suffix[i++] = 'L';
    }

    return true;
}

static void integer_suffix_opt(struct stream* stream, char suffix[4])
{
    /*
        (6.4.4.2) integer-suffix:
          unsigned-suffix long-suffixopt
          unsigned-suffix long-long-suffix
          unsigned-suffix bit-precise-int-suffix
          long-suffix unsigned-suffixopt
          long-long-suffix unsigned-suffixopt
          bit-precise-int-suffix unsigned-suffixop
    */

    if (stream->current[0] == 'U' || stream->current[0] == 'u') /* unsigned-suffix */
    {
        suffix[0] = 'U';
        stream_match(stream);

        if (stream->current[0] == 'l' || stream->current[0] == 'L') /* long-suffixopt */
        {
            suffix[1] = 'L';
            stream_match(stream);

            if (stream->current[0] == 'l' || stream->current[0] == 'L') /* long-long-suffix */
            {
                suffix[2] = 'L';
                stream_match(stream);
            }
        }
        else if ((stream->current[0] == 'w' || stream->current[0] == 'W') &&
                 (stream->current[1] == 'b' || stream->current[1] == 'B'))
        {
            /* bit-precise-int-suffix, sample 1uwb */
            suffix[1] = 'W';
            suffix[2] = 'B';
            stream_match(stream);
            stream_match(stream);
        }
        else
        {
            microsoft_integer_suffix_opt(stream, suffix, true); /* microsoft extensions */
        }
    }
    else if ((stream->current[0] == 'w' || stream->current[0] == 'W') &&
             (stream->current[1] == 'b' || stream->current[1] == 'B'))
    {
        /* bit-precise-int-suffix unsigned-suffixopt, sample 1wb 1wbu */
        stream_match(stream);
        stream_match(stream);

        if (stream->current[0] == 'U' || stream->current[0] == 'u')
        {
            suffix[0] = 'U';     /* normalize */
            suffix[1] = 'W';
            suffix[2] = 'B';
            stream_match(stream);
        }
        else
        {
            suffix[0] = 'W';
            suffix[1] = 'B';
        }
    }
    else if ((stream->current[0] == 'l' || stream->current[0] == 'L')) /* long-suffix */
    {
        suffix[0] = 'L';

        stream_match(stream);

        if ((stream->current[0] == 'l' || stream->current[0] == 'L')) /* long-long-suffix */
        {
            suffix[1] = 'L';
            stream_match(stream);
        }

        if (stream->current[0] == 'U' || stream->current[0] == 'u') /* unsigned-suffix */
        {
            suffix[3] = suffix[2];  /* normalize */
            suffix[2] = suffix[1];
            suffix[1] = suffix[0];
            suffix[0] = 'U';
            stream_match(stream);
        }
    }
    else
    {
        microsoft_integer_suffix_opt(stream, suffix, false); /* microsoft extensions */
    }
}

static bool exponent_part_opt(struct stream* stream, _Out char errmsg[100])
{
    /*
    exponent-part:
        e signopt digit-sequence
        E signopt digit-sequence
    */
    if (stream->current[0] == 'e' || stream->current[0] == 'E')
    {
        stream_match(stream);

        if (stream->current[0] == '-' || stream->current[0] == '+')
        {
            stream_match(stream);
        }

        if (digit_sequence_opt(stream) == 0)
        {
            snprintf(errmsg, 100, "exponent has no digits");
            return false;
        }
    }

    return true;
}

static void floating_suffix_opt(struct stream* stream, char suffix[4])
{

    if (stream->current[0] == 'l' || stream->current[0] == 'L')
    {
        suffix[0] = 'L';
        stream_match(stream);
    }
    else if (stream->current[0] == 'f' || stream->current[0] == 'F')
    {
        suffix[0] = 'F';
        stream_match(stream);
    }
}

static bool is_binary_digit(const struct stream* stream)
{
    return stream->current[0] >= '0' && stream->current[0] <= '1';
}

static bool is_nonzero_digit(const struct stream* stream)
{
    return stream->current[0] >= '1' && stream->current[0] <= '9';
}

enum token_type parse_number_core(struct stream* stream, char suffix[4], _Out char errmsg[100])
{
    errmsg[0] = '\0';

    enum token_type type = TK_NONE;
    if (stream->current[0] == '.')
    {
        type = TK_COMPILER_DECIMAL_FLOATING_CONSTANT;
        stream_match(stream);

        if (stream->current[0] == '.')
        {
            snprintf(errmsg, 100, "too many decimal points in number");
            return TK_NONE;
        }

        digit_sequence_opt(stream);
        if (!exponent_part_opt(stream, errmsg))
        {
            return TK_NONE;
        }
        floating_suffix_opt(stream, suffix);
    }
    else if (stream->current[0] == '0' && (stream->current[1] == 'x' || stream->current[1] == 'X'))
    {
        type = TK_COMPILER_HEXADECIMAL_CONSTANT;

        stream_match(stream);
        stream_match(stream);

        const char after_point = stream->current[0] == '.' ? stream->current[1] : '\0';
        if (is_hexadecimal_digit(stream))
        {
            while (is_hexadecimal_digit(stream) ||
                digit_separator_opt(stream, is_hexadecimal_digit))
            {
                stream_match(stream);
            }
        }
        else if (isxdigit((unsigned char)after_point))
        {
            /* hexadecimal-fractional-constant: the digits before the point are optional (0x.8p1) */
        }
        else
        {
            snprintf(errmsg, 100, "expected hexadecimal digit");
            return TK_NONE;
        }

        integer_suffix_opt(stream, suffix);

        if (stream->current[0] == '.')
        {
            type = TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT;
            hexadecimal_digit_sequence(stream);
        }

        if (stream->current[0] == 'p' ||
            stream->current[0] == 'P')
        {
            type = TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT;
            if (!binary_exponent_part(stream, errmsg))
            {
                return TK_NONE;
            }
        }
        else if (type == TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT)
        {
            snprintf(errmsg, 100, "hexadecimal floating constant requires an exponent");
            return TK_NONE;
        }

        if (type == TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT)
        {
            floating_suffix_opt(stream, suffix);
        }
    }
    else if (stream->current[0] == '0' && (stream->current[1] == 'b' || stream->current[1] == 'B'))
    {
        type = TK_COMPILER_BINARY_CONSTANT;
        stream_match(stream);
        stream_match(stream);
        if (is_binary_digit(stream))
        {
            while (is_binary_digit(stream) || digit_separator_opt(stream, is_binary_digit))
            {
                stream_match(stream);
            }
        }
        else
        {
            snprintf(errmsg, 100, "expected binary digit");
            return TK_NONE;
        }
        integer_suffix_opt(stream, suffix);
    }
    else if (stream->current[0] == '0') /* octal */
    {
        type = TK_COMPILER_OCTAL_CONSTANT;

        stream_match(stream);

        if (stream->current[0] == 'O' || stream->current[0] == 'o') /* n3319 */
        {
            stream_match(stream);
        }

        while (is_digit(stream) || digit_separator_opt(stream, is_decimal_digit))
        {
            if (!is_octal_digit(stream))
            {
                snprintf(errmsg, 100, "invalid octal digit");
                return TK_NONE;
            }
            stream_match(stream);
        }
        integer_suffix_opt(stream, suffix);

        if (stream->current[0] == '.')
        {
            stream_match(stream);
            type = TK_COMPILER_DECIMAL_FLOATING_CONSTANT;
            digit_sequence_opt(stream);
            floating_suffix_opt(stream, suffix);
        }
    }
    else if (is_nonzero_digit(stream)) /* decimal */
    {
        type = TK_COMPILER_DECIMAL_CONSTANT;

        stream_match(stream);
        while (is_digit(stream) || digit_separator_opt(stream, is_decimal_digit))
        {
            stream_match(stream);
        }
        integer_suffix_opt(stream, suffix);

        if (stream->current[0] == 'e' || stream->current[0] == 'E')
        {
            if (!exponent_part_opt(stream, errmsg))
            {
                return TK_NONE;
            }
            floating_suffix_opt(stream, suffix);
            type = TK_COMPILER_DECIMAL_FLOATING_CONSTANT;
        }
        else if (stream->current[0] == '.')
        {
            stream_match(stream);
            type = TK_COMPILER_DECIMAL_FLOATING_CONSTANT;

            if (stream->current[0] == '.')
            {
                snprintf(errmsg, 100, "too many decimal points in number");
                return TK_NONE;
            }

            digit_sequence_opt(stream);

            if (!exponent_part_opt(stream, errmsg))
            {
                return TK_NONE;
            }
            floating_suffix_opt(stream, suffix);
        }
    }

    return type;
}

enum token_type parse_number(const char* lexeme, char suffix[4], _Out char errmsg[100])
{
    struct stream stream = {
        .source = lexeme,
        .current = lexeme,
        .line = 1,
        .col = 1,
        .path = "",
    };

    const enum token_type type = parse_number_core(&stream, suffix, errmsg);

    if (type == TK_NONE)
    {
        if (errmsg[0] == '\0')
        {
            snprintf(errmsg, 100, "invalid number '%s'", lexeme);
        }
        return TK_NONE;
    }

    if (stream.current[0] != '\0')
    {
        /*
          the whole pp-number must be consumed, otherwise it is a pp-number
          that is not a valid constant.
          sample: 0x123e+1 is a single pp-number. (see issue 307)
        */
        const bool is_floating =
            type == TK_COMPILER_DECIMAL_FLOATING_CONSTANT ||
            type == TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT;

        snprintf(errmsg,
                 100,
                 "invalid suffix '%s' on %s constant",
                 stream.current,
                 is_floating ? "floating" : "integer");

        return TK_NONE;
    }

    return type;
}

/*
    https://en.wikipedia.org/wiki/UTF-8
    Since the restriction of the Unicode code-space to 21-bit values in 2003,
    UTF-8 is defined to encode code points in one to four bytes, depending on the number
    of significant bits in the numerical value of the code point. The following table shows
    the structure of the encoding. The x characters are replaced by the bits of the code point.

    Code point <->UTF - 8 conversion
    First         | Last           | Byte 1   | Byte 2   | Byte 3   | Byte 4
    --------------| -------------- |----------|----------|----------| ----------
    U+0000      0 | U+007F     127 | 0xxxxxxx |          |          |
    U+0080    128 | U+07FF    2047 | 110xxxxx | 10xxxxxx |          |
    U+0800   2048 | U+FFFF   65535 | 1110xxxx | 10xxxxxx | 10xxxxxx |
    U+10000 65536 | U+10FFFF 69631 | 11110xxx | 10xxxxxx | 10xxxxxx | 10xxxxxx
*/

const unsigned char* str_utf8_decode(const unsigned char* s, _Out unsigned int* c)
{
    *c = 0; /* out */

    if (s[0] == '\0')
    {
        *c = 0;
        return NULL; /* end */
    }

    const unsigned char* next = NULL;
    if (s[0] < 0x80)
    {
        *c = s[0];
        assert(*c <= 0x007F);
        next = s + 1;
    }
    else if ((s[0] & 0xe0) == 0xc0)
    {
        *c = ((int)(s[0] & 0x1f) << 6) |
            ((int)(s[1] & 0x3f) << 0);
        assert(*c >= 0x0080 && *c <= 0x07FF);
        next = s + 2;
    }
    else if ((s[0] & 0xf0) == 0xe0)
    {
        *c = ((int)(s[0] & 0x0f) << 12) |
            ((int)(s[1] & 0x3f) << 6) |
            ((int)(s[2] & 0x3f) << 0);
        assert(*c >= 0x0800 && *c <= 0xFFFF);
        next = s + 3;
    }
    else if ((s[0] & 0xf8) == 0xf0 && (s[0] <= 0xf4))
    {
        *c = ((int)(s[0] & 0x07) << 18) |
            ((int)(s[1] & 0x3f) << 12) |
            ((int)(s[2] & 0x3f) << 6) |
            ((int)(s[3] & 0x3f) << 0);
        assert(*c >= 0x10000 && *c <= 0x10FFFF);
        next = s + 4;
    }
    else
    {
        *c = 0;      // invalid
        next = s + 1; // skip this byte
    }

    if (*c >= 0xd800 && *c <= 0xdfff)
    {
        *c = 0; // surrogate half
    }

    return next;
}

static bool is_hex_digit(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return true;
    else if (c >= 'a' && c <= 'f')
        return true;
    else if (c >= 'A' && c <= 'F')
        return true;
    return false;
}

const unsigned char* escape_sequences_decode_opt(const unsigned char* p, unsigned int* out_value)
{
    /*
      caller must skip the / before calling this function
    */

    /* on overflow saturate to UINT_MAX so the callers' range checks report it */
    if (*p == 'x')
    {
        p++;
        unsigned int result = 0;
        bool overflow = false;
        while (is_hex_digit(*p))
        {
            int byte = 0;
            if (*p >= '0' && *p <= '9')
                byte = (*p - '0');
            else if (*p >= 'a' && *p <= 'f')
                byte = (*p - 'a') + 10;
            else if (*p >= 'A' && *p <= 'F')
                byte = (*p - 'A') + 10;

            if (result > (UINT_MAX >> 4))
                overflow = true;
            result = (result << 4) | (byte & 0xF);
            p++;
        }

        *out_value = overflow ? UINT_MAX : result;
    }
    else if (*p == 'u' || *p == 'U')
    {
        /* like clang: reject incomplete UCNs, surrogates, > 0x10FFFF and < 0xA0 except $ @ ` (6.4.3) */
        const int num_of_hex_digits = *p == 'U' ? 8 : 4;

        p++;
        unsigned long long result = 0;
        for (int i = 0; i < num_of_hex_digits; i++)
        {
            if (!is_hex_digit(*p))
                return NULL;

            int byte = 0;
            if (*p >= '0' && *p <= '9')
                byte = (*p - '0');
            else if (*p >= 'a' && *p <= 'f')
                byte = (*p - 'a') + 10;
            else if (*p >= 'A' && *p <= 'F')
                byte = (*p - 'A') + 10;

            result = (result << 4) | (byte & 0xF);
            p++;
        }

        if (result > 0x10FFFF || (result >= 0xD800 && result <= 0xDFFF))
            return NULL;

        if (result < 0xA0 && result != '$' && result != '@' && result != '`')
            return NULL;

        *out_value = (unsigned int)result;
    }
    else if (*p >= '0' && *p <= '7')
    {
        /* octal-escape-sequence: one to three octal digits (6.4.4.5), "\1012" is 'A' '2' */
        unsigned int result = 0;
        for (int i = 0; i < 3 && (*p >= '0' && *p <= '7'); i++)
        {
            result = (result << 3) | (unsigned int)(*p - '0');
            p++;
        }
        *out_value = result;
    }
    else
    {
        switch (*p)
        {
        case 'a':
            *out_value = '\a';
            break;
        case 'b':
            *out_value = '\b';
            break;
        case 'f':
            *out_value = '\f';
            break;
        case 'n':
            *out_value = '\n';
            break;
        case 'r':
            *out_value = '\r';
            break;
            
        case 't':
            *out_value = '\t';
            break;
        case 'v':
            *out_value = '\v';
            break;
        case '\'':
            *out_value = '\'';
            break;
        case '\\':
            *out_value = '\\';
            break;
        case '"':
            *out_value = '"';
            break;
        case '?':
            *out_value = '?';
            break;

        case '\r':
        case '\n':
            /* the backslash belonged to a line splice (phase 2); next char is ordinary */
            if (p[0] == '\r' && p[1] == '\n')
                p++;
            p++;
            if (*p == '\\')
                return escape_sequences_decode_opt(p + 1, out_value);
            return str_utf8_decode(p, out_value);

        default:
            /* unknown escape (warned by tokenizer): like clang, use the character itself */
            if (*p == '\0')
                return NULL;
            return str_utf8_decode(p, out_value);
        }
        p++;
    }

    return p;
}

#ifdef TEST
#include "unit_test.h"

void token_list_remove_get_test()
{
    struct token_list list = { 0 };
    struct token_list r = {0};
    try
    {
        struct token* _Owner pnew = calloc(1, sizeof * pnew);
        if (pnew == NULL) throw;
        
        token_list_add(&list, pnew); //lint 35 
        r = token_list_remove_get(&list, pnew, pnew); //lint 31 35 31 35 
        assert(list.head == NULL);
        assert(list.tail == NULL);
    }
    catch
    {

    }
    token_list_destroy(&r);
} //lint 29

void token_list_remove_get_test2()
{
    struct token_list list = { 0 };
    struct token_list r = {0};
    try
    {
        struct token* _Owner pnew1 = calloc(1, sizeof * pnew1);
        if (pnew1 == NULL) throw;

        token_list_add(&list, pnew1); //35 35 35 35 35 35 35
        struct token* _Owner pnew2 = calloc(1, sizeof * pnew2);
        if (pnew2 == NULL) throw;

        token_list_add(&list, pnew2); //lint 35 35

        r = token_list_remove_get(&list, pnew1, pnew1); //lint 31 35 31 35
        assert(list.head == pnew2); //
        assert(list.tail == pnew2); //
    }
    catch
    {

    }
    token_list_destroy(&list);
    token_list_destroy(&r);
}

static enum token_type parse_number_test_helper(const char* lexeme)
{
    char suffix[4] = { 0 };
    char errmsg[100] = { 0 };
    return parse_number(lexeme, suffix, errmsg);
}

void parse_number_test()
{
    /* only invalid numbers here: they are compile errors, which -test-mode cannot expect (valid ones: tests/unit-tests/number_literals.c) */
    /*
      https://github.com/thradams/cake/issues/307
      these are valid pp-numbers but they are not valid constants
    */
    assert(parse_number_test_helper("0x123e+1") == TK_NONE);
    assert(parse_number_test_helper("1e+") == TK_NONE);
    assert(parse_number_test_helper("1e") == TK_NONE);
    assert(parse_number_test_helper("123abc") == TK_NONE);
    assert(parse_number_test_helper("0x") == TK_NONE);
    assert(parse_number_test_helper("0xG") == TK_NONE);
    assert(parse_number_test_helper("1.2.3") == TK_NONE);
    assert(parse_number_test_helper("1e+2.3") == TK_NONE);

    /*the binary exponent is not optional in a hexadecimal floating constant*/
    assert(parse_number_test_helper("0x1p") == TK_NONE);
    assert(parse_number_test_helper("0x1.8") == TK_NONE);

    assert(parse_number_test_helper("0b") == TK_NONE);
    assert(parse_number_test_helper("0b2") == TK_NONE);
    assert(parse_number_test_helper("08") == TK_NONE);
    assert(parse_number_test_helper("1uu") == TK_NONE);

    /*the microsoft suffix must be complete, and it is the last one*/
    assert(parse_number_test_helper("1i") == TK_NONE);
    assert(parse_number_test_helper("1i6") == TK_NONE);
    assert(parse_number_test_helper("1i1") == TK_NONE);
    assert(parse_number_test_helper("1i64u") == TK_NONE);
    assert(parse_number_test_helper("1ui64u") == TK_NONE);
    assert(parse_number_test_helper("1i64i64") == TK_NONE);
    assert(parse_number_test_helper("1lli64") == TK_NONE);
}

#endif

/* -rename phase 2: p_token is renamed when p_declaration_name is the target declaration (options->rename_target_*) */
static void rename_item_free(_Dtor struct rename_item* p)
{
    free(p->file);
}

void rename_list_clear(_Clear struct rename_list* p)
{
    for (int i = 0; i < p->size; i++)
    {
        rename_item_free(&p->data[i]); //lint 33
    }
    free(p->data); //lint 29

    for (int i = 0; i < p->pending_size; i++)
    {
        rename_item_free(&p->pending[i].item); //lint 33
        rename_item_free(&p->pending[i].declaration); //lint 33
    }
    free(p->pending); //lint 29 29
    *p = (struct rename_list){ 0 };
}

static bool rename_item_is(const struct rename_item* p, const char* file, int line, int col)
{
    return p->line == line && p->col == col && path_equal(p->file, file);
}

static bool rename_list_contains(const struct rename_list* list, const struct rename_item* p)
{
    bool found = false;
    for (int i = 0; i < list->size; i++)
    {
        if (rename_item_is(&list->data[i], p->file, p->line, p->col)) //lint 33
        {
            found = true;
            break;
        }
    }
    return found;
}

void rename_record(struct options* options, const struct token* p_token, const struct token* _Opt p_declaration_name)
{
    struct rename_list* list = options->p_rename_list;
    if (list == NULL || p_declaration_name == NULL ||
        p_declaration_name->token_origin == NULL || p_token->token_origin == NULL ||
        (p_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        strcmp(p_token->lexeme, list->old_name) != 0)
    {
        return;
    }

    if (list->pending_size == list->pending_capacity)
    {
        const int capacity = grow_int(list->pending_capacity, 16, sizeof(struct rename_pending));
        struct rename_pending* _Owner p = NULL;
        if (capacity != list->pending_capacity)
            p = realloc(list->pending, capacity * sizeof(struct rename_pending));
        if (p == NULL)
            return;
        list->pending = p; //lint 26
        list->pending_capacity = capacity;
    }

    char* _Owner file_copy = strdup(p_token->token_origin->lexeme);
    char* _Owner declaration_file_copy = strdup(p_declaration_name->token_origin->lexeme);
    if (file_copy == NULL || declaration_file_copy == NULL)
    {
        free(file_copy);
        free(declaration_file_copy);
        return;
    }

    struct rename_pending* p_pending = &list->pending[list->pending_size];
    p_pending->item.file = file_copy;
    p_pending->item.line = p_token->line;
    p_pending->item.col = p_token->col;
    p_pending->declaration.file = declaration_file_copy;
    p_pending->declaration.line = p_declaration_name->line;
    p_pending->declaration.col = p_declaration_name->col;
    list->pending_size++;
}

bool rename_list_commit(struct rename_list* list, const struct options* options)
{
    bool resolved = list->pending_size == 0;
    /* the declarations this file gives to the target or to an occurrence already kept (a header seen by many files) */
    for (int i = 0; i < list->pending_size; i++)
    {
        struct rename_pending* p_pending = &list->pending[i]; //lint 33
        if (p_pending->item.file == NULL)
            continue; /* already kept with its declaration */

        const bool is_target = rename_item_is(&p_pending->declaration,
            options->rename_target_file, options->rename_target_line, options->rename_target_col);
        if (!is_target && !rename_list_contains(list, &p_pending->item))
            continue;

        resolved = true;

        for (int j = 0; j < list->pending_size; j++)
        {
            struct rename_pending* p_other = &list->pending[j]; //lint 33
            if (p_other->item.file == NULL ||
                !rename_item_is(&p_other->declaration, p_pending->declaration.file,
                    p_pending->declaration.line, p_pending->declaration.col) ||
                rename_list_contains(list, &p_other->item))
            {
                continue;
            }

            if (list->size == list->capacity)
            {
                const int capacity = grow_int(list->capacity, 16, sizeof(struct rename_item));
                struct rename_item* _Owner p = NULL;
                if (capacity != list->capacity)
                    p = realloc(list->data, capacity * sizeof(struct rename_item));
                if (p == NULL)
                    break;
                list->data = p; //lint 26
                list->capacity = capacity;
            }

            list->data[list->size] = p_other->item; //lint 33
            list->size++;
            p_other->item.file = NULL;
        }
    }

    /* undecided: the pairs stay, rename_list_save_pending keeps them for phase 3 */
    if (!resolved)
        return false;

    for (int i = 0; i < list->pending_size; i++)
    {
        rename_item_free(&list->pending[i].item); //lint 33
        rename_item_free(&list->pending[i].declaration); //lint 33
    }
    list->pending_size = 0;
    return true;
}

static void rename_pairs_swap(struct rename_list* list, struct rename_pairs* pairs)
{
    struct rename_pending* _Owner data = list->pending;
    const int size = list->pending_size;
    const int capacity = list->pending_capacity;
    list->pending = pairs->data;
    list->pending_size = pairs->size;
    list->pending_capacity = pairs->capacity;
    pairs->data = data;
    pairs->size = size;
    pairs->capacity = capacity;
}

void rename_list_save_pending(struct rename_list* list, struct rename_pairs* out)
{
    rename_pairs_clear(out);
    rename_pairs_swap(list, out);
}

bool rename_list_commit_saved(struct rename_list* list, struct rename_pairs* saved, const struct options* options)
{
    rename_pairs_swap(list, saved);
    const bool resolved = rename_list_commit(list, options);
    rename_pairs_swap(list, saved);
    if (resolved)
        rename_pairs_clear(saved);
    return resolved;
}

void rename_pairs_clear(_Clear struct rename_pairs* p)
{
    for (int i = 0; i < p->size; i++)
    {
        rename_item_free(&p->data[i].item); //lint 33
        rename_item_free(&p->data[i].declaration); //lint 33
    }
    free(p->data); //lint 29 29
    p->data = NULL;
    p->size = 0;
    p->capacity = 0;
}

