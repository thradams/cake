/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

/*

   1 - The initial input is a string.
   2 - This string is transformed into a linked list of tokens

   ┌───┐   ┌───┐   ┌───┐   ┌───┐
   │   ├──►│   ├──►│   ├──►│   │──► NULL
   └───┘   └───┘   └───┘   └───┘

   The list is then expanded via includes and macros by the preprocessor.


   ┌───┐                  ┌───┐   ┌───┐   ┌───┐
   │   ├──────┐           │   ├──►│x  ├──►│x  │ ──► NULL   Level 0
   └───┘      │           └───┘   └───┘   └───┘
            ┌─▼─┐   ┌───┐   ▲
            │   ├───┤   ├───┘  (includes)                  Level 1
            └───┘   └───┘


    Each item in the list has additional properties:

    level          : An integer indicating the inclusion depth.

    bmacroexpanded: A boolean indicating whether the token was generated
                    from macro expansion.

    bfinal        : A boolean indicating whether the token is the
                    final, the one seen by the parser.

*/
#pragma safety enable


#include "cake_compat.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <stdbool.h>
#include <assert.h>
#include <stdlib.h>
#include <stddef.h>
#include <assert.h>
#include <time.h>
#include "console.h"
#include "hashmap.h"
#include "osstream.h"
#include "fs.h"

#include "error.h"
#include "pre_expressions.h"
#include "json.h"
#include "tokenizer.h"

#ifdef _WIN32
#include <Windows.h>
#endif

#if defined _MSC_VER && !defined __POCC__
#include <crtdbg.h>
#include <debugapi.h>
#endif


/*
  Includes tokens that are not necessary for compilation
  at second level of includes
  If a message needs to print location on includes is this necessary? TODO
  TODO create a variable do remove tokens from disabled blocks
*/
static int CAKE_INCLUDE_EXTRA_TOKENS = 1;


#define CAKE_MAX_INCLUDE_DEPTH 200

///////////////////////////////////////////////////////////////////////////////
void naming_convention_macro(struct preprocessor_ctx* ctx, const struct token* token);
///////////////////////////////////////////////////////////////////////////////

static bool is_builtin_macro(const char* name);

struct macro_parameter
{
    const char* _Notnull _Owner name;
    struct macro_parameter* _Owner next;
};

struct macro
{
    const struct token* p_name_token;
    const char* _Notnull _Owner name;
    struct token_list replacement_list; /*copy*/
    struct macro_parameter* _Owner parameters;
    bool is_function;
    bool used; /* expanded or tested (#ifdef, #ifndef, defined) */
    bool def_macro;
};

void macro_delete(_Dtor struct macro* _Owner _Opt macro);
bool macro_is_same(const struct macro* macro_a, const struct macro* macro_b);

void include_dir_list_destroy(_Dtor struct include_dir_list* list)
{
    struct include_dir* _Owner p = list->head;
    while (p)
    {
        struct include_dir* _Owner next = p->next;
        free(p->path);
        free(p);
        p = next;
    }
}

void preprocessor_ctx_destroy(_Dtor struct preprocessor_ctx* p)
{
    hashmap_destroy(&p->macros);
    include_dir_list_destroy(&p->include_dir);
    hashmap_destroy(&p->pragma_once_map);
    hashmap_destroy(&p->copy_headers);
    token_list_destroy(&p->input_list);
}

struct token_list preprocessor(struct preprocessor_ctx* ctx, struct token_list* input_list, int level);

static void tokenizer_diagnostic(enum diagnostic_id w, struct tokenizer_ctx* ctx, const struct stream* stream, const char* fmt, ...)
{
    if (options_diagnostic_is_muted(&ctx->options, w))
        return;

    const bool color_enabled = !ctx->options.color_disabled;

    bool is_error = options_diagnostic_is_error(&ctx->options, w);
    bool is_warning = options_diagnostic_is_warning(&ctx->options, w);
    //bool is_note = options_diagnostic_is_note(&ctx->options, w);
    if (is_error)
    {
        ctx->n_errors++;
    }
    else if (is_warning)
    {
        ctx->n_warnings++;
    }

    char buffer[200] = { 0 };

    va_list args = { 0 };
    va_start(args, fmt);
    /*int n =*/ vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    print_position(stream->path, stream->line, stream->col, ctx->options.diagnostic_ouput_format, color_enabled, false);
    if (ctx->options.diagnostic_ouput_format == DIAGNOSTIC_OUTPUT_FORMAT_MSVC)
    {
        printf("warning %d: %s\n", w, buffer);
    }
    else
    {
        if (is_error)
        {
            if (color_enabled)
                printf(LIGHTRED "error " WHITE "%d: %s\n", w, buffer);
            else
                printf("error %d: %s\n", w, buffer);
        }
        else if (is_warning)
        {
            if (color_enabled)
                printf(LIGHTMAGENTA "warning " WHITE "%d: %s\n", w, buffer);
            else
                printf("warning %d: %s\n", w, buffer);
        }
    }
}

void pre_unexpected_end_of_file(const struct token* _Opt p_token, struct preprocessor_ctx* ctx)
{
    preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                            ctx,
                            p_token,
                            "unexpected end of file");
}

bool preprocessor_diagnostic(enum diagnostic_id w, struct preprocessor_ctx* ctx, const struct token* _Opt p_token_opt, const char* fmt, ...)
{
    struct marker marker = { 0 };

    if (p_token_opt == NULL) return false;

    if (options_diagnostic_is_muted(&ctx->options, w))
        return false;

    marker.file = p_token_opt->token_origin ? p_token_opt->token_origin->lexeme : "";
    marker.line = p_token_opt->line;
    marker.start_col = p_token_opt->col;
    marker.end_col = p_token_opt->col;
    marker.p_token_caret = p_token_opt;

    /*warnings inside headers are ignored*/
    const bool included_file_location = p_token_opt->level > 0;

    bool is_error = options_diagnostic_is_error(&ctx->options, w);
    bool is_warning = options_diagnostic_is_warning(&ctx->options, w);
    bool is_note = options_diagnostic_is_note(&ctx->options, w);

    if (!is_error && !is_warning && !is_note && w != W_LOCATION)
    {
        return false;
    }

    if (w != W_LOCATION && !is_error && included_file_location)
    {
        //notes and warnings inside included files are neither counted nor printed
        return false;
    }

    if (is_error)
    {
        ctx->n_errors++;
    }
    else if (is_warning)
    {
        ctx->n_warnings++;
    }

    const bool color_enabled = !ctx->options.color_disabled;
    print_position(marker.file, marker.line, marker.start_col, ctx->options.diagnostic_ouput_format, color_enabled, included_file_location || options_is_report_mode(&ctx->options));

    char buffer[200] = { 0 };

    va_list args = { 0 };

    va_start(args, fmt);
    /*int n =*/ vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);

    if (ctx->options.diagnostic_ouput_format == DIAGNOSTIC_OUTPUT_FORMAT_MSVC)
    {
        if (is_warning)
            printf("warning %d: %s\n", w, buffer);
        else if (is_error)
            printf("error %d: %s\n", w, buffer);
        else if (is_note)
            printf("note: " "%s\n", buffer);

        print_line_and_token(&marker, color_enabled);
    }
    else
    {
        if (is_error)
        {
            if (color_enabled)
                printf(LIGHTRED "error " WHITE "%d: %s\n" COLOR_RESET, w, buffer);
            else
                printf("error " "%d: %s\n", w, buffer);
        }
        else if (is_warning)
        {
            if (color_enabled)
                printf(LIGHTMAGENTA "warning " WHITE "%d: %s\n" COLOR_RESET, w, buffer);
            else
                printf("warning " "%d: %s\n", w, buffer);
        }
        else if (is_note)
        {
            if (color_enabled)
                printf(LIGHTCYAN "note: " WHITE "%s\n" COLOR_RESET, buffer);
            else
                printf("note: " "%s\n", buffer);
        }

        print_line_and_token(&marker, color_enabled);

    }

    return true;
}

struct include_dir* include_dir_add(struct include_dir_list* list, const char* path)
{
    try
    {
        struct include_dir* _Owner p_new_include_dir = calloc(1, sizeof * p_new_include_dir);
        if (p_new_include_dir == NULL)
            throw;


        char normalized[FS_MAX_PATH] = { 0 };
        snprintf(normalized, sizeof normalized, "%s", path);
        path_normalize(normalized);

        size_t len = strlen(normalized);
        if (len == 0)
        {
            free(p_new_include_dir);
            throw;
        }

        if (normalized[len - 1] == '\\')
        {
            //windows path format ending with \ .
            const char* _Owner temp = strdup(normalized);
            if (temp == NULL)
            {
                free(p_new_include_dir);
                throw;
            }
            p_new_include_dir->path = temp;
        }
        else if (normalized[len - 1] != '/')
        {
            /*
              not ending with \, we add it
            */
            const char* _Owner temp = calloc(len + 2, sizeof(char));
            if (temp == NULL)
            {
                free(p_new_include_dir);
                throw;
            }

            p_new_include_dir->path = temp;
            snprintf((char*)p_new_include_dir->path, len + 2, "%s/", normalized);
        }
        else
        {
            const char* _Owner temp = strdup(normalized);
            if (temp == NULL)
            {
                free(p_new_include_dir);
                throw;
            }
            p_new_include_dir->path = temp;
        }

        if (list->head == NULL)
        {
            list->head = p_new_include_dir;
            list->tail = p_new_include_dir;
        }
        else
        {
            assert(list->tail != NULL && list->tail->next == NULL);
            list->tail->next = p_new_include_dir; //lint 26 33
            list->tail = p_new_include_dir;
        }
        return list->tail;
    }
    catch
    {

    }
    return NULL;
}

/*
  We must ensure we have always the same representation for path when searching and inserting
  at pragma once map
*/

static void pragma_once_add(struct preprocessor_ctx* ctx, const char* path)
{
    //FAILING ON EMSCRIPT
    //_Assert(path_is_absolute(path));
    //_Assert(path_is_normalized(path));
    struct hash_item_set item = { 0 };
    item.number = 1;
    hashmap_set(&ctx->pragma_once_map, path, &item /*in out*/);
    hash_item_set_destroy(&item);
}

static void copy_headers_add(struct preprocessor_ctx* ctx, const char* path)
{
    struct hash_item_set item = { 0 };
    item.number = 1;
    hashmap_set(&ctx->copy_headers, path, &item /*in out*/);
    hash_item_set_destroy(&item);
}

static bool pragma_once_already_included(const struct preprocessor_ctx* ctx, const char* path)
{
    //FAILING ON EMSCRIPT
    //_Assert(path_is_absolute(path));
    //_Assert(path_is_normalized(path));
    return hashmap_find_const(&ctx->pragma_once_map, path) != NULL;
}

const char* _Owner find_and_read_include_file(struct preprocessor_ctx* ctx,
                                                   const char* path, /*as in include*/
                                                   const char* current_file_dir, /*this is the dir of the file that includes*/
                                                   const char* current_file_full_path, /*full path of the file containing the #include/#include_next - used to resolve #include_next's starting point; may be empty when include_next is false*/
    bool is_angle_bracket_form,
    bool* p_already_included, /*out file already included pragma once*/
                                                   char full_path_out[], /*this is the final full path of the file*/
                                                   int full_path_out_size,
    bool include_next)
{
    char newpath[200] = { 0 };
    full_path_out[0] = '\0';

    if (path_is_absolute(path))
    {
        snprintf(newpath, sizeof newpath, "%s", path);
        path_normalize(newpath);
        if (pragma_once_already_included(ctx, newpath))
        {
            *p_already_included = true;
            return NULL;
        }

        char* _Owner content = read_file(newpath, true);
        if (content != NULL)
        {
            snprintf(full_path_out, full_path_out_size, "%s", path);
            return content;
        }
        return NULL;
    }

    char* _Owner content = NULL;

    if (!is_angle_bracket_form)
    {
        /*
          For the angle-bracket form #include <file>, the preprocessor’s default
          behavior is to look only in the standard system directories.
        */

        //https://gcc.gnu.org/onlinedocs/cpp/Search-Path.html
        //https://learn.microsoft.com/en-us/cpp/preprocessor/hash-include-directive-c-cpp?view=msvc-170

        snprintf(newpath, sizeof newpath, "%s/%s", current_file_dir, path);

#ifdef __EMSCRIPTEN__
        /*realpath returns empty on emscriptem*/
        snprintf(full_path_out, full_path_out_size, "%s", newpath);
#else
        if (!realpath(newpath, full_path_out))
            full_path_out[0] = '\0';
#endif

        path_normalize(full_path_out);

        if (pragma_once_already_included(ctx, full_path_out))
        {
            *p_already_included = true;
            return NULL;
        }

        if (full_path_out[0] != '\0')
        {
            content = read_file(full_path_out, true);
        }
        if (content != NULL)
            return content;
    }

    /*
       Searching on include directories
    */
    struct include_dir* search_start = ctx->include_dir.head;

    if (include_next)
    {
        struct include_dir* best_match = NULL;
        size_t best_match_len = 0;

        if (current_file_full_path != NULL && current_file_full_path[0] != '\0')
        {
            for (struct include_dir* p = ctx->include_dir.head; p; p = p->next)
            {
                size_t plen = strlen(p->path);
                if (plen > 0 &&
                    plen > best_match_len &&
                    strncmp(current_file_full_path, p->path, plen) == 0)
                {
                    best_match = p;
                    best_match_len = plen;
                }
            }
        }

        if (best_match != NULL)
        {
            /* resume right after the directory the current file came from */
            search_start = best_match->next;
        }
        else
        {
            /*
              Could not determine which include directory produced the
              current file
            */
            search_start = ctx->include_dir.head;
        }
    }

    struct include_dir* current = search_start;
    while (current)
    {
        size_t len = strlen(current->path);
        const char* separator = current->path[len - 1] == '/' ? "" : "/";
        snprintf(newpath, sizeof newpath, "%s%s%s", current->path, separator, path);

#ifdef __EMSCRIPTEN__
        /*realpath returns empty on emscriptem*/
        snprintf(full_path_out, full_path_out_size, "%s", newpath);
#else
        if (!realpath(newpath, full_path_out))
        {
            full_path_out[0] = '\0';

            /*
                macOS framework layout: <CoreFoundation/CFBase.h> lives at
                dir/CoreFoundation.framework/Headers/CFBase.h - the first
                path component names the framework.
            */
            const char* slash = strchr(path, '/');
            if (slash != NULL)
            {
                snprintf(newpath, sizeof newpath, "%s%s%.*s.framework/Headers/%s",
                         current->path, separator, (int)(slash - path), path, slash + 1);
                if (!realpath(newpath, full_path_out))
                    full_path_out[0] = '\0';
            }
        }
#endif

        path_normalize(full_path_out);
        if (pragma_once_already_included(ctx, full_path_out))
        {
            *p_already_included = true;
            return NULL;
        }

        content = read_file(full_path_out, true);
        if (content != NULL)
        {
            return content;
        }
        current = current->next;
    }
    full_path_out[0] = '\0';
    return NULL;
}

/*used to check recursion*/
struct macro_expanded
{
    const char* _Notnull name;
    struct macro_expanded* p_previous;
};

void add_macro(struct preprocessor_ctx* ctx, const char* name)
{
    try
    {
        char* _Owner name_local = strdup(name);
        if (name_local == NULL)
        {
            throw;
        }

        struct macro* _Owner macro = calloc(1, sizeof * macro);
        if (macro == NULL)
        {
            free(name_local);
            throw;
        }

        macro->name = name_local;
        struct hash_item_set item = { .p_macro = macro };
        hashmap_set(&ctx->macros, name, &item);
        hash_item_set_destroy(&item);
    }
    catch
    {
    }
}

struct macro_argument
{
    /*the parameter this argument is associated with*/
    struct macro_parameter* macro_parameter;
    struct token_list tokens;

    /*
      https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3457.htm#number-of-expansions
      For each such parameter this expansion is performed exactly once.
      Cached per argument (not per parameter) because nested invocations
      of the same macro must not share the cache.
    */
    struct token_list expanded_list;
    bool already_expanded;

    struct macro_argument* _Owner next; /*linked list*/
};

void macro_argument_delete(struct macro_argument* _Owner _Opt p);

struct token_list copy_argument_list_tokens(struct token_list* list)
{
    // Makes a copy of the tokens, trimming the beginning and end
    // Any space, comments, etc., will become a single space
    struct token_list r = { 0 };
    struct token* current = list->head; /*null is fine*/

    /* skip all leading whitespace */
    while (current &&
        (token_is_blank(current) ||
            current->type == TK_NEWLINE))
    {
        current = current->next;
    }

    /* Remove leading space flag if present */
    bool is_first = true;

    for (; current;)
    {
        if (current && (token_is_blank(current) ||
            current->type == TK_NEWLINE))
        {
            if (current == list->tail)
                break;

            current = current->next;
            continue;
        }

        if (current == NULL)
            break;

        struct token* token = token_list_clone_and_add(&r, current);
        if (token == NULL)
            break; /* out of memory */

        if (token->flags & TK_FLAG_HAS_NEWLINE_BEFORE)
        {
            token->flags = token->flags & ~TK_FLAG_HAS_NEWLINE_BEFORE;
            token->flags |= TK_FLAG_HAS_SPACE_BEFORE;
        }
        if (is_first)
        {
            token->flags = token->flags & ~TK_FLAG_HAS_SPACE_BEFORE;
            token->flags = token->flags & ~TK_FLAG_HAS_NEWLINE_BEFORE;
            is_first = false;
        }
        remove_line_continuation(token->lexeme);

        if (current == list->tail)
            break;

        current = current->next;
    }

    return r;
}

void macro_argument_delete(struct macro_argument* _Owner _Opt p)
{
    if (p)
    {
        assert(p->next == NULL);
        token_list_destroy(&p->tokens);
        token_list_destroy(&p->expanded_list);
        free(p); //lint 29 assert line 673
    }
}

struct token_list copy_argument_list(struct macro_argument* p_macro_argument)
{
    try
    {
        struct token_list list = copy_argument_list_tokens(&p_macro_argument->tokens);
        if (list.head == NULL)
        {
            /*it's never empty...if puts a TK PLACEMARKER*/
            struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
            if (p_new_token == NULL) throw;

            char* _Owner temp = strdup("");
            if (temp == NULL)
            {
                token_delete(p_new_token);
                throw;
            }

            p_new_token->lexeme = temp;
            p_new_token->type = TK_PLACEMARKER;
            token_list_add(&list, p_new_token);
        }
        return list;
    }
    catch
    {
    }

    struct token_list empty = { 0 };
    return empty;
}

struct macro_argument_list
{
    struct token_list tokens;
    struct macro_argument* _Owner head;
    struct macro_argument* tail;
};

void macro_argument_list_destroy(_Dtor struct macro_argument_list* list)
{
    token_list_destroy(&list->tokens);
    struct macro_argument* _Owner p = list->head;
    while (p)
    {
        struct macro_argument* _Owner next = p->next;
        p->next = NULL;
        macro_argument_delete(p);
        p = next;
    }
}

struct macro_argument* find_macro_argument_by_name(struct macro_argument_list* parameters, const char* name)
{
    /*
     * The arguments are collected in the macro expansion and each one (except ...)
     * is associated with one of the macro parameters.
     */
    struct macro_argument* p_macro_argument = parameters->head;
    while (p_macro_argument)
    {
        if (p_macro_argument->macro_parameter && strcmp(p_macro_argument->macro_parameter->name, name) == 0)
        {
            return p_macro_argument;
        }
        p_macro_argument = p_macro_argument->next;
    }
    return NULL;
}

void argument_list_add(struct macro_argument_list* list, struct macro_argument* _Owner pnew)
{
    assert(pnew->next == NULL);
    if (list->head == NULL)
    {
        list->head = pnew;
        assert(list->tail == NULL);
        list->tail = pnew;
    }
    else
    {
        assert(list->tail != NULL && list->tail->next == NULL);
        list->tail->next = pnew; //lint 26 33
        list->tail = pnew;
    }
}

void macro_parameters_delete(_Dtor struct macro_parameter* _Owner _Opt parameters)
{
    struct macro_parameter* _Owner p = parameters;
    while (p)
    {
        struct macro_parameter* _Owner p_next = p->next;
        free(p->name);
        free(p);
        p = p_next;
    }
}

bool macro_is_same(const struct macro* macro_a, const struct macro* macro_b)
{
    if (macro_a->is_function != macro_b->is_function)
        return false;

    if (strcmp(macro_a->name, macro_b->name) != 0)
        return false;

    if (!token_list_is_equal(&macro_a->replacement_list, &macro_b->replacement_list))
        return false;

    const struct macro_parameter* p_a = macro_a->parameters;
    const struct macro_parameter* p_b = macro_b->parameters;
    while (p_a && p_b)
    {
        if (strcmp(p_a->name, p_b->name) != 0)
            return false;

        p_a = p_a->next;
        p_b = p_b->next;
    }

    return p_a == NULL && p_b == NULL;
}
void macro_delete(struct macro* _Owner _Opt macro)
{
    if (macro)
    {
        token_list_destroy(&macro->replacement_list);

        struct macro_parameter* _Owner p_macro_parameter = macro->parameters;
        while (p_macro_parameter)
        {
            struct macro_parameter* _Owner p_next = p_macro_parameter->next;
            free(p_macro_parameter->name);
            free(p_macro_parameter);
            p_macro_parameter = p_next;
        }

        free(macro->name);
        free(macro);
    }
}

struct macro* find_macro(const struct preprocessor_ctx* ctx, const char* name)
{
    struct map_entry* p_entry = hashmap_find(&ctx->macros, name);
    if (p_entry == NULL)
        return NULL;

    return p_entry->data.p_macro;
}

void stream_match(struct stream* stream)
{
    if (stream->current[0] == '\n')
    {
        stream->line++;
        stream->col = 1;
    }
    else
    {
        stream->col++;
    }

    if (stream->current[0] == '\0')
        return;
    stream->current++;

    while (stream->current[0] == '\\' &&
        (stream->current[1] == '\n' ||
            (stream->current[1] == '\r' && stream->current[2] == '\n')
            ))
    {
        /*
            2. Each instance of a backslash character (\) immediately followed by a new-line character is
            deleted, splicing physical source lines to form logical source lines. Only the last backslash on
            any physical source line shall be eligible for being part of such a splice. A source file that is
            not empty shall end in a new-line character, which shall not be immediately preceded by a
            backslash character before any such splicing takes place.
        */
        if (stream->current[1] == '\r' && stream->current[2] == '\n')
        {
            stream->current++; // 
            stream->current++; // r 
            stream->current++; // n
        }
        else
        {
            stream->current++;
            stream->current++; // n
        }

        stream->line++;
        stream->col = 1;

        stream->line_continuation_count++;
    }

}

int is_nondigit(const struct stream* p)
{
    /*
    nondigit: one of
     _ a b c d e f g h i j k l m
     n o p q r s t u v w x y z
     A B C D E F G H I J K L M
     N O P Q R S T U V W X Y Z
    */
    return (p->current[0] >= 'a' && p->current[0] <= 'z') ||
        (p->current[0] >= 'A' && p->current[0] <= 'Z') ||
        (p->current[0] == '_') || (p->current[0] == '$');

    /*
      From the standard:

      It is implementation-defined
      if a $ (U+0024, DOLLAR SIGN) may be used as a nondigit character.

      MSVC uses $
    */
}

enum token_type is_punctuator(struct stream* stream)
{
    enum token_type type = TK_NONE;
    /*
     punctuator: one of
      [ ] ( ) { } . ->
      ++ -- & * + - ~ !
      / % << >> < > <= >= == != ^ | && ||
      ? : :: ; ...
      = *= /= %= += -= <<= >>= &= ^= |=
      , # ##
      <: :> <% %> %: %:%:
    */
    switch (stream->current[0])
    {
    case '[':
        type = '[';
        stream_match(stream);
        break;
    case ']':
        type = ']';
        stream_match(stream);
        break;
    case '(':
        type = '(';
        stream_match(stream);
        break;
    case ')':
        type = ')';
        stream_match(stream);
        break;
    case '{':
        type = '{';
        stream_match(stream);
        break;
    case '}':
        type = '}';
        stream_match(stream);
        break;
    case ';':
        type = ';';
        stream_match(stream);
        break;
    case ',':
        type = ',';
        stream_match(stream);
        break;
    case '!':
        type = '!';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '!=';
            stream_match(stream);
        }
        break;
    case ':':
        type = ':';
        stream_match(stream);
        if (stream->current[0] == ':')
        {
            type = '::';
            stream_match(stream);
        }
        break;
    case '~':
        type = '~';
        stream_match(stream);
        break;
    case '?':
        type = '?';
        stream_match(stream);
        break;
    case '/':
        type = '/';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '/=';
            stream_match(stream);
        }
        break;
    case '*':
        type = '*';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '*=';
            stream_match(stream);
        }
        break;
    case '%':
        type = '%';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '%=';
            stream_match(stream);
        }
        break;
    case '-':
        type = '-';
        stream_match(stream);
        if (stream->current[0] == '>')
        {
            type = '->';
            stream_match(stream);
        }
        else if (stream->current[0] == '-')
        {
            type = '--';
            stream_match(stream);
        }
        else if (stream->current[0] == '=')
        {
            type = '-=';
            stream_match(stream);
        }
        break;
    case '|':
        type = '|';
        stream_match(stream);
        if (stream->current[0] == '|')
        {
            type = '||';
            stream_match(stream);
        }
        else if (stream->current[0] == '=')
        {
            type = '|=';
            stream_match(stream);
        }
        break;
    case '+':
        type = '+';
        stream_match(stream);
        if (stream->current[0] == '+')
        {
            type = '++';
            stream_match(stream);
        }
        else if (stream->current[0] == '=')
        {
            type = '+=';
            stream_match(stream);
        }
        break;
    case '=':
        type = '=';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '==';
            stream_match(stream);
        }
        break;
    case '^':
        type = '^';
        stream_match(stream);
        if (stream->current[0] == '=')
        {
            type = '^=';
            stream_match(stream);
        }
        break;
    case '&':
        type = '&';
        stream_match(stream);
        if (stream->current[0] == '&')
        {
            type = '&&';
            stream_match(stream);
        }
        else if (stream->current[0] == '=')
        {
            type = '&=';
            stream_match(stream);
        }
        break;
    case '>':
        type = '>';
        stream_match(stream);
        if (stream->current[0] == '>')
        {
            type = '>>';
            stream_match(stream);
            if (stream->current[0] == '=')
            {
                type = '>>=';
                stream_match(stream);
            }
        }
        else if (stream->current[0] == '=')
        {
            type = '>=';
            stream_match(stream);
        }

        break;
    case '<':
        type = '<';
        stream_match(stream);
        if (stream->current[0] == '<')
        {
            type = '<<';
            stream_match(stream);
            if (stream->current[0] == '=')
            {
                type = '<<=';
                stream_match(stream);
            }
        }
        else if (stream->current[0] == '=')
        {
            type = '<=';
            stream_match(stream);
        }
        break;
    case '#':
        type = '#';
        stream_match(stream);
        if (stream->current[0] == '#')
        {
            type = '##';
            stream_match(stream);
        }
        break;
    case '.':
        type = '.';
        stream_match(stream);
        if (stream->current[0] == '.' && stream->current[1] == '.')
        {
            type = '...';
            stream_match(stream);
            stream_match(stream);
        }
        break;
    }
    return type;
}

struct token* _Owner new_token(const char* lexeme_head, const char* lexeme_tail, enum token_type type)
{
    struct token* _Owner p_new_token = NULL;

    try
    {
        p_new_token = calloc(1, sizeof * p_new_token);
        if (p_new_token == NULL) throw;

        size_t sz = lexeme_tail - lexeme_head;
        char* _Owner temp = calloc(sz + 1, sizeof(char));
        if (temp == NULL) throw;

        p_new_token->lexeme = temp;
        p_new_token->type = type;
        memcpy(p_new_token->lexeme, lexeme_head, sz); /* calloc already ended it with 0 */
    }
    catch
    {
        token_delete(p_new_token);
        p_new_token = NULL;
    }
    return p_new_token;
}

struct token* _Owner identifier(struct stream* stream)
{
    const char* start = stream->current;
    stream_match(stream);
    /*
    identifier:
      identifier-nondigit
      identifier identifier-nondigit
      identifier digit

    identifier-nondigit:
      nondigit
      universal-character-name
      other implementation-defined characters
    */
    while (is_nondigit(stream) || is_digit(stream))
    {
        stream_match(stream);
    }

    struct token* _Owner p_new_token = new_token(start, stream->current, TK_IDENTIFIER);

    return p_new_token;
}

static bool is_valid_scape_sequence(char c)
{
    switch (c)
    {
    case '\'':
    case '"':
    case '?':
    case '\\':
    case 'a':
    case 'b':
    case 'f':
    case 'n':
    case 'r':
    case 't':
    case 'v':
    case 'x':
    case 'u':
    case 'U':
    case '\n':
    case '\r':
    case '\0': /*unterminated - already reported by the caller*/
        return true;
    default:
        if (c >= '0' && c <= '7')
            return true;
        break;
    }

    return false;
}

static bool first_of_character_constant(const struct stream* stream)
{
    return stream->current[0] == '\'' ||
        (stream->current[0] == 'u' && stream->current[1] == '8' && stream->current[2] == '\'') ||
        (stream->current[0] == 'u' && stream->current[1] == '\'') ||
        (stream->current[0] == 'U' && stream->current[1] == '\'') ||
        (stream->current[0] == 'L' && stream->current[1] == '\'');
}

struct token* _Owner character_constant(struct tokenizer_ctx* ctx, struct stream* stream)
{
    const char* start = stream->current;

    /*
      encoding-prefix: one of
       u8 u U L
    */
    if (stream->current[0] == 'u')
    {
        stream_match(stream);
        if (stream->current[0] == '8')
            stream_match(stream);
    }
    else if (stream->current[0] == 'U' ||
        stream->current[0] == 'L')
    {
        stream_match(stream);
    }

    stream_match(stream); //"

    if (stream->current[0] == '\'')
    {
        tokenizer_diagnostic(C_ERROR_TOKENIZER_EMPTY_CHARACTER_CONSTANT, ctx, stream, "empty character constant");
    }

    while (stream->current[0] != '\'')
    {
        if (stream->current[0] == '\\')
        {
            if (!is_valid_scape_sequence(stream->current[1]))
            {
                tokenizer_diagnostic(W_UNKNOWN_ESCAPE_SEQUENCE, ctx, stream,
                                     "unrecognized character escape sequence '\\%c'", stream->current[1]);
            }
            stream_match(stream);
            stream_match(stream);
        }
        else
            stream_match(stream);

        if (stream->current[0] == '\0' ||
            stream->current[0] == '\n')
        {
            tokenizer_diagnostic(C_ERROR_TOKENIZER_MISSING_TERMINATING, ctx, stream, "missing terminating ' character");
            break;
        }
    }
    stream_match(stream);
    struct token* _Owner p_new_token = new_token(start, stream->current, TK_CHAR_CONSTANT);
    return p_new_token;
}

static bool first_of_string_literal(const struct stream* stream)
{
    /*
    string-literal:
    encoding_prefix_opt " s-char-sequenceopt "

    encoding_prefix:
    u8
    u
    U
    L
    */

    return stream->current[0] == '"' ||
        (stream->current[0] == 'u' && stream->current[1] == '8' && stream->current[2] == '"') ||
        (stream->current[0] == 'u' && stream->current[1] == '"') ||
        (stream->current[0] == 'U' && stream->current[1] == '"') ||
        (stream->current[0] == 'L' && stream->current[1] == '"');
}

struct token* _Owner string_literal(struct tokenizer_ctx* ctx, struct stream* stream)
{
    const char* start = stream->current;

    /*encoding_prefix_opt*/
    if (stream->current[0] == 'u')
    {
        stream_match(stream);
        if (stream->current[0] == '8')
            stream_match(stream);
    }
    else if (stream->current[0] == 'U' ||
        stream->current[0] == 'L')
    {
        stream_match(stream);
    }

    stream_match(stream); //"

    while (stream->current[0] != '"')
    {
        if (stream->current[0] == '\0' ||
            stream->current[0] == '\n')
        {
            /* still a token up to the end of the line: -complete reads #include "partial */
            tokenizer_diagnostic(C_ERROR_TOKENIZER_MISSING_TERMINATING_QUOTE, ctx, stream, "missing terminating \" character");
            break;
        }

        if (stream->current[0] == '\\')
        {
            if (!is_valid_scape_sequence(stream->current[1]))
            {
                tokenizer_diagnostic(W_UNKNOWN_ESCAPE_SEQUENCE, ctx, stream,
                                     "unrecognized character escape sequence '\\%c'", stream->current[1]);
            }
            stream_match(stream);
            stream_match(stream);
        }
        else
            stream_match(stream);
    }
    if (stream->current[0] == '"')
        stream_match(stream);
    return new_token(start, stream->current, TK_STRING_LITERAL);
}

static struct token* _Owner ppnumber(struct stream* stream)
{
    /*
     pp-number:
      digit
      . digit
      pp-number identifier-continue
      pp-number ’ digit
      pp-number ’ nondigit
      pp-number e sign
      pp-number E sign
      pp-number p sign
      pp-number P sign
      pp-number .
    */

    /*
     identifier-continue:
       digit
       nondigit
       XID_Continue character
       universal-character-name of class XID_Continue
    */

    const char* start = stream->current;
    if (is_digit(stream))
    {
        stream_match(stream); //digit
    }
    else if (stream->current[0] == '.')
    {
        stream_match(stream); //.
        stream_match(stream); //digit
    }
    else
    {
        assert(false);
    }

    for (;;)
    {
        if (stream->current[0] == '\'')
        {
            struct stream peek = *stream;
            peek.current = stream->current + 1;

            if (is_digit(&peek) || is_nondigit(&peek))
            {
                stream_match(stream); //'
                stream_match(stream); //digit or nondigit
            }
            else
            {
                break;
            }
        }
        else if ((stream->current[0] == 'e' ||
            stream->current[0] == 'E' ||
            stream->current[0] == 'p' ||
            stream->current[0] == 'P') &&
            (stream->current[1] == '+' || stream->current[1] == '-'))
        {
            stream_match(stream); //e E  p P
            stream_match(stream); //sign
        }
        else if (stream->current[0] == '.')
        {
            stream_match(stream); //.
        }
        else if (is_digit(stream) || is_nondigit(stream))
        {
            ////identifier-continue
            /*
            * OBS test for is_nondigit must be AFTER
            * test for e E p P
            */
            stream_match(stream); //nondigit
        }
        else
        {
            break;
        }
    }
    struct token* _Owner p_new_token = new_token(start, stream->current, TK_PPNUMBER);

    return p_new_token;
}

struct token_list embed_tokenizer(struct preprocessor_ctx* ctx,
    const struct token* position,
                                  const char* filename_opt,
                                  int level, enum token_flags addflags,
                                  long long limit, /* -1 no limit */
                                  int* p_count /*out number of elements*/)
{
    struct token_list list = { 0 };
    *p_count = 0;

    FILE* _Owner file = NULL;

    bool b_first = true;
    int line = 1;
    int col = 1;
    int count = 0;
    try
    {
#ifndef MOCKFILES
        file = (FILE *)fopen(filename_opt, "rb");
        if (file == NULL)
        {
            preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, position, "file '%s' not found", filename_opt);
            throw;
        }
#else
        /*web versions only text files that are included*/
        char full_path[FS_MAX_PATH] = { 0 };
        snprintf(full_path, sizeof full_path, "c:/%s", filename_opt);
        char* textfile = read_file(full_path, true);
        if (textfile == NULL)
        {
            preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, position, "file '%s' not found", filename_opt);
            throw;
        }

        const char* pch = textfile;
#endif

        unsigned char ch = 0;
#ifndef MOCKFILES
        while (fread(&ch, 1, 1, file))
        {
#else
        while (*pch)
        {
            ch = *pch;
            pch++;
#endif
            if (limit >= 0 && count >= limit)
                break;

            if (b_first)
            {
                b_first = false;
            }
            else
            {
                char b[] = ",";
                struct token* _Owner p_new_token = new_token(b, &b[1], TK_COMMA);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->flags |= addflags;
                p_new_token->level = level;
                p_new_token->token_origin = position;
                p_new_token->line = line;
                p_new_token->col = col;
                token_list_add(&list, p_new_token);

                if (count > 0 && count % 25 == 0)
                {
                    /*new line*/
                    char newline[] = "\n";
                    struct token* _Owner p_new3 = new_token(newline, &newline[1], TK_NEWLINE);
                    if (p_new3 == NULL)
                    {
                        throw;
                    }

                    p_new3->level = level;
                    p_new3->token_origin = position;
                    p_new3->line = line;
                    p_new3->col = col;
                    token_list_add(&list, p_new3);
                }
            }

            char buffer[30] = { 0 };
            int c = snprintf(buffer, sizeof buffer, "%d", (int)ch);

            struct token* _Owner p_new_token = new_token(buffer, &buffer[c], TK_PPNUMBER);
            if (p_new_token == NULL)
            {
                throw;
            }

            p_new_token->flags |= addflags;
            p_new_token->level = level;
            p_new_token->token_origin = position;
            p_new_token->line = line;
            p_new_token->col = col;
            token_list_add(&list, p_new_token);

            count++;
        }
#ifdef MOCKFILES
        free(textfile);
#endif

        /*new line*/
        char newline[] = "\n";
        struct token* _Owner p_new_token = new_token(newline, &newline[1], TK_NEWLINE);
        if (p_new_token == NULL)
        {
            throw;
        }

        p_new_token->level = level;
        p_new_token->token_origin = position;
        p_new_token->line = line;
        p_new_token->col = col;
        token_list_add(&list, p_new_token);

        assert(list.head != NULL);
        *p_count = count;
        }
    catch
    {
    }

    if (file)
        fclose(file);

    return list;
    }

static bool set_sliced_flag(const struct stream* stream, struct token* p_new_token)
{
    if (stream->line_continuation_count > 0)
    {
        p_new_token->flags |= TK_FLAG_LINE_CONTINUATION;
        if (stream->line_continuation_count == 1)
        {
            size_t l = strlen(p_new_token->lexeme);
            if (p_new_token->lexeme[l - 1] == '\n')
            {
                /*not sliced, line continuation is at end of token*/
            }
            else
            {
                p_new_token->flags |= TK_FLAG_SLICED;
            }
        }
        else
        {
            p_new_token->flags |= TK_FLAG_SLICED;
        }
    }

    return p_new_token->flags & TK_FLAG_SLICED;
}

struct token_list tokenizer(struct tokenizer_ctx* ctx, const char* text, const char* _Opt filename_opt, int level, enum token_flags addflags)
{
    struct token_list list = { 0 };

    struct stream stream =
    {
        .col = 1,
        .line = 1,
        .source = text,
        .current = text,
        .path = filename_opt ? filename_opt : ""
    };

    try
    {
        struct token* p_first = NULL;
        if (filename_opt != NULL)
        {
            const char* begin = filename_opt;
            const char* end = filename_opt + strlen(filename_opt);
            struct token* _Owner p_new = new_token(begin, end, TK_BEGIN_OF_FILE);
            if (p_new == NULL)
                throw;

            path_normalize(p_new->lexeme);
            p_new->level = level;
            p_first = token_list_add(&list, p_new);
        }

        //struct token* current = pFirst;
        bool new_line = true;
        bool has_space = false;
        for (;;)
        {
            const int line = stream.line;
            const int col = stream.col;
            stream.line_continuation_count = 0;

            if (stream.current[0] == '\0')
            {
                stream_match(&stream);
                break;
            }
            if (is_digit(&stream) ||
                (stream.current[0] == '.' && isdigit(stream.current[1])))
            {
                struct token* _Owner p_new_token = ppnumber(&stream);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;
                continue;
            }

            /*
         Tem que vir antes identifier
        */
            if (first_of_string_literal(&stream))
            {
                struct token* _Owner p_new_token = string_literal(ctx, &stream);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                continue;
            }

            if (first_of_character_constant(&stream))
            {
                //TODO if we have ' in the middle then it is not character constant
                struct token* _Owner p_new_token = character_constant(ctx, &stream);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                continue;
            }

            if (is_nondigit(&stream))
            {
                struct token* _Owner p_new_token = identifier(&stream);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;

                new_line = false;
                has_space = false;
                if (set_sliced_flag(&stream, p_new_token))
                {
                    tokenizer_diagnostic(W_TOKEN_SLICED, ctx, &stream, "token split by a line continuation (backslash at end of line)");
                }
                token_list_add(&list, p_new_token);
                continue;
            }

            if (stream.current[0] == ' ' ||
                stream.current[0] == '\t' ||
                stream.current[0] == '\f')
            {
                const char* start = stream.current;
                while (stream.current[0] == ' ' ||
                    stream.current[0] == '\t' ||
                    stream.current[0] == '\f'
                    )
                {
                    stream_match(&stream);
                }
                struct token* _Owner p_new_token = new_token(start, stream.current, TK_BLANKS);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                /* bNewLine = false; */ /* leave as-is */
                has_space = true;

                continue;
            }
            if (stream.current[0] == '/' &&
                stream.current[1] == '/')
            {
                const char* start = stream.current;
                stream_match(&stream);
                stream_match(&stream);
                //line comment
                while (stream.current[0] != '\n')
                {
                    stream_match(&stream);

                    if (stream.current[0] == '\0')
                        break;
                }
                struct token* _Owner p_new_token = new_token(start, stream.current, TK_LINE_COMMENT);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = true;
                has_space = false;

                if (stream.current[0] == '\0')
                    break;

                continue;
            }
            if (stream.current[0] == '/' &&
                stream.current[1] == '*')
            {
                const char* start = stream.current;
                stream_match(&stream);
                stream_match(&stream);
                //line comment
                for (;;)
                {
                    if (stream.current[0] == '*' && stream.current[1] == '/')
                    {
                        stream_match(&stream);
                        stream_match(&stream);
                        break;
                    }
                    else if (stream.current[0] == '\0')
                    {
                        tokenizer_diagnostic(C_ERROR_TOKENIZER_MISSING_END_OF_COMMENT, ctx, &stream, "missing end of comment");
                        break;
                    }
                    else
                    {
                        stream_match(&stream);
                    }
                }

                struct token* _Owner p_new_token = new_token(start, stream.current, TK_COMMENT);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                /*
            * Ignore line splicing inside comments.
            * if you are curious to see when it happens just add
            * set_sliced_flag
            */

                continue;
            }
            if (new_line && stream.current[0] == '#')
            {
                const char* start = stream.current;
                stream_match(&stream);
                struct token* _Owner p_new_token = new_token(start, stream.current, '#');
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                p_new_token->type = TK_PREPROCESSOR_LINE;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                continue;
            }

            if (stream.current[0] == '\n' || stream.current[0] == '\r')
            {
                if (stream.current[0] == '\r' && stream.current[1] == '\n')
                {
                    stream_match(&stream);
                    stream_match(&stream);
                }
                else
                {
                    stream_match(&stream);
                }
                char newline[] = "\n";
                struct token* _Owner p_new_token = new_token(newline, newline + 1, TK_NEWLINE);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = true;
                has_space = false;

                continue;
            }
            const char* start = stream.current;
            enum token_type t = is_punctuator(&stream);
            if (t != TK_NONE)
            {

                struct token* _Owner p_new_token = new_token(start, stream.current, t);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                continue;
            }
            else
            {
                stream_match(&stream);
                struct token* _Owner p_new_token = new_token(start, stream.current, ANY_OTHER_PP_TOKEN);
                if (p_new_token == NULL) throw;

                p_new_token->flags |= has_space ? TK_FLAG_HAS_SPACE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= new_line ? TK_FLAG_HAS_NEWLINE_BEFORE : TK_FLAG_NONE;
                p_new_token->flags |= addflags;

                p_new_token->level = level;
                p_new_token->token_origin = p_first;
                p_new_token->line = line;
                p_new_token->col = col;
                set_sliced_flag(&stream, p_new_token);
                token_list_add(&list, p_new_token);
                new_line = false;
                has_space = false;

                continue;
            }
        }
    }
    catch
    {
    }

    assert(list.head != NULL);
    return list;
}

bool preprocessor_token_ahead_is_identifier(const struct token* _Opt p, const char* lexeme);
struct token_list group_part(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level);
struct token_list group_opt(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
      group:
       group-part
       group group-part
    */

    struct token_list r = { 0 };
    try
    {

        if (token_list_is_empty(input_list))
        {
            return r;
        }
        while (!token_list_is_empty(input_list))
        {
            assert(input_list->head != NULL);

            if (input_list->head->type == TK_PREPROCESSOR_LINE &&
                (preprocessor_token_ahead_is_identifier(input_list->head, "endif") ||
                    preprocessor_token_ahead_is_identifier(input_list->head, "else") ||
                    preprocessor_token_ahead_is_identifier(input_list->head, "elif") ||
                    preprocessor_token_ahead_is_identifier(input_list->head, "elifdef") ||
                    preprocessor_token_ahead_is_identifier(input_list->head, "elifndef"))) //lint 33 assert line 1988
            {
                /*follow of group-part*/
                break;
            }
            else
            {
                struct token_list r2 = group_part(ctx, input_list, is_active, level);
                token_list_append_list(&r, &r2);
                token_list_destroy(&r2);

                /* an error, or -find-definition found the macro */
                if (ctx->n_errors > 0 || ctx->p_find_definition) throw;
            }
        }
    }
    catch
    {
    }

    return r;
}

bool is_never_final(enum token_type type)
{
    return type == TK_BEGIN_OF_FILE ||
        type == TK_BLANKS ||
        type == TK_LINE_COMMENT ||
        type == TK_COMMENT ||
        type == TK_PLACEMARKER ||
        type == TK_NEWLINE;
}

enum token_type is_keyword(const char* text, const struct platform* target);

const struct token* preprocessor_look_ahead_core_const(const struct token* p)
{
    const struct token* current = p->next;

    while (current &&
        (current->type == TK_BLANKS ||
            current->type == TK_PLACEMARKER ||
            current->type == TK_LINE_COMMENT ||
            current->type == TK_COMMENT))
    {
        current = current->next;
    }
    return current;
}

struct token* preprocessor_look_ahead_core(const struct token* p)
{
    return (struct token*)preprocessor_look_ahead_core_const(p);
}

bool preprocessor_token_ahead_is(const struct token* p, enum token_type t)
{
    const struct token* p_token = preprocessor_look_ahead_core_const(p);
    if (p_token != NULL && p_token->type == t)
        return true;
    return false;
}

/* true when nothing but blanks, newlines and comments follow p */
static bool token_list_only_blanks_after(const struct token* p)
{
    const struct token* current = p->next;

    while (current &&
        (current->type == TK_BLANKS ||
            current->type == TK_NEWLINE ||
            current->type == TK_PLACEMARKER ||
            current->type == TK_LINE_COMMENT ||
            current->type == TK_COMMENT))
    {
        current = current->next;
    }

    return current == NULL;
}

/* true when the '(' after a function-like macro name has its matching ')' inside the same list */
static bool macro_call_is_complete(const struct token* name)
{
    const struct token* current = name->next;
    int depth = 0;

    while (current &&
        (current->type == TK_BLANKS ||
            current->type == TK_NEWLINE ||
            current->type == TK_PLACEMARKER ||
            current->type == TK_LINE_COMMENT ||
            current->type == TK_COMMENT))
    {
        current = current->next;
    }

    bool complete = false;
    while (current && !complete)
    {
        if (current->type == '(')
        {
            depth++;
        }
        else if (current->type == ')')
        {
            depth--;
            complete = (depth == 0);
        }
        current = current->next;
    }

    return complete;
}

static bool preprocessor_token_ahead_skiping_blanks_and_new_line(struct token* p, enum token_type t)
{
    /*
   When preprocessor is inside directives, newline is not blank.
   In other scenario (when this function is used) newline can be blank.
*/
    struct token* current = p->next;

    while (current &&
        (current->type == TK_BLANKS ||
            current->type == TK_NEWLINE ||
            current->type == TK_PLACEMARKER ||
            current->type == TK_LINE_COMMENT ||
            current->type == TK_COMMENT))
    {
        current = current->next;
    }

    return current && current->type == t;
}

bool preprocessor_token_ahead_is_identifier(const struct token* _Opt p, const char* lexeme)
{
    if (p == NULL)
        return false;

    const struct token* p_token = preprocessor_look_ahead_core_const(p);
    if (p_token != NULL && p_token->type == TK_IDENTIFIER)
    {
        return strcmp(p_token->lexeme, lexeme) == 0;
    }
    return false;
}

static void skip_blanks_level(struct token_list* dest, struct token_list* input_list, int level)
{
    while (input_list->head)
    {
        if (!token_is_blank(input_list->head))
            break;

        if (CAKE_INCLUDE_EXTRA_TOKENS || level == 0)
        {
            struct token* _Owner p =
                token_list_pop_front_get(input_list);
            assert(p != NULL); //because input_list is not empty
            token_list_add(dest, p); //lint 35 assert line 2150
        }
        else
            token_list_pop_front(input_list);
    }
}

static void skip_blanks(struct token_list* dest, struct token_list* input_list)
{
    while (input_list->head)
    {
        if (!token_is_blank(input_list->head))
            break;
        struct token* _Owner p =
            token_list_pop_front_get(input_list);
        assert(p != NULL); //because input_list is not empty

        token_list_add(dest, p); //lint 35 assert line 2166
    }
}

static void skip_blanks_including_newline(struct token_list* dest, struct token_list* input_list)
{
    while (input_list->head)
    {
        if (!token_is_blank(input_list->head) &&
            input_list->head->type != TK_NEWLINE)
        {
            break;
        }

        struct token* _Owner p =
            token_list_pop_front_get(input_list);
        assert(p != NULL); //because input_list is not empty

        token_list_add(dest, p); //lint 35 assert line 2184
    }
}

void prematch_level(const struct preprocessor_ctx* ctx, struct token_list* dest, struct token_list* input_list, int level, bool is_active)
{
    if (CAKE_INCLUDE_EXTRA_TOKENS || level == 0)
    {
        struct token* _Owner p = token_list_pop_front_get(input_list);
        if (p)
        {
            if (is_active)
                p->flags |= TK_FLAG_ACTIVE;

            if (!is_active && !ctx->options.keep_inactive_tokens)
                token_delete(p);
            else
                token_list_add(dest, p);
        }
    }
    else
        token_list_pop_front(input_list);
}

static void prematch(const struct preprocessor_ctx* ctx, struct token_list* dest, struct token_list* input_list, bool is_active)
{
    struct token* _Owner p = token_list_pop_front_get(input_list);
    if (p)
    {
        if (is_active)
            p->flags |= TK_FLAG_ACTIVE;

        if (!is_active && !ctx->options.keep_inactive_tokens)
            token_delete(p);
        else
            token_list_add(dest, p);
    }
}

struct token_list pp_tokens_opt(const struct preprocessor_ctx* ctx, struct token_list* input_list, int level, bool is_active);

static bool checked_strcat(char* dest, size_t dest_size, const char* src)
{
    size_t dest_len = strlen(dest);
    size_t src_len = strlen(src);

    if (dest_len + src_len + 1 > dest_size)
    {
        return false;
    }

    strcat(dest, src);
    return true;
}

/*
Is 'name' one of the clang preprocessor query operators handled natively
below (a function-like operator valid only in #if expressions)?
Note: __has_include / __has_embed / __has_c_attribute are handled
separately and are intentionally excluded here.
*/
static bool is_clang_query_operator(const char* name)
{
    return
        strcmp(name, "__has_builtin") == 0 ||
        strcmp(name, "__has_feature") == 0 ||
        strcmp(name, "__has_extension") == 0 ||
        strcmp(name, "__has_attribute") == 0 ||
        strcmp(name, "__has_cpp_attribute") == 0 ||
        strcmp(name, "__has_declspec_attribute") == 0 ||
        strcmp(name, "__has_warning") == 0 ||
        strcmp(name, "__building_module") == 0 ||
        strcmp(name, "__is_target_arch") == 0 ||
        strcmp(name, "__is_target_os") == 0 ||
        strcmp(name, "__is_target_vendor") == 0 ||
        strcmp(name, "__is_target_environment") == 0;
}

/*
Is 'name' defined as far as #ifdef / #ifndef / defined(name) are concerned?
True for a macro, and for the preprocessor operators implemented natively
above - clang reports those as defined, and SDK headers rely on it
(sys/cdefs.h does "#ifndef __has_include / #define __has_include(x) 0",
which would otherwise turn every later __has_include into 0).
*/
/* -find-definition: p_token, the name of macro, is under the cursor */
static void find_definition_macro(struct preprocessor_ctx* ctx, const struct token* _Opt p_token, const struct macro* _Opt macro)
{
    /* -rename phase 2: a use (or the #define) of the macro being renamed */
    if (p_token && macro && ctx->options.p_rename_list)
        rename_record(&ctx->options, p_token, macro->p_name_token);

    if (p_token &&
        macro &&
        macro->p_name_token &&
        ctx->p_find_definition == NULL &&
        token_is_find_definition_cursor(p_token, &ctx->options))
    {
        ctx->p_find_definition = macro->p_name_token;
    }
}

static bool preprocessor_name_is_defined(struct preprocessor_ctx* ctx, const struct token* p_name)
{
    /* testing the name (#ifdef, #ifndef, defined) is a use of the macro */
    const char* name = p_name->lexeme;
    struct macro* macro = find_macro(ctx, name);
    if (macro)
    {
        macro->used = true;
        find_definition_macro(ctx, p_name, macro);
        return true;
    }

    return is_clang_query_operator(name) ||
        is_clang_query_operator(name) ||
        strcmp(name, "__has_include") == 0 ||
        strcmp(name, "__has_include_next") == 0 ||
        strcmp(name, "__has_embed") == 0 ||
        strcmp(name, "__has_c_attribute") == 0;
}

/*
Evaluate a clang query operator to "0" or "1" for the given target.
'op' is the operator name, 'arg' the (single) argument text.
*/
static const char* _Notnull clang_query_operator_value(const struct platform* target, const char* op, const char* arg)
{
    if (strcmp(op, "__has_builtin") == 0)
    {
        /*
            The target-detection builtins are the ones the SDK probes for
            (e.g. TargetConditionals.h). Report those as available; other
            codegen builtins are reported unavailable so headers fall back.
        */
        if (strcmp(arg, "__is_target_arch") == 0 ||
            strcmp(arg, "__is_target_os") == 0 ||
            strcmp(arg, "__is_target_vendor") == 0 ||
            strcmp(arg, "__is_target_environment") == 0)
        {
            return "1";
        }
        return "0";
    }

    if (strcmp(op, "__is_target_arch") == 0)
    {
        if (platform_arch_is(target, "ARM64"))
            return (strcmp(arg, "arm64") == 0 || strcmp(arg, "aarch64") == 0) ? "1" : "0";
        if (platform_arch_is(target, "X64"))
            return (strcmp(arg, "x86_64") == 0) ? "1" : "0";
        if (platform_arch_is(target, "X86"))
            return (strcmp(arg, "i386") == 0 || strcmp(arg, "x86") == 0) ? "1" : "0";
        if (platform_arch_is(target, "ARM32"))
            return (strcmp(arg, "arm") == 0) ? "1" : "0";
        return "0";
    }

    if (strcmp(op, "__is_target_os") == 0)
    {
        if (platform_os_is(target, "MACOS"))
            return (strcmp(arg, "macos") == 0 || strcmp(arg, "macosx") == 0 || strcmp(arg, "darwin") == 0) ? "1" : "0";
        if (platform_os_is(target, "LINUX"))
            return (strcmp(arg, "linux") == 0) ? "1" : "0";
        if (platform_os_is(target, "WINDOWS"))
            return (strcmp(arg, "windows") == 0 || strcmp(arg, "win32") == 0) ? "1" : "0";
        return "0";
    }

    if (strcmp(op, "__is_target_vendor") == 0)
    {
        return (platform_os_is(target, "MACOS") && strcmp(arg, "apple") == 0) ? "1" : "0";
    }

    if (strcmp(op, "__is_target_environment") == 0)
    {
        /* no simulator / macabi / gnu environment modeled */
        return "0";
    }

    /* clang nullability (_Nullable etc.) is off: SDK headers must not rely on it */
    if ((strcmp(op, "__has_feature") == 0 || strcmp(op, "__has_extension") == 0) &&
        strcmp(arg, "nullability") == 0)
    {
        return "0";
    }

    /*
        __has_feature / __has_extension / __has_attribute /
        __has_cpp_attribute / __has_declspec_attribute / __has_warning /
        __building_module: cake models none of these.
    */
    return "0";
}

/*
  C23 #embed support (6.10.3)
*/

long long preprocessor_constant_expression(struct preprocessor_ctx* ctx,
                                           struct token_list* output_list,
                                           struct token_list* input_list);

struct token_list replacement_list_reexamination(struct preprocessor_ctx* ctx, struct macro_expanded* _Opt p_list, struct token_list* oldlist, int level, const struct token* _Opt origin);

struct embed_params
{
    bool has_limit;
    struct token_list limit;

    bool has_prefix;
    struct token_list prefix;

    bool has_suffix;
    struct token_list suffix;

    bool has_if_empty;
    struct token_list if_empty;

    /* unknown standard parameter name, or vendor parameter */
    bool has_unsupported;
};

static void embed_params_destroy(_Dtor struct embed_params* p)
{
    token_list_destroy(&p->limit);
    token_list_destroy(&p->prefix);
    token_list_destroy(&p->suffix);
    token_list_destroy(&p->if_empty);
}

/*
  Searches the embed resource.
  "" form: first relative to the current file directory, then include dirs.
  <> form: include dirs only.
*/
static bool embed_find_resource(struct preprocessor_ctx* ctx,
                                const char* path,
                                const char* current_file_dir,
                                bool is_angle_bracket_form,
                                char full_path_out[],
                                int full_path_out_size)
{
#ifdef MOCKFILES
    snprintf(full_path_out, full_path_out_size, "%s", path);
    return true;
#else
    if (path_is_absolute(path))
    {
        snprintf(full_path_out, full_path_out_size, "%s", path);
        return file_exists(full_path_out);
    }

    if (!is_angle_bracket_form)
    {
        if (current_file_dir[0] != '\0')
            snprintf(full_path_out, full_path_out_size, "%s/%s", current_file_dir, path);
        else
            snprintf(full_path_out, full_path_out_size, "%s", path);

        if (file_exists(full_path_out))
            return true;
    }

    for (struct include_dir* current = ctx->include_dir.head; current; current = current->next)
    {
        size_t len = strlen(current->path);
        const char* separator = (len > 0 && current->path[len - 1] == '/') ? "" : "/";
        snprintf(full_path_out, full_path_out_size, "%s%s%s", current->path, separator, path);
        if (file_exists(full_path_out))
            return true;
    }

    full_path_out[0] = '\0';
    return false;
#endif
}

/* closer: the " or > the header name still needs, "" when the line has it */
static void complete_include_dir(const char* dir, const char* sub, const char* prefix, const char* closer)
{
#ifndef __EMSCRIPTEN__
    char path[FS_MAX_PATH] = { 0 };
    size_t len = strlen(dir);
    snprintf(path, sizeof path, "%s%s%s", dir, (len > 0 && dir[len - 1] == '/') ? "" : "/", sub);

    DIR* _Owner d = opendir(path);
    if (d == NULL)
        return;

    const size_t prefix_len = strlen(prefix);
    struct dirent* dp;
    while ((dp = readdir(d)) != NULL)
    {
        if (dp->d_name[0] == '.' || strncmp(dp->d_name, prefix, prefix_len) != 0)
            continue;
        if (dp->d_type & DT_DIR)
        {
            printf("%s/\tdir\t\n", dp->d_name);
        }
        else
        {
            const char* ext = strrchr(dp->d_name, '.');
            if (ext && (strcmp(ext, ".h") == 0 || strcmp(ext, ".hpp") == 0 || strcmp(ext, ".inl") == 0))
                printf("%s%s\theader\t\n", dp->d_name, closer);
        }
    }
    closedir(d);
#else
    (void)dir; (void)sub; (void)prefix; (void)closer;
#endif
}

/* #include <st| or "st|: the header names that start with what was typed, from the include list */
static void complete_include(const struct preprocessor_ctx* ctx, const struct token* p_first)
{
    char typed[FS_MAX_PATH] = { 0 };
    bool closed = false;
    for (const struct token* p = p_first; p && p->type != TK_NEWLINE; p = p->next)
    {
        const size_t lexeme_len = strlen(p->lexeme);
        if (p->type == '>' || (p->type == TK_STRING_LITERAL && lexeme_len > 1 && p->lexeme[lexeme_len - 1] == '"'))
            closed = true;

        const int room = ctx->options.find_definition_col - p->col;
        if (room <= 0)
            continue;
        size_t used = strlen(typed);
        snprintf(typed + used, sizeof typed - used, "%.*s", room, p->lexeme);
    }

    if (typed[0] != '<' && typed[0] != '"')
        return;

    const char* closer = closed ? "" : typed[0] == '"' ? "\"" : ">";

    /* "sys/ty" -> look in sys/ for names starting with ty */
    char sub[FS_MAX_PATH] = { 0 };
    const char* prefix = typed + 1;
    const char* slash = strrchr(prefix, '/');
    if (slash)
    {
        snprintf(sub, sizeof sub, "%.*s", (int)(slash - prefix + 1), prefix);
        prefix = slash + 1;
    }

    if (typed[0] == '"')
    {
        char dir[FS_MAX_PATH] = { 0 }; //lint 68
        snprintf(dir, sizeof dir, "%s", ctx->options.find_definition_file);
        dirname(dir);
        complete_include_dir(dir, sub, prefix, closer);
    }

    for (const struct include_dir* p = ctx->include_dir.head; p; p = p->next)
        complete_include_dir(p->path, sub, prefix, closer);
}

/* -complete: one line per macro - name<TAB>macro<TAB> */
static void complete_print_macros(const struct preprocessor_ctx* ctx)
{
    const struct hash_map* map = &ctx->macros;
    if (map->table == NULL)
        return;
    for (int i = 0; i < map->capacity; i++)
    {
        for (const struct map_entry* pentry = map->table[i]; pentry; pentry = pentry->next)
            printf("%s\tmacro\t\n", pentry->key);
    }
}

/* -complete: p_token is the name being typed in a text line; the parser adds the names in scope */
static void complete_identifier(const struct preprocessor_ctx* ctx, const struct token* p_token)
{
    if (ctx->options.request != REQUEST_COMPLETE ||
        (p_token->flags & TK_FLAG_MACRO_EXPANDED) ||
        p_token->line != ctx->options.find_definition_line ||
        p_token->col > ctx->options.find_definition_col ||
        p_token->col + (int)strlen(p_token->lexeme) < ctx->options.find_definition_col ||
        !token_is_in_find_definition_file(p_token, &ctx->options))
    {
        return;
    }
    complete_print_macros(ctx);
}

/* -complete with the cursor on this directive line: directive, header or macro names */
static void preprocessor_auto_complete(struct preprocessor_ctx* ctx, const struct token* p_hash)
{
    if (ctx->options.request != REQUEST_COMPLETE ||
        ctx->preprocessor_auto_complete_done ||
        p_hash->line != ctx->options.find_definition_line ||
        p_hash->col >= ctx->options.find_definition_col ||
        !token_is_in_find_definition_file(p_hash, &ctx->options))
    {
        return;
    }
    ctx->preprocessor_auto_complete_done = true;

    const struct token* p_name = preprocessor_look_ahead_core_const(p_hash);
    if (p_name == NULL || p_name->type == TK_NEWLINE ||
        p_name->col + (int)strlen(p_name->lexeme) >= ctx->options.find_definition_col)
    {
        static const char* const directives[] = {
            "define", "undef", "include", "include_next", "embed", "if", "ifdef", "ifndef",
            "elif", "elifdef", "elifndef", "else", "endif", "line", "error", "warning", "pragma"
        };
        for (int i = 0; i < (int)_Countof(directives); i++)
            printf("%s\tdirective\t\n", directives[i]);
        return;
    }

    const char* name = p_name->lexeme;
    if (strcmp(name, "include") == 0 || strcmp(name, "include_next") == 0 || strcmp(name, "embed") == 0)
    {
        const struct token* p_arg = preprocessor_look_ahead_core_const(p_name);
        if (p_arg && p_arg->type != TK_NEWLINE && p_arg->col < ctx->options.find_definition_col)
            complete_include(ctx, p_arg);
        return;
    }

    if (strcmp(name, "if") == 0 || strcmp(name, "elif") == 0)
    {
        printf("defined\tkeyword\t\n");
        printf("__has_include\tkeyword\t\n");
        printf("__has_embed\tkeyword\t\n");
        printf("__has_c_attribute\tkeyword\t\n");
    }
    complete_print_macros(ctx);
}

/*
  Consumes one token from input_list. Directive tokens go to dest (respecting level),
  __has_embed tokens are just popped.
*/
static void embed_consume(const struct preprocessor_ctx* ctx,
                          struct token_list* _Opt dest,
                          struct token_list* input_list,
                          int level,
                          bool is_active)
{
    if (dest)
        prematch_level(ctx, dest, input_list, level, is_active);
    else
        token_list_pop_front(input_list);
}

static void embed_skip_blanks(const struct preprocessor_ctx* ctx,
                              struct token_list* _Opt dest,
                              struct token_list* input_list,
                              int level,
                              bool is_active)
{
    while (input_list->head && token_is_blank(input_list->head))
        embed_consume(ctx, dest, input_list, level, is_active);
}

/*
  embed-parameter-sequence (6.10.3):
    pp-parameter:  pp-parameter-name pp-parameter-clause opt
    pp-parameter-name: pp-standard-parameter | pp-prefixed-parameter
    pp-prefixed-parameter: identifier :: identifier
    pp-parameter-clause: ( pp-balanced-token-seq opt )

  Parses until end_type (TK_NEWLINE for #embed, ')' for __has_embed).
  The terminator is not consumed.
  Returns false on error (diagnostic already emitted).
*/
static bool embed_parse_parameters(struct preprocessor_ctx* ctx,
                                   struct token_list* _Opt dest,
                                   struct token_list* input_list,
                                   int level,
                                   bool is_active,
                                   enum token_type end_type,
                                   struct embed_params* params)
{
    for (;;)
    {
        embed_skip_blanks(ctx, dest, input_list, level, is_active);

        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(dest ? dest->tail : NULL, ctx);
            return false;
        }

        if (input_list->head->type == end_type)
            return true;

        if (input_list->head->type != TK_IDENTIFIER)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, input_list->head, "expected embed parameter name");
            return false;
        }

        char name[100] = { 0 };
        snprintf(name, sizeof name, "%s", input_list->head->lexeme);
        const struct token* p_name_token = input_list->head;
        bool is_vendor = false;

        embed_consume(ctx, dest, input_list, level, is_active);

        if (input_list->head && input_list->head->type == '::')
        {
            is_vendor = true;
            embed_consume(ctx, dest, input_list, level, is_active);
            if (input_list->head == NULL || input_list->head->type != TK_IDENTIFIER)
            {
                preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, p_name_token, "expected identifier after '::'");
                return false;
            }
            embed_consume(ctx, dest, input_list, level, is_active);
        }

        embed_skip_blanks(ctx, dest, input_list, level, is_active);

        /* collect the optional ( pp-balanced-token-seq ) */
        struct token_list clause = { 0 };
        bool has_clause = false;

        if (input_list->head && input_list->head->type == '(')
        {
            has_clause = true;
            embed_consume(ctx, dest, input_list, level, is_active);

            int depth = 1;
            for (;;)
            {
                if (input_list->head == NULL || input_list->head->type == TK_NEWLINE)
                {
                    preprocessor_diagnostic(C_ERROR_MISSING_CLOSE_PARENTHESIS, ctx, p_name_token, "missing ')' in embed parameter '%s'", name);
                    token_list_destroy(&clause);
                    return false;
                }

                if (input_list->head->type == '(')
                    depth++;
                else if (input_list->head->type == ')')
                {
                    depth--;
                    if (depth == 0)
                        break;
                }

                if (!token_is_blank(input_list->head) || clause.head != NULL)
                {
                    struct token* t = token_list_clone_and_add(&clause, input_list->head);
                    if (t == NULL)
                    {
                        token_list_destroy(&clause);
                        return false;
                    }
                    t->flags = TK_FLAG_NONE;
                }
                embed_consume(ctx, dest, input_list, level, is_active);
            }
            embed_consume(ctx, dest, input_list, level, is_active); //)

            /* drop trailing blanks */
            while (clause.tail && token_is_blank(clause.tail))
                token_list_pop_back(&clause);
        }

        if (is_vendor)
        {
            params->has_unsupported = true;
            token_list_destroy(&clause);
            continue;
        }

        bool* p_has = NULL;
        struct token_list* p_tokens = NULL;

        if (strcmp(name, "limit") == 0 || strcmp(name, "__limit__") == 0)
        {
            p_has = &params->has_limit;
            p_tokens = &params->limit;
        }
        else if (strcmp(name, "prefix") == 0 || strcmp(name, "__prefix__") == 0)
        {
            p_has = &params->has_prefix;
            p_tokens = &params->prefix;
        }
        else if (strcmp(name, "suffix") == 0 || strcmp(name, "__suffix__") == 0)
        {
            p_has = &params->has_suffix;
            p_tokens = &params->suffix;
        }
        else if (strcmp(name, "if_empty") == 0 || strcmp(name, "__if_empty__") == 0)
        {
            p_has = &params->has_if_empty;
            p_tokens = &params->if_empty;
        }
        else
        {
            if (end_type == TK_NEWLINE)
            {
                preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, p_name_token, "unknown embed parameter '%s'", name);
                token_list_destroy(&clause);
                return false;
            }
            /* __has_embed: unsupported parameter makes the result 0 */
            params->has_unsupported = true;
            token_list_destroy(&clause);
            continue;
        }

        if (*p_has)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, p_name_token, "embed parameter '%s' appears more than once", name);
            token_list_destroy(&clause);
            return false;
        }

        if (!has_clause)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, p_name_token, "embed parameter '%s' requires a parenthesized argument", name);
            token_list_destroy(&clause);
            return false;
        }

        if (p_tokens == &params->limit && clause.head == NULL)
        {
            preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, p_name_token, "embed parameter 'limit' requires a constant expression");
            return false;
        }

        *p_has = true;
        token_list_swap(p_tokens, &clause);
        token_list_destroy(&clause);
    }
}

/*
  6.10.3.2 limit: evaluated as in #if; 'defined' is not allowed;
  must be non negative.
  Returns -1 on error.
*/
static long long embed_evaluate_limit(struct preprocessor_ctx* ctx,
                                      const struct embed_params* params,
                                      const struct token* position)
{
    for (const struct token* t = params->limit.head; t; t = t->next)
    {
        if (t->type == TK_IDENTIFIER && strcmp(t->lexeme, "defined") == 0)
        {
            preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, position, "'defined' cannot be used in embed 'limit' parameter");
            return -1;
        }
    }

    struct token_list input = copy_replacement_list(ctx, &params->limit);
    if (input.head == NULL)
    {
        preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, position, "embed parameter 'limit' requires a constant expression");
        return -1;
    }

    int errors = ctx->n_errors;
    struct token_list discard = { 0 };
    long long value = preprocessor_constant_expression(ctx, &discard, &input);
    token_list_destroy(&discard);
    token_list_destroy(&input);

    if (ctx->n_errors > errors)
        return -1;

    if (value < 0)
    {
        preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, position, "embed parameter 'limit' cannot be negative");
        return -1;
    }

    return value;
}

/*
  Macro-expands a prefix/suffix/if_empty token sequence and marks it as final
  output.
*/
static struct token_list embed_expand_clause(struct preprocessor_ctx* ctx,
                                             const struct token_list* clause,
                                             const struct token* position,
                                             int level)
{
    struct token_list r = { 0 };
    if (clause->head == NULL)
        return r;

    struct token_list copy = copy_replacement_list(ctx, clause);
    r = replacement_list_reexamination(ctx, NULL, &copy, level, position);
    token_list_destroy(&copy);

    for (struct token* t = r.head; t; t = t->next)
    {
        t->flags |= TK_FLAG_FINAL;
        t->level = level;
        t->token_origin = position;
        t->line = position->line;
        t->col = position->col;
    }
    return r;
}

struct token_list process_defined(struct preprocessor_ctx* ctx, struct token_list* input_list)
{
    struct token_list r = { 0 };
    struct token_list keep = { 0 }; /* tokens kept alive for diagnostics only */

    try
    {
        while (input_list->head != NULL)
        {
            if (input_list->head->type == TK_IDENTIFIER &&
                strcmp(input_list->head->lexeme, "defined") == 0)
            {
                struct token* _Owner p_defined_token = token_list_pop_front_get(input_list);
                if (p_defined_token == NULL)
                {
                    throw;
                }

                skip_blanks(&r, input_list);

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail != NULL ? r.tail : p_defined_token, ctx);
                    token_delete(p_defined_token);
                    throw;
                }

                bool has_parentesis = false;
                if (input_list->head->type == '(')
                {
                    token_list_pop_front(input_list);
                    has_parentesis = true;
                }

                skip_blanks(&r, input_list);

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail != NULL ? r.tail : p_defined_token, ctx);
                    token_delete(p_defined_token);
                    throw;
                }

                token_delete(p_defined_token);

                struct token* _Owner p_new_token = token_list_pop_front_get(input_list);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->type = TK_PPNUMBER;
                char* _Owner temp = NULL;

                /*
              clang treats its builtin preprocessor operators as
              "defined" (e.g. defined(__has_builtin) is 1), and SDK
              headers such as TargetConditionals.h guard on this before
              using them. These operators are implemented natively (not
              as macros), so recognize them here too.
            */
                if (preprocessor_name_is_defined(ctx, p_new_token))
                {
                    temp = strdup("1");
                }
                else
                {
                    temp = strdup("0");
                }

                if (temp == NULL)
                {
                    token_delete(p_new_token);
                    throw;
                }

                free(p_new_token->lexeme);
                p_new_token->lexeme = temp;

                token_list_add(&r, p_new_token);

                if (has_parentesis)
                {
                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }

                    if (input_list->head->type != ')')
                    {
                        preprocessor_diagnostic(C_ERROR_MISSING_CLOSE_PARENTHESIS, ctx, input_list->head, "missing ')'");
                        throw;
                    }
                    token_list_pop_front(input_list);
                }

            }
            else if (input_list->head->type == TK_IDENTIFIER &&
                strcmp(input_list->head->lexeme, "__has_embed") == 0)
            {
                /*
                  6.10.1 __has_embed ( header-name embed-parameter-sequence opt )
                  __STDC_EMBED_NOT_FOUND__ (0), __STDC_EMBED_FOUND__ (1), __STDC_EMBED_EMPTY__ (2)
                */
                /* keep a copy alive for diagnostics position / current file dir */
                const struct token* p_has_embed_token = token_list_clone_and_add(&keep, input_list->head);
                if (p_has_embed_token == NULL)
                {
                    throw;
                }
                token_list_pop_front(input_list); //pop __has_embed
                skip_blanks(&r, input_list);
                token_list_pop_front(input_list); //pop (
                skip_blanks(&r, input_list);

                char path[100] = { 0 };
                bool is_angle_bracket_form = false;

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                if (input_list->head->type == TK_STRING_LITERAL)
                {
                    if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                    token_list_pop_front(input_list); //pop "file"
                }
                else if (input_list->head->type == '<')
                {
                    is_angle_bracket_form = true;
                    checked_strcat(path, sizeof(path), "<");
                    token_list_pop_front(input_list); //pop <

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }

                    while (input_list->head->type != '>')
                    {
                        if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                        {
                            preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                            throw;
                        }
                        token_list_pop_front(input_list);

                        if (input_list->head == NULL)
                        {
                            pre_unexpected_end_of_file(r.tail, ctx);
                            throw;
                        }
                    }
                    token_list_pop_front(input_list); //pop >
                    if (!checked_strcat(path, sizeof(path), ">"))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, p_has_embed_token, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                }
                else
                {
                    preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, input_list->head, "expected \"filename\" or <filename>");
                    throw;
                }

                struct embed_params params = { 0 };
                if (!embed_parse_parameters(ctx, NULL, input_list, 0, true, ')', &params))
                {
                    embed_params_destroy(&params);
                    throw;
                }
                token_list_pop_front(input_list); //pop )

                int result = 0; /*__STDC_EMBED_NOT_FOUND__*/

                if (!params.has_unsupported)
                {
                    long long limit = -1;
                    if (params.has_limit)
                    {
                        limit = embed_evaluate_limit(ctx, &params, p_has_embed_token);
                        if (limit < 0)
                        {
                            embed_params_destroy(&params);
                            throw;
                        }
                    }

                    /* strip the quotes or angle brackets */
                    path[strlen(path) - 1] = '\0';

                    char current_file_dir[FS_MAX_PATH] = { 0 };
                    snprintf(current_file_dir, sizeof current_file_dir, "%s", p_has_embed_token->token_origin ? p_has_embed_token->token_origin->lexeme : "");
                    dirname(current_file_dir);

                    char fullpath[FS_MAX_PATH] = { 0 };
                    if (embed_find_resource(ctx, path + 1, current_file_dir, is_angle_bracket_form, fullpath, sizeof fullpath))
                    {
                        result = 1; /*__STDC_EMBED_FOUND__*/
                        if (limit == 0)
                        {
                            result = 2; /*__STDC_EMBED_EMPTY__*/
                        }
                        else
                        {
#ifndef MOCKFILES
                            FILE* _Owner f = fopen(fullpath, "rb");
                            if (f)
                            {
                                unsigned char ch = 0;
                                if (fread(&ch, 1, 1, f) == 0)
                                    result = 2; /*__STDC_EMBED_EMPTY__*/
                                fclose(f);
                            }
#endif
                        }
                    }
                }
                embed_params_destroy(&params);

                struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->type = TK_PPNUMBER;

                char* _Owner temp = strdup(result == 0 ? "0" : (result == 1 ? "1" : "2"));
                if (temp == NULL)
                {
                    token_delete(p_new_token);
                    throw;
                }
                p_new_token->lexeme = temp;
                p_new_token->flags |= TK_FLAG_FINAL;

                token_list_add(&r, p_new_token);
            }
            else if (input_list->head->type == TK_IDENTIFIER &&
                (strcmp(input_list->head->lexeme, "__has_include") == 0 ||
                    strcmp(input_list->head->lexeme, "__has_include_next") == 0))
            {
                const bool is_include_next = strcmp(input_list->head->lexeme, "__has_include_next") == 0;

                /* __has_include_next starts searching after the include dir of the current file */
                char current_file_full_path[FS_MAX_PATH] = { 0 };
                snprintf(current_file_full_path, sizeof current_file_full_path, "%s", input_list->head->token_origin ? input_list->head->token_origin->lexeme : "");

                token_list_pop_front(input_list); //pop __has_include
                skip_blanks(&r, input_list);
                token_list_pop_front(input_list); //pop (
                skip_blanks(&r, input_list);

                char path[100] = { 0 };
                bool is_angle_bracket_form = false;

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                if (input_list->head->type == TK_STRING_LITERAL)
                {
                    if (!checked_strcat(path, sizeof(path), input_list->head->lexeme + 1))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "include path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                    /* remove the closing quote, as #include does */
                    path[strlen(path) - 1] = '\0';
                    token_list_pop_front(input_list); //pop "file"
                }
                else
                {
                    is_angle_bracket_form = true;
                    token_list_pop_front(input_list); //pop <

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }

                    while (input_list->head->type != '>')
                    {
                        if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                        {
                            preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "include path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                            throw;
                        }
                        token_list_pop_front(input_list); //pop (

                        if (input_list->head == NULL)
                        {
                            pre_unexpected_end_of_file(r.tail, ctx);
                            throw;
                        }
                    }
                    token_list_pop_front(input_list); //pop >
                }

                /* the quoted form first searches the directory of the current file */
                char current_file_dir[FS_MAX_PATH] = { 0 };
                snprintf(current_file_dir, sizeof current_file_dir, "%s", current_file_full_path);
                dirname(current_file_dir);

                char full_path_result[200] = { 0 };
                bool already_included = false;
                const char* _Owner s = find_and_read_include_file(ctx,
                                                                       path,
                                                                       current_file_dir,
                                                                       current_file_full_path,
                                                                       is_angle_bracket_form,
                                                                       &already_included,
                                                                       full_path_result,
                                                                       sizeof full_path_result,
                    is_include_next);

                /* a #pragma once file that was already included also exists */
                bool has_include = s != NULL || already_included;
                free(s);

                struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->type = TK_PPNUMBER;

                char* _Owner temp = strdup(has_include ? "1" : "0");
                if (temp == NULL)
                {
                    token_delete(p_new_token);
                    throw;
                }
                p_new_token->lexeme = temp;
                p_new_token->flags |= TK_FLAG_FINAL;

                token_list_add(&r, p_new_token);
                token_list_pop_front(input_list); //pop )
            }
            else if (input_list->head->type == TK_IDENTIFIER &&
                strcmp(input_list->head->lexeme, "__has_c_attribute") == 0)
            {
                token_list_pop_front(input_list); //pop __has_include
                skip_blanks(&r, input_list);
                token_list_pop_front(input_list); //pop (
                skip_blanks(&r, input_list);

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                char path[100] = { 0 };
                while (input_list->head->type != ')')
                {
                    if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "attribute name is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                    token_list_pop_front(input_list); //pop (

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }
                }
                token_list_pop_front(input_list); //pop )

                const char* has_c_attribute_value = "0";
                if (strcmp(path, "nodiscard") == 0)
                {
                    /*
                * The _has_c_attribute conditional inclusion expression (6.10.2)
                  shall return the value 202311L when given nodiscard as the pp-tokens
                  operand if the implementation supports the attribute.
                */
                    has_c_attribute_value = "202311L";
                }
                else if (strcmp(path, "maybe_unused") == 0)
                { /*maybe_unused
            * The __has_c_attribute conditional inclusion expression (6.10.1) shall return
            * the value 202106L when given maybe_unused as the pp-tokens operand.
            */
                    has_c_attribute_value = "202106L";
                }
                else if (strcmp(path, "deprecated") == 0)
                {
                    has_c_attribute_value = "201904L";
                }
                else if (strcmp(path, "noreturn") == 0)
                {
                    has_c_attribute_value = "202202L";
                }
                else if (strcmp(path, "reproducible") == 0)
                {
                    //has_c_attribute_value = "202207L";
                }
                else if (strcmp(path, "unsequenced") == 0)
                {
                    //has_c_attribute_value = "202207L";
                }
                else if (strcmp(path, "fallthrough") == 0)
                {
                    has_c_attribute_value = "202311L";
                }

                struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->type = TK_PPNUMBER;
                char* _Owner temp = strdup(has_c_attribute_value);
                if (temp == NULL)
                {
                    token_delete(p_new_token);
                    throw;
                }

                p_new_token->lexeme = temp;
                p_new_token->flags |= TK_FLAG_FINAL;

                token_list_add(&r, p_new_token);
            }
            else if (input_list->head->type == TK_IDENTIFIER &&
                is_clang_query_operator(input_list->head->lexeme))
            {
                /*
              clang query operators: __has_builtin(x), __has_feature(x),
              __is_target_arch(x), __is_target_os(x), etc. Evaluate them
              natively so system headers (e.g. TargetConditionals.h) do
              not need macro shims.
            */
                char op[64] = { 0 };
                snprintf(op, sizeof op, "%s", input_list->head->lexeme);

                token_list_pop_front(input_list); //pop operator name
                skip_blanks(&r, input_list);
                token_list_pop_front(input_list); //pop (
                skip_blanks(&r, input_list);

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                /* collect the argument up to the matching ) */
                char arg[100] = { 0 };
                int depth = 1;
                while (input_list->head != NULL)
                {
                    if (input_list->head->type == '(')
                        depth++;
                    else if (input_list->head->type == ')')
                    {
                        depth--;
                        if (depth == 0)
                            break;
                    }

                    if (input_list->head->type != TK_BLANKS)
                        checked_strcat(arg, sizeof(arg), input_list->head->lexeme);

                    token_list_pop_front(input_list);

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }
                }

                const char* value = clang_query_operator_value(&ctx->options.platform, op, arg);

                struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                if (p_new_token == NULL)
                {
                    throw;
                }

                p_new_token->type = TK_PPNUMBER;
                char* _Owner temp = strdup(value);
                if (temp == NULL)
                {
                    token_delete(p_new_token);
                    throw;
                }
                p_new_token->lexeme = temp;
                p_new_token->flags |= TK_FLAG_FINAL;

                token_list_add(&r, p_new_token);
                token_list_pop_front(input_list); //pop )
            }
            else
            {
                struct token* _Owner tk = token_list_pop_front_get(input_list);
                if (tk)
                    token_list_add(&r, tk);
            }
        }
    }
    catch
    {
        //TODO clear?
    }

    token_list_destroy(&keep);
    return r;
}

struct token_list process_identifiers(_Dtor struct token_list* list)
{
    assert(!token_list_is_empty(list));

    struct token_list list2 = { 0 };

    try
    {
        while (list->head != NULL)
        {
            if (list->head->type == TK_IDENTIFIER ||
                list->head->type == TK_IDENTIFIER_RECURSIVE_MACRO)
            {
                /*
            after  all  replacements  due  to  macro expansion and evaluations of
            defined    macro    expressions,    has_include    expressions,   and
            has_c_attribute   expressions  have  been  performed,  all  remaining
            identifiers  other  than true (including those lexically identical to
            keywords  such  as  false) are replaced with the pp-number 0, true is
            replaced  with  pp-number  1,  and  then  each preprocessing token is
            converted into a token.
            */

                struct token* _Owner p_new_token = token_list_pop_front_get(list);
                assert(p_new_token != NULL); //because the list is not empty
                p_new_token->type = TK_PPNUMBER; //lint 33 assert line 3430

                if (strcmp(p_new_token->lexeme, "true") == 0) //lint 33 assert line 3430
                {
                    p_new_token->lexeme[0] = '1'; //lint 33 assert line 3430
                    p_new_token->lexeme[1] = '\0'; //lint 33 assert line 3430
                }
                else if (strcmp(p_new_token->lexeme, "false") == 0) //lint 33 assert line 3430
                {
                    p_new_token->lexeme[0] = '0'; //lint 33 assert line 3430
                    p_new_token->lexeme[1] = '\0'; //lint 33 assert line 3430
                }
                else
                {
                    char* _Owner temp = strdup("0");
                    if (temp == NULL)
                    {
                        token_delete(p_new_token);
                        throw;
                    }
                    free(p_new_token->lexeme); //lint 33 assert line 3430
                    p_new_token->lexeme = temp; //lint 33 assert line 3430
                }

                token_list_add(&list2, p_new_token); //lint 35 assert line 3430
            }
            else
            {
                struct token* _Owner ptk = token_list_pop_front_get(list);
                assert(ptk != NULL); //because the list is not empty
                token_list_add(&list2, ptk); //lint 35 assert line 3460
            }
        }
        assert(!token_list_is_empty(&list2));
        assert(list->head == NULL);
        assert(list->tail == NULL);
    }
    catch
    {
        token_list_destroy(list);
    }

    return list2;
}

struct token_list ignore_preprocessor_line(struct token_list* input_list)
{
    struct token_list r = { 0 };
    while (input_list->head && input_list->head->type != TK_NEWLINE)
    {
        struct token* _Owner tk = token_list_pop_front_get(input_list);
        assert(tk != NULL); //because the list is not empty
        token_list_add(&r, tk); //lint 35 assert line 3482
    }
    return r;
}

/* TODO: pass list as return value */
long long preprocessor_constant_expression(struct preprocessor_ctx* ctx,
                                           struct token_list* output_list,
                                           struct token_list* input_list)
{
    if (output_list == input_list)
    {
        return 0;
    }
    assert(input_list->head != NULL);

    struct token* first = input_list->head;

    ctx->conditional_inclusion = true;

    struct token_list r = { 0 };
    while (input_list->head && input_list->head->type != TK_NEWLINE)
    {
        struct token* _Owner tk = token_list_pop_front_get(input_list);
        assert(tk != NULL); //because the list is not empty
        token_list_add(&r, tk); //lint 35 assert line 3503

        /*
      We call preprocessor that emmit warnings if line continuation
      is used outside macro directives.
      Let's remove TK_FLAG_LINE_CONTINUATION from the original token
      to avoid warning inside constant expressions
    */
        assert(r.tail != NULL);
        r.tail->flags &= ~TK_FLAG_LINE_CONTINUATION;
    }

    struct token_list list1 = copy_replacement_list(ctx, &r);
    token_list_swap(output_list, &r);

    int flags = ctx->flags;
    ctx->flags |= PREPROCESSOR_CTX_FLAGS_ONLY_FINAL;

    /* defined X, for example, is kept without being expanded */

    struct token_list list2 = preprocessor(ctx, &list1, 1);
    ctx->flags = flags;

    long long value = 0;

    if (list2.head == NULL)
    {
        preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, first, "missing expression in preprocessor conditional");
    }
    else
    {
        /* here defined and has_c_attribute are transformed into constants */
        struct token_list list3 = process_defined(ctx, &list2);

        if (list3.head == NULL)
        {
            /*
                process_defined() hit something malformed enough that it
                already reported its own diagnostic
            */
        }
        else
        {
            struct token_list list4 = process_identifiers(&list3);

            assert(list4.head != NULL);

            struct preprocessor_ctx pre_ctx = { 0 };

            pre_ctx.options = ctx->options;
            pre_ctx.input_list = list4;
            pre_ctx.current = pre_ctx.input_list.head;

            if (pre_constant_expression(&pre_ctx, &value) != 0)
            {
                preprocessor_diagnostic(C_ERROR_EXPRESSION_ERROR, ctx, first, "invalid preprocessor constant expression");
            }

            ctx->conditional_inclusion = false;

            preprocessor_ctx_destroy(&pre_ctx);
        }
    }

    token_list_destroy(&list1);
    token_list_destroy(&r);
    token_list_destroy(&list2);

    return value;
}

void match_level(struct token_list* dest, struct token_list* input_list, int level)
{
    if (CAKE_INCLUDE_EXTRA_TOKENS || level == 0)
    {
        struct token* _Owner tk = token_list_pop_front_get(input_list);
        if (tk)
        {
            token_list_add(dest, tk);
        }
    }
    else
        token_list_pop_front(input_list);
}

int match_token_level(struct token_list* dest, struct token_list* input_list, enum token_type type, int level,
                      struct preprocessor_ctx* ctx)
{
    try
    {
        if (input_list->head == NULL ||
            input_list->head->type != type)
        {
            if (type == TK_NEWLINE && input_list->head == NULL)
            {
                //vou aceitar final de arquivo como substituro do endline
                //exemplo #endif sem quebra de linha
            }
            else
            {
                if (input_list->head)
                    preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, input_list->head, type == TK_IDENTIFIER || type == TK_NEWLINE ? "expected %s, got '%s'" : "expected '%s', got '%s'", get_diagnostic_friendly_token_name(type), get_diagnostic_token_text(input_list->head));
                else
                    preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, dest->tail, "expected end of file");

                throw;
            }
        }
        if (type == TK_PREPROCESSOR_LINE && input_list->head != NULL)
            preprocessor_auto_complete(ctx, input_list->head);

        if (input_list->head != NULL)
        {
            if (CAKE_INCLUDE_EXTRA_TOKENS || level == 0)
            {
                token_list_add(dest, token_list_pop_front_get(input_list)); //lint 35 (list is not empty)
            }
            else
                token_list_pop_front(input_list);
        }
    }
    catch
    {
    }
    return ctx->n_errors > 0;
}

struct token_list if_group(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level, bool* p_result)
{
    *p_result = 0; //out

    assert(input_list->head != NULL);

    struct token_list r = { 0 };
    try
    {
        /*
     if-group:
       # if constant-expression new-line group_opt
       # ifdef identifier new-line group_opt
       # ifndef identifier new-line group_opt
    */
        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx);
        skip_blanks_level(&r, input_list, level);

        if (input_list->head == NULL)
            throw;

        assert(input_list->head->type == TK_IDENTIFIER);
        if (strcmp(input_list->head->lexeme, "ifdef") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //ifdef
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (is_active)
            {
                *p_result = preprocessor_name_is_defined(ctx, input_list->head) ? 1 : 0;
                //printf("#ifdef %s (%s)\n", input_list->head->lexeme, *p_result ? "true" : "false");
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
                skip_blanks_level(&r, input_list, level);
            }
            else
            {
                /* a skipped group only tracks nesting (C23 6.10.2): the rest of the line is not checked */
                struct token_list r0 = ignore_preprocessor_line(input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else if (strcmp(input_list->head->lexeme, "ifndef") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //ifndef
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (is_active)
            {
                *p_result = preprocessor_name_is_defined(ctx, input_list->head) ? 0 : 1;
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
                skip_blanks_level(&r, input_list, level);
            }
            else
            {
                /* a skipped group only tracks nesting (C23 6.10.2): the rest of the line is not checked */
                struct token_list r0 = ignore_preprocessor_line(input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else if (strcmp(input_list->head->lexeme, "if") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //if
            skip_blanks_level(&r, input_list, level);
            if (is_active)
            {
                struct token_list r0 = { 0 };
                *p_result = preprocessor_constant_expression(ctx, &r0, input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
            else
            {
                struct token_list r0 = ignore_preprocessor_line(input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else
        {

            preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, input_list->head, "unexpected '%s' in preprocessor directive", get_diagnostic_token_text(input_list->head));
            throw;
        }
        struct token_list r2 = group_opt(ctx, input_list, is_active && *p_result, level);
        token_list_append_list(&r, &r2);
        assert(r2.head == NULL);
        assert(r2.tail == NULL);
    }
    catch
    {
    }

    return r;
}

struct token_list elif_group(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level, bool* p_elif_result)
{
    *p_elif_result = 0; //out
    assert(input_list->head != NULL);

    struct token_list r = { 0 };

    try
    {
        /*
     elif-group:
      # elif constant-expression new-line group_opt

      C23
      # elifdef identifier new-line group_opt
      # elifndef identifier new-line group_opt
    */
        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx);
        skip_blanks(&r, input_list);

        if (input_list->head == NULL)
            throw;

        unsigned long long result = 0;
        if (strcmp(input_list->head->lexeme, "elif") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
            skip_blanks(&r, input_list);

            if (is_active)
            {
                struct token_list r0 = { 0 };
                result = preprocessor_constant_expression(ctx, &r0, input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
            else
            {
                struct token_list r0 = ignore_preprocessor_line(input_list);
                token_list_append_list(&r, &r0);
                token_list_destroy(&r0);
            }
        }
        else if (strcmp(input_list->head->lexeme, "elifdef") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
            skip_blanks(&r, input_list);

            if (input_list->head == NULL)
                throw;

            if (is_active)
            {
                result = (hashmap_find(&ctx->macros, input_list->head->lexeme) != NULL) ? 1 : 0;
            }
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
        }
        else if (strcmp(input_list->head->lexeme, "elifndef") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
            skip_blanks(&r, input_list);

            if (input_list->head == NULL)
                throw;

            if (is_active)
            {
                result = (hashmap_find(&ctx->macros, input_list->head->lexeme) == NULL) ? 1 : 0;
            }
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
        }
        *p_elif_result = (result != 0);
        skip_blanks(&r, input_list);
        match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        struct token_list r2 = group_opt(ctx, input_list, is_active && *p_elif_result, level);
        token_list_append_list(&r, &r2);
        token_list_destroy(&r2);
    }
    catch
    {
    }

    return r;
}

struct token_list elif_groups(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level, bool* pelif_result)
{
    assert(input_list->head != NULL);

    struct token_list r = { 0 };
    /*
elif-groups:
  elif-group
  elif-groups elif-group
*/
    try
    {
        bool already_found_elif_true = false;
        bool elif_result = false;
        struct token_list r2 = elif_group(ctx, input_list, is_active, level, &elif_result);

        if (input_list->head == NULL)
        {
            token_list_destroy(&r2);
            throw;
        }

        token_list_append_list(&r, &r2);

        if (elif_result)
            already_found_elif_true = true;

        if (input_list->head->type == TK_PREPROCESSOR_LINE &&
            (
                preprocessor_token_ahead_is_identifier(input_list->head, "elif") ||
                preprocessor_token_ahead_is_identifier(input_list->head, "elifdef") ||
                preprocessor_token_ahead_is_identifier(input_list->head, "elifndef")
                )
            )
        {
            /*
          Depois que acha 1 true already_found_elif_true os outros sao false.
        */
            struct token_list r3 = elif_groups(ctx, input_list, is_active && !already_found_elif_true, level, &elif_result);
            token_list_append_list(&r, &r3);
            if (elif_result)
                already_found_elif_true = true;
            token_list_destroy(&r3);
        }
        /*
       Se algum dos elifs foi true retorna true
    */
        *pelif_result = already_found_elif_true;
        token_list_destroy(&r2);
    }
    catch
    {
        //TODO clear
    }

    return r;
}

struct token_list else_group(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
  else-group:
   # else new-line group_opt
*/

    struct token_list r = { 0 };
    try
    {
        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx);
        skip_blanks_level(&r, input_list, level);
        if (ctx->n_errors > 0) throw;

        match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //else
        skip_blanks_level(&r, input_list, level);
        match_token_level(&r, input_list, TK_NEWLINE, level, ctx);

        struct token_list r2 = group_opt(ctx, input_list, is_active, level);
        token_list_append_list(&r, &r2);

        token_list_destroy(&r2);
    }
    catch
    {
        //tODO
    }

    return r;
}

struct token_list endif_line(struct preprocessor_ctx* ctx, struct token_list* input_list, int level)
{
    /*
 endif-line:
   # endif new-line
*/

    struct token_list r = { 0 };

    match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx); //#
    skip_blanks_level(&r, input_list, level);
    match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //endif
    skip_blanks_level(&r, input_list, level);
    match_token_level(&r, input_list, TK_NEWLINE, level, ctx);

    return r;
}
struct token_list identifier_list(struct preprocessor_ctx* ctx, struct macro* macro, struct token_list* input_list, int level);
struct token_list replacement_list(struct preprocessor_ctx* ctx, struct macro* macro, struct token_list* input_list, int level);

struct token_list def_line(struct preprocessor_ctx* ctx, struct token_list* input_list, int level, struct macro* * pp_macro)
{
    //https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3524.txt

    /*
def-line:
   # def identifier new-line
   # def identifier lparen identifier-list(opt) ) new-line
   # def identifier lparen ... ) new-line
   # def identifier lparen identifier-list , ... ) new-line
*/
    struct token_list r = { 0 };

    try
    {
        /*
      This code is the same of define...TODO share
    */
        struct macro* _Owner macro = calloc(1, sizeof * macro);
        if (macro == NULL)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, "out of mem");
            throw;
        }

        macro->def_macro = true;

        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx); //#

        match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //def
        skip_blanks_level(&r, input_list, level);

        if (input_list->head == NULL)
        {
            macro_delete(macro);
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        struct token* macro_name_token = input_list->head;

        if (is_builtin_macro(macro_name_token->lexeme))
        {
            preprocessor_diagnostic(W_REDEFINING_BUITIN_MACRO,
                                    ctx,
                                    input_list->head,
                                    "redefining built-in macro '%s'", macro_name_token->lexeme);
        }

        if (hashmap_find(&ctx->macros, input_list->head->lexeme) != NULL)
        {
            //printf("warning: '%s' macro redefined at %s %d\n",
            //     input_list->head->lexeme,
            ///   input_list->head->token_origin->lexeme,
            // input_list->head->line);
        }

        char* _Owner temp = strdup(input_list->head->lexeme);
        if (temp == NULL)
        {
            macro_delete(macro);
            throw;
        }
        assert(macro->name == NULL);
        macro->name = temp;

        match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //nome da macro

        if (input_list->head == NULL)
        {
            macro_delete(macro);
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        /*sem skip*/
        //p = preprocessor_match_token(p, is_active, level, false, IDENTIFIER); /*name*/
        if (input_list->head->type == '(')
        {
            macro->is_function = true;

            match_token_level(&r, input_list, '(', level, ctx);
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                macro_delete(macro);
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (input_list->head->type == '...')
            {
                struct macro_parameter* _Owner p_macro_parameter = calloc(1, sizeof * p_macro_parameter);
                if (p_macro_parameter == NULL)
                {
                    macro_delete(macro);
                    throw;
                }

                char* _Owner temp2 = strdup("__VA_ARGS__");
                if (temp2 == NULL)
                {
                    macro_delete(macro);
                    macro_parameters_delete(p_macro_parameter);
                    throw;
                }

                p_macro_parameter->name = temp2;
                macro->parameters = p_macro_parameter;

                // _Assert(false);
                match_token_level(&r, input_list, '...', level, ctx); //nome da macro
                skip_blanks_level(&r, input_list, level);
                match_token_level(&r, input_list, ')', level, ctx); //nome da macro
            }
            else if (input_list->head->type == ')')
            {
                match_token_level(&r, input_list, ')', level, ctx);
                skip_blanks_level(&r, input_list, level);
            }
            else
            {
                struct token_list r3 = identifier_list(ctx, macro, input_list, level);
                token_list_append_list(&r, &r3);
                token_list_destroy(&r3);

                skip_blanks_level(&r, input_list, level);
                if (input_list->head == NULL)
                {
                    macro_delete(macro);
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                if (input_list->head->type == '...')
                {
                    struct macro_parameter* _Owner p_macro_parameter = calloc(1, sizeof * p_macro_parameter);
                    if (p_macro_parameter == NULL)
                    {
                        macro_delete(macro);
                        throw;
                    }

                    char* _Owner temp3 = strdup("__VA_ARGS__");
                    if (temp3 == NULL)
                    {
                        macro_delete(macro);
                        macro_parameters_delete(p_macro_parameter);
                        throw;
                    }

                    p_macro_parameter->name = temp3;
                    struct macro_parameter* p_last = macro->parameters;
                    assert(p_last != NULL);
                    while (p_last->next) //lint 33 assert line 4107
                    {
                        p_last = p_last->next; //lint 33 assert line 4107
                    }
                    p_last->next = p_macro_parameter; //lint 33 assert line 4107

                    match_token_level(&r, input_list, '...', level, ctx);
                }
                skip_blanks_level(&r, input_list, level);
                match_token_level(&r, input_list, ')', level, ctx);
            }
        }
        else
        {
            macro->is_function = false;
        }
        skip_blanks_level(&r, input_list, level);
        if (input_list->head == NULL)
        {
            macro_delete(macro);
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        naming_convention_macro(ctx, macro_name_token);

        struct hash_item_set item = { 0 };
        item.p_macro = macro;
        hashmap_set(&ctx->macros, macro->name, &item);
        hash_item_set_destroy(&item);
        *pp_macro = macro; //lint 31 (lives inside map)
    }
    catch
    {
    }

    return r;
}
struct token_list replacement_group(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    //https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3524.txt

    /*
        replacement-group:
        pp-tokens(opt) new-line
        replacement-group pp-tokens(opt) new-line
    */
    struct token_list r = { 0 };
    try
    {
        for (;;)
        {
            if (input_list->head == NULL)
            {
                preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, r.tail, "missing #enddef");
                throw;
            }

            if (input_list->head->type == TK_PREPROCESSOR_LINE && (
                preprocessor_token_ahead_is_identifier(input_list->head, "enddef")))
            {
                break;
            }
            prematch_level(ctx, &r, input_list, level, is_active);
        }
    }
    catch
    {
    }
    return r;
}

struct token_list enddef_line(struct preprocessor_ctx* ctx, struct token_list* input_list, int level)
{
    //https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3524.txt
    /*
  enddef-line:
    # enddef new-line
*/

    struct token_list r = { 0 };
    try
    {
        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx); //#
        skip_blanks_level(&r, input_list, level);
        match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //enddef
        skip_blanks_level(&r, input_list, level);
        match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
    }
    catch
    {
    }
    return r;
}

struct token_list def_section(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
 def-section:
   def-line replacement-group(opt) enddef-line
*/
    struct token_list r = { 0 };
    try
    {
        struct macro* p_macro = NULL;
        struct token_list r2 = def_line(ctx, input_list, level, &p_macro);
        token_list_append_list(&r, &r2);

        if (ctx->n_errors > 0 || p_macro == NULL)
        {
            token_list_destroy(&r2);
            throw;
        }

        struct token_list r3 = replacement_group(ctx, input_list, is_active, level);

        if (ctx->n_errors > 0)
        {

            token_list_destroy(&r2);
            token_list_destroy(&r3);
            throw;
        }

        struct token_list copy = copy_replacement_list(ctx, &r3);
        token_list_append_list(&p_macro->replacement_list, &copy);

        token_list_append_list(&r, &r3);
        struct token_list r4 = enddef_line(ctx, input_list, level);
        token_list_append_list(&r, &r4);

        token_list_destroy(&r2);
        token_list_destroy(&r3);
        token_list_destroy(&r4);
        token_list_destroy(&copy);
    }
    catch
    {
    }

    return r;
}

struct token_list if_section(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
     if-section:
       if-group elif-groups_opt else-group_opt endif-line
    */
    assert(input_list->head != NULL);

    struct token_list r = { 0 };

    try
    {
        bool if_result = false;
        struct token_list r2 = if_group(ctx, input_list, is_active, level, &if_result);
        if (ctx->n_errors > 0)
        {
            token_list_destroy(&r2);
            throw;
        }

        if (input_list->head == NULL)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, r2.tail, "missing #endif");
            token_list_destroy(&r2);
            throw;
        }

        token_list_append_list(&r, &r2);
        bool elif_result = false;
        if (input_list->head->type == TK_PREPROCESSOR_LINE && (
            preprocessor_token_ahead_is_identifier(input_list->head, "elif") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "elifdef") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "elifndef")))
        {
            struct token_list r3 = elif_groups(ctx, input_list, is_active && !if_result, level, &elif_result);
            token_list_append_list(&r, &r3);
            token_list_destroy(&r3);
        }

        if (input_list->head == NULL)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, r.tail, "missing #endif");
            token_list_destroy(&r2);
            throw;
        }

        if (input_list->head->type == TK_PREPROCESSOR_LINE &&
            preprocessor_token_ahead_is_identifier(input_list->head, "else"))
        {
            struct token_list r4 = else_group(ctx, input_list, is_active && !if_result && !elif_result, level);
            token_list_append_list(&r, &r4);
            token_list_destroy(&r4);
        }

        if (ctx->n_errors > 0)
        {
            token_list_destroy(&r2);
            throw;
        }

        if (input_list->head == NULL)
        {
            token_list_destroy(&r2);
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN, ctx, r.tail, "missing #endif");
            throw;
        }

        struct token_list r5 = endif_line(ctx, input_list, level);
        token_list_append_list(&r, &r5);
        token_list_destroy(&r5);
        token_list_destroy(&r2);
    }
    catch
    {
    }

    return r;
}

struct token_list identifier_list(struct preprocessor_ctx* ctx, struct macro* macro, struct token_list* input_list, int level)
{
    assert(input_list->head != NULL);
    struct token_list r = { 0 };

    try
    {
        /*
      identifier-list:
      identifier
      identifier-list , identifier
    */
        skip_blanks(&r, input_list);

        if (input_list->head == NULL)
            throw;

        struct macro_parameter* _Owner p_macro_parameter = calloc(1, sizeof * p_macro_parameter);
        if (p_macro_parameter == NULL) throw;

        char* _Owner temp = strdup(input_list->head->lexeme);
        if (temp == NULL)
        {
            macro_parameters_delete(p_macro_parameter);
            throw;
        }
        p_macro_parameter->name = temp;

        assert(macro->parameters == NULL);
        macro->parameters = p_macro_parameter; //lint 26 assert line 4348

        struct macro_parameter* p_last_parameter = macro->parameters;

        match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
        skip_blanks(&r, input_list);

        if (input_list->head == NULL)
        {
            throw;
        }

        while (input_list->head->type == ',')
        {
            match_token_level(&r, input_list, ',', level, ctx);
            skip_blanks(&r, input_list);

            if (input_list->head == NULL)
            {
                throw;
            }

            if (input_list->head->type == '...')
            {
                break;
            }

            for (struct macro_parameter* p_existing = macro->parameters; p_existing; p_existing = p_existing->next)
            {
                if (strcmp(p_existing->name, input_list->head->lexeme) == 0)
                {
                    preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, input_list->head,
                                            "cannot reuse macro parameter name '%s'", input_list->head->lexeme);
                    throw;
                }
            }

            struct macro_parameter* _Owner p_new_macro_parameter = calloc(1, sizeof * p_new_macro_parameter);
            if (p_new_macro_parameter == NULL)
                throw;

            char* _Owner temp2 = strdup(input_list->head->lexeme);
            if (temp2 == NULL)
            {
                macro_parameters_delete(p_new_macro_parameter);
                throw;
            }

            p_new_macro_parameter->name = temp2;

            assert(p_last_parameter->next == NULL);
            p_last_parameter->next = p_new_macro_parameter; //lint 32 26 26 bug ?
            p_last_parameter = p_last_parameter->next;

            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
            skip_blanks(&r, input_list);

            if (input_list->head == NULL)
            {
                throw;
            }
        }
    }
    catch
    {
    }
    return r;
}

struct token_list replacement_list(struct preprocessor_ctx* ctx, struct macro* macro, struct token_list* input_list, int level)
{
    struct token_list r = { 0 };

    try
    {
        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(NULL, ctx);
            throw;
        }

        while (input_list->head->type != TK_NEWLINE)
        {
            match_level(&r, input_list, level);
            if (input_list->head == NULL)
            {
                //terminou define sem quebra de linha
                break;
            }
        }

        assert(macro->replacement_list.head == NULL);
        struct token_list copy = copy_replacement_list(ctx, &r);
        token_list_append_list(&macro->replacement_list, &copy);
        token_list_destroy(&copy);

        /*
          6.10.5.4 A ## preprocessing token shall not occur at the beginning
          or at the end of a replacement list.

          The tokens of r are the ones from the file, so they are used for
          the diagnostic position instead of the copy made above.
        */
        struct token* p_first = r.head;
        while (p_first != NULL && token_is_blank(p_first))
            p_first = p_first->next;

        struct token* p_last = r.tail;
        while (p_last != NULL && token_is_blank(p_last))
            p_last = p_last->prev;

        if (p_first != NULL && p_first->type == '##')
        {
            preprocessor_diagnostic(C_ERROR_INVALID_TOKEN, ctx, p_first,
                                    "'##' cannot appear at the beginning of a replacement list");
        }
        else if (p_last != NULL && p_last->type == '##')
        {
            preprocessor_diagnostic(C_ERROR_INVALID_TOKEN, ctx, p_last,
                                    "'##' cannot appear at the end of a replacement list");
        }
    }
    catch
    {
    }
    return r;
}

struct token_list pp_tokens_opt(const struct preprocessor_ctx* ctx, struct token_list* input_list, int level, bool is_active)
{
    struct token_list r = { 0 };
    while (input_list->head && input_list->head->type != TK_NEWLINE)
    {
        prematch_level(ctx, &r, input_list, level, is_active);
    }
    return r;
}

void print_path(const char* path, bool fullpath)
{
    //I will print just the file name for now..to be decided.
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
            printf("\\");
        else
            printf("%c", *p);
#else
        printf("%c", *p);
#endif
        p++;
    }
}

struct token_list replacement_list_reexamination(struct preprocessor_ctx* ctx,
    struct macro_expanded* _Opt p_list,
                                                 struct token_list* oldlist,
                                                 int level,
                                                 const struct token* _Opt origin);

/* the text of an #error/#warning as written: comments dropped, blanks collapsed to one space */
static void directive_message(const struct token_list* list, struct osstream* ss)
{
    bool pending_space = false;
    for (const struct token* p = list->head; p; p = p->next)
    {
        if (p->type == TK_LINE_COMMENT || p->type == TK_COMMENT)
            continue;
        if (token_is_blank(p) || p->type == TK_NEWLINE)
        {
            pending_space = true;
            continue;
        }
        if (pending_space && ss->size > 0)
            ss_fprintf(ss, " ");
        pending_space = false;
        ss_fprintf(ss, "%s", p->lexeme);
    }
}

struct token_list control_line(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{

    /*
    control-line:
        # "include" pp-tokens new-line
        # "embed" pp-tokens new-line
        # "define" identifier replacement-list new-line
        # "define" identifier ( identifier-list _Opt ) replacement-list new-line
        # "define" identifier ( ... ) replacement-list new-line
        # "define" identifier ( identifier-list , ... ) replacement-list new-line
        # "undef" identifier new-line
        # "line" pp-tokens new-line
        # "error" pp-tokens _Opt new-line
        # "warning" pp-tokens _Opt new-line
        # "pragma" pp-tokens _Opt new-line
        # new-line
*/

    struct token_list r = { 0 };

    try
    {
        if (!is_active)
        {
            /* if not active, it is ignored */
            struct token_list r7 = pp_tokens_opt(ctx, input_list, level, is_active);
            token_list_append_list(&r, &r7);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
            token_list_destroy(&r7);
            return r;
        }

        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        //struct token* const ptoken = input_list->head;
        match_token_level(&r, input_list, TK_PREPROCESSOR_LINE, level, ctx);
        skip_blanks_level(&r, input_list, level);

        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(r.tail, ctx);
            throw;
        }

        if (strcmp(input_list->head->lexeme, "include") == 0 ||
            strcmp(input_list->head->lexeme, "include_next") == 0)
        {
            bool include_next = strcmp(input_list->head->lexeme, "include_next") == 0;
            /*
          # include pp-tokens new-line
        */
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //include
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (input_list->head->type != '<' && input_list->head->type != TK_STRING_LITERAL)
            {
                struct token_list pptokens = { 0 };

                while (input_list->head != NULL && input_list->head->type != TK_NEWLINE)
                {
                    prematch_level(ctx, &pptokens, input_list, level, is_active);

                    if (input_list->head == NULL)
                    {
                        /*new line not found*/
                        pre_unexpected_end_of_file(pptokens.tail, ctx);
                        token_list_destroy(&pptokens);
                        throw;
                    }
                }

                struct token_list expanded = replacement_list_reexamination(ctx, NULL, &pptokens, level, pptokens.head);

                if (ctx->n_errors > 0)
                {
                    token_list_destroy(&pptokens);
                    token_list_destroy(&expanded);
                    throw;
                }

                token_list_append_list_at_beginning(input_list, &expanded);
                token_list_destroy(&expanded);
                token_list_destroy(&pptokens);
            }

            if (level + 1 > CAKE_MAX_INCLUDE_DEPTH)
            {
                preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, input_list->head,
                    "#include nested too deeply (possible include cycle, limit is %d)",
                    CAKE_MAX_INCLUDE_DEPTH);
                throw;
            }

            char path[FS_MAX_PATH] = { 0 };
            bool is_angle_bracket_form = false;
            if (input_list->head->type == TK_STRING_LITERAL)
            {
                if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                {
                    preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "include path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                    throw;
                }
                prematch_level(ctx, &r, input_list, level, is_active);
            }
            else if (input_list->head->type == '<')
            {
                is_angle_bracket_form = true;
                while (input_list->head->type != '>')
                {
                    if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "include path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                    prematch_level(ctx, &r, input_list, level, is_active);

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }
                }
                if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                {
                    preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "include path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                    throw;
                }
                prematch_level(ctx, &r, input_list, level, is_active);
            }
            else
            {
                preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, input_list->head, "expected \"filename\" or <filename>");
                throw;
            }

            while (input_list->head->type != TK_NEWLINE)
            {
                prematch_level(ctx, &r, input_list, level, is_active);
                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }
            }

            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);

            path[strlen(path) - 1] = '\0';
            char current_file_full_path[FS_MAX_PATH] = { 0 };
            snprintf(current_file_full_path, sizeof current_file_full_path, "%s", r.tail->token_origin ? r.tail->token_origin->lexeme : "");

            /*this is the dir of the current file*/
            char current_file_dir[FS_MAX_PATH] = { 0 };
            snprintf(current_file_dir, sizeof current_file_dir, "%s", current_file_full_path);
            dirname(current_file_dir);

            char full_path_result[200] = { 0 };
            bool already_included = false;
            const char* _Owner content = find_and_read_include_file(ctx,
                                                                         path + 1,
                                                                         current_file_dir,
                                                                         current_file_full_path,
                                                                         is_angle_bracket_form,
                                                                         &already_included,
                                                                         full_path_result,
                                                                         sizeof full_path_result,
                                                                         include_next);

            if (content != NULL)
            {
                if (ctx->options.copy_headers[0] != '\0')
                {
                    copy_headers_add(ctx, full_path_result);
                }

                if (ctx->options.show_includes)
                {
                    for (int i = 0; i < (level + 1); i++)
                        printf(".");

                    print_path(full_path_result, true /*full path*/);
                    printf("\n");
                }

                if (ctx->include_listener && ctx->source_file)
                {
                    ctx->include_listener->callback((void*)ctx->include_listener->data, ctx->source_file, full_path_result);
                }

                struct tokenizer_ctx tctx = { 0 };
                struct token_list list = tokenizer(&tctx, content, full_path_result, level + 1, TK_FLAG_NONE);
                free(content);

                struct token_list list2 = preprocessor(ctx, &list, level + 1);
                token_list_append_list(&r, &list2);

                token_list_destroy(&list2);
                token_list_destroy(&list);
            }
            else
            {
                if (!already_included && !options_is_report_mode(&ctx->options))
                {
                    preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, r.tail, "file %s not found", path + 1);

                    char cake_config_path[FS_MAX_PATH] = { 0 };
                    get_cake_config_path(cake_config_path, sizeof cake_config_path);

                    if (!ctx->cake_config_found)
                    {
                        printf("cake.json (config file) not found\n%s\n", cake_config_path);
                    }
                    else
                    {
                        printf("Using cake.json\n%s\n", cake_config_path);
                    }
                    printf("\n");

                    printf("Include directories searched:\n");
                    for (struct include_dir* p = ctx->include_dir.head; p; p = p->next)
                    {
                        print_path(p->path, true /*full path*/);
                        printf("\n");
                    }

                    printf("\n");
                    printf("Possible solutions:\n");
                    printf("   1. Run 'cake -auto-config' to generate/update cake.json with correct paths\n");
                    printf("   2. Check if the file name is spelled correctly\n");
                    printf("   3. Verify that the required SDK or library is installed\n");
                    printf("   4. Manually add the directory to cake.json\n");

                }
                else
                {
                    //pragma once..
                }
            }

        }
        else if (strcmp(input_list->head->lexeme, "embed") == 0)
        {
            struct token_list discard0 = { 0 };
            struct token_list* p_list = &r;

            /*
          C23
          # embed pp-tokens new-line
        */

            const struct token* const p_embed_token = input_list->head;

            match_token_level(p_list, input_list, TK_IDENTIFIER, level, ctx); //embed

            skip_blanks_level(p_list, input_list, level);

            if (input_list->head == NULL)
            {
                throw;
            }

            if (input_list->head->type != '<' && input_list->head->type != TK_STRING_LITERAL)
            {
                struct token_list pptokens = { 0 };

                while (input_list->head != NULL && input_list->head->type != TK_NEWLINE)
                {
                    prematch_level(ctx, &pptokens, input_list, level, is_active);

                    if (input_list->head == NULL)
                    {
                        /*new line not found*/
                        pre_unexpected_end_of_file(pptokens.tail, ctx);
                        token_list_destroy(&pptokens);
                        throw;
                    }
                }

                struct token_list expanded = replacement_list_reexamination(ctx, NULL, &pptokens, level, pptokens.head);

                if (ctx->n_errors > 0)
                {
                    token_list_destroy(&pptokens);
                    token_list_destroy(&expanded);
                    throw;
                }

                token_list_append_list_at_beginning(input_list, &expanded);
                token_list_destroy(&expanded);
                token_list_destroy(&pptokens);
            }

            char path[100] = { 0 };
            if (input_list->head->type == TK_STRING_LITERAL)
            {
                if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                {
                    preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                    throw;
                }
                prematch_level(ctx, p_list, input_list, level, is_active);
            }
            else if (input_list->head->type == '<')
            {
                while (input_list->head->type != '>')
                {
                    if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                    {
                        preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                        throw;
                    }
                    prematch_level(ctx, p_list, input_list, level, is_active);

                    if (input_list->head == NULL)
                    {
                        throw;
                    }
                }
                if (!checked_strcat(path, sizeof(path), input_list->head->lexeme))
                {
                    preprocessor_diagnostic(C_ERROR_PATH_TOO_LONG, ctx, input_list->head, "embed path is too long (limit is %d characters)", (int)sizeof(path) - 1);
                    throw;
                }
                prematch_level(ctx, p_list, input_list, level, is_active);
            }
            else
            {
                preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, input_list->head, "expected \"filename\" or <filename>");
                throw;
            }

            struct embed_params params = { 0 };

            if (!embed_parse_parameters(ctx, p_list, input_list, level, is_active, TK_NEWLINE, &params))
            {
                embed_params_destroy(&params);
                throw;
            }

            match_token_level(p_list, input_list, TK_NEWLINE, level, ctx);

            long long limit = -1;
            if (params.has_limit)
            {
                limit = embed_evaluate_limit(ctx, &params, p_embed_token);
                if (limit < 0)
                {
                    embed_params_destroy(&params);
                    throw;
                }
            }

            bool is_angle_bracket_form = path[0] == '<';
            path[strlen(path) - 1] = '\0';

            /*this is the dir of the current file*/
            char current_file_dir[FS_MAX_PATH] = { 0 };
            snprintf(current_file_dir, sizeof current_file_dir, "%s", p_embed_token->token_origin ? p_embed_token->token_origin->lexeme : "");
            dirname(current_file_dir);

            char fullpath[FS_MAX_PATH] = { 0 };
            if (!embed_find_resource(ctx, path + 1, current_file_dir, is_angle_bracket_form, fullpath, sizeof fullpath))
            {
                preprocessor_diagnostic(C_ERROR_FILE_NOT_FOUND, ctx, p_embed_token, "file '%s' not found", path + 1);
                embed_params_destroy(&params);
                throw;
            }

            //we cannot see it just like include
            int nlevel = level + 1;

            int count = 0;
            struct token_list list = embed_tokenizer(ctx, p_embed_token, fullpath, nlevel, TK_FLAG_FINAL, limit, &count);

            if (ctx->n_errors > 0)
            {
                token_list_destroy(&list);
                embed_params_destroy(&params);
                throw;
            }

            if (count == 0)
            {
                /* 6.10.3.4 empty resource: only if_empty is emitted */
                if (params.has_if_empty)
                {
                    struct token_list clause = embed_expand_clause(ctx, &params.if_empty, p_embed_token, nlevel);
                    token_list_append_list(&r, &clause);
                    token_list_destroy(&clause);
                }
            }
            else
            {
                if (params.has_prefix)
                {
                    struct token_list clause = embed_expand_clause(ctx, &params.prefix, p_embed_token, nlevel);
                    token_list_append_list(&r, &clause);
                    token_list_destroy(&clause);
                }

                token_list_append_list(&r, &list);

                if (params.has_suffix)
                {
                    struct token_list clause = embed_expand_clause(ctx, &params.suffix, p_embed_token, nlevel);
                    token_list_append_list(&r, &clause);
                    token_list_destroy(&clause);
                }
            }

            token_list_destroy(&list);
            token_list_destroy(&discard0);
            embed_params_destroy(&params);
        }
        else if (strcmp(input_list->head->lexeme, "define") == 0)
        {
            /* TODO: strcmp cannot be used here; we need a special comparison function */

            /*
         #de\
         fine A 1

        A
        */

            struct macro* _Owner macro = calloc(1, sizeof * macro);
            if (macro == NULL)
            {
                preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, ctx->current, "out of mem");
                throw;
            }

            /*
            # define identifier                           replacement-list new-line
            # define identifier ( identifier-list_opt )    replacement-list new-line
            # define identifier ( ... )                   replacement-list new-line
            # define identifier ( identifier-list , ... ) replacement-list new-line
        */
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //define
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                macro_delete(macro);
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            struct token* macro_name_token = input_list->head;

            if (is_builtin_macro(macro_name_token->lexeme))
            {
                preprocessor_diagnostic(W_REDEFINING_BUITIN_MACRO,
                                        ctx,
                                        input_list->head,
                                        "redefining built-in macro '%s'", macro_name_token->lexeme);
            }

            macro->p_name_token = macro_name_token;

            char* _Owner temp = strdup(input_list->head->lexeme);
            if (temp == NULL)
            {
                macro_delete(macro);
                throw;
            }
            assert(macro->name == NULL);
            macro->name = temp;

            find_definition_macro(ctx, macro_name_token, macro);

            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //nome da macro

            if (input_list->head == NULL)
            {
                macro_delete(macro);
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (input_list->head->type == '(')
            {
                macro->is_function = true;

                match_token_level(&r, input_list, '(', level, ctx);
                skip_blanks_level(&r, input_list, level);

                if (input_list->head == NULL)
                {
                    macro_delete(macro);
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                if (input_list->head->type == '...')
                {
                    struct macro_parameter* _Owner p_macro_parameter = calloc(1, sizeof * p_macro_parameter);
                    if (p_macro_parameter == NULL)
                    {
                        macro_delete(macro);
                        throw;
                    }

                    char* _Owner temp2 = strdup("__VA_ARGS__");
                    if (temp2 == NULL)
                    {
                        macro_delete(macro);
                        macro_parameters_delete(p_macro_parameter);
                        throw;
                    }

                    p_macro_parameter->name = temp2;
                    macro->parameters = p_macro_parameter;

                    // _Assert(false);
                    match_token_level(&r, input_list, '...', level, ctx); //nome da macro
                    skip_blanks_level(&r, input_list, level);
                    match_token_level(&r, input_list, ')', level, ctx); //nome da macro
                }
                else if (input_list->head->type == ')')
                {
                    match_token_level(&r, input_list, ')', level, ctx);
                    skip_blanks_level(&r, input_list, level);
                }
                else
                {

                    struct token_list r3 = identifier_list(ctx, macro, input_list, level);
                    token_list_append_list(&r, &r3);
                    token_list_destroy(&r3);

                    skip_blanks_level(&r, input_list, level);
                    if (input_list->head == NULL)
                    {
                        macro_delete(macro);
                        pre_unexpected_end_of_file(r.tail, ctx);
                        throw;
                    }

                    if (input_list->head->type == '...')
                    {
                        struct macro_parameter* _Owner p_macro_parameter = calloc(1, sizeof * p_macro_parameter);
                        if (p_macro_parameter == NULL)
                        {
                            macro_delete(macro);
                            throw;
                        }

                        char* _Owner temp3 = strdup("__VA_ARGS__");
                        if (temp3 == NULL)
                        {
                            macro_delete(macro);
                            macro_parameters_delete(p_macro_parameter);
                            throw;
                        }

                        p_macro_parameter->name = temp3;
                        struct macro_parameter* p_last = macro->parameters;
                        assert(p_last != NULL);
                        while (p_last->next) //lint 33 assert line 5129
                        {
                            p_last = p_last->next; //lint 33 assert line 5129
                        }
                        p_last->next = p_macro_parameter; //lint 33 assert line 5129

                        match_token_level(&r, input_list, '...', level, ctx);
                    }
                    skip_blanks_level(&r, input_list, level);
                    match_token_level(&r, input_list, ')', level, ctx);
                }
            }
            else
            {
                macro->is_function = false;
            }
            skip_blanks_level(&r, input_list, level);
            if (input_list->head == NULL)
            {
                macro_delete(macro);
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }
            struct token_list r4 = replacement_list(ctx, macro, input_list, level);
            token_list_append_list(&r, &r4);
            token_list_destroy(&r4);

            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);

            naming_convention_macro(ctx, macro_name_token);

            struct macro* existing_macro = find_macro(ctx, macro->name);
            if (existing_macro)
            {
                if (!macro_is_same(macro, existing_macro))
                {
                    /*
                  Redefining a macro with a different body is a warning in
                  clang/gcc (-Wmacro-redefined), not a fatal error - system
                  headers legitimately do it (e.g. NAN in <math.h>). Warn
                  only for the user's own code and keep the existing
                  definition; redefinitions inside included headers are
                  silently ignored (they are not the user's concern).
                */
                    const bool in_included_file =
                        macro->p_name_token != NULL && macro->p_name_token->level > 0;

                    if (!in_included_file)
                    {
                        if (preprocessor_diagnostic(W_MACRO_REDEFINITION,
                            ctx,
                            macro->p_name_token,
                            "macro '%s' redefined", macro->p_name_token->lexeme))
                        {
                            preprocessor_diagnostic(W_LOCATION,
                                                    ctx,
                                                    existing_macro->p_name_token,
                                                    "previous definition");
                        }
                    }
                }
                macro_delete(macro);
            }
            else
            {
                struct hash_item_set item = { 0 };
                item.p_macro = macro;
                hashmap_set(&ctx->macros, macro->name, &item);
                hash_item_set_destroy(&item);
            }
        }
        else if (strcmp(input_list->head->lexeme, "undef") == 0)
        {
            /*
         # undef identifier new-line
        */
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //undef
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            /* #undef names the macro: -find-definition / -rename */
            find_definition_macro(ctx, input_list->head, find_macro(ctx, input_list->head->lexeme));

            struct macro* _Owner macro = (struct macro*)hashmap_remove(&ctx->macros, input_list->head->lexeme, NULL);
            assert(find_macro(ctx, input_list->head->lexeme) == NULL);
            if (macro)
            {
                macro_delete(macro);
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //undef
            }
            else
            {
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //undef
                /*no warnings*/
            }
            skip_blanks_level(&r, input_list, level);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else if (strcmp(input_list->head->lexeme, "line") == 0)
        {
            /*
           # line pp-tokens new-line
        */
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //line

            /*
              #line's pp-tokens undergo macro replacement before the result
              is checked against digit-sequence [ "s-char-sequence" ] --
              e.g. #define FNAME "test.c" / #line 777 FNAME. Expand first,
              the same way #include does for a non-header-name form.
            */
            {
                struct token_list pptokens = { 0 };
                while (input_list->head != NULL && input_list->head->type != TK_NEWLINE)
                {
                    prematch_level(ctx, &pptokens, input_list, level, is_active);

                    if (input_list->head == NULL)
                    {
                        pre_unexpected_end_of_file(pptokens.tail, ctx);
                        token_list_destroy(&pptokens);
                        throw;
                    }
                }

                struct token_list expanded = replacement_list_reexamination(ctx, NULL, &pptokens, level, pptokens.head);

                if (ctx->n_errors > 0)
                {
                    token_list_destroy(&pptokens);
                    token_list_destroy(&expanded);
                    throw;
                }

                token_list_append_list_at_beginning(input_list, &expanded);
                token_list_destroy(&expanded);
                token_list_destroy(&pptokens);
            }

            struct token_list r5 = pp_tokens_opt(ctx, input_list, level, is_active);

            /*
                is_active is necessarily true here: the function returns early when it
                is false (see the `if (!is_active)` at the top of control_line).
            */
            struct token* p_line_number = NULL;
            struct token* p_filename = NULL;
            for (struct token* p = r5.head; p; p = p->next)
            {
                if (p->type == TK_BLANKS)
                {
                    continue;
                }
                if (p_line_number == NULL)
                {
                    p_line_number = p;
                }
                else if (p_filename == NULL)
                {
                    p_filename = p;
                }
            }

            if (p_line_number == NULL || p_line_number->type != TK_PPNUMBER)
            {
                preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx,
                                        p_line_number != NULL ? p_line_number : r.tail,
                                        "#line requires a number as its first argument");
            }
            else if (p_filename != NULL)
            {
                if (!(p_filename->type == TK_STRING_LITERAL && p_filename->lexeme[0] == '"'))
                {
                    preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, p_filename,
                                            "#line filename must be a plain string literal, without prefix or suffix");
                }
            }

            token_list_append_list(&r, &r5);
            token_list_destroy(&r5);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else if (strcmp(input_list->head->lexeme, "error") == 0)
        {
            /*
          # error pp-tokensopt new-line
        */
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //error
            struct token_list r6 = pp_tokens_opt(ctx, input_list, level, is_active);
            struct osstream message = { 0 };
            directive_message(&r6, &message);

            token_list_append_list(&r, &r6);
            token_list_destroy(&r6);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
            preprocessor_diagnostic(C_ERROR_PREPROCESSOR_C_ERROR_DIRECTIVE, ctx, r.head, "#error %s", message.c_str ? message.c_str : "");
            ss_close(&message);

        }
        else if (strcmp(input_list->head->lexeme, "warning") == 0)
        {
            /*
          # warning pp-tokensopt new-line
        */

            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //warning
            struct token_list r6 = pp_tokens_opt(ctx, input_list, level, is_active);
            struct osstream message = { 0 };
            directive_message(&r6, &message);
            token_list_append_list(&r, &r6);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
            preprocessor_diagnostic(W_WARNING_DIRECTIVE, ctx, r.head, "#warning %s", message.c_str ? message.c_str : "");
            ss_close(&message);
            token_list_destroy(&r6);
        }
        else if (strcmp(input_list->head->lexeme, "pragma") == 0)
        {
            match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); /*pragma*/

            if (r.tail)
            {
                r.tail->type = TK_PRAGMA;
                r.tail->flags |= TK_FLAG_FINAL;
            }
            skip_blanks_level(&r, input_list, level);

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            if (input_list->head->type == TK_IDENTIFIER &&
                (strcmp(input_list->head->lexeme, "CAKE") == 0 ||
                    strcmp(input_list->head->lexeme, "cake") == 0))
            {
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx);
                if (r.tail)
                {
                    r.tail->flags |= TK_FLAG_FINAL;
                }
                skip_blanks_level(&r, input_list, level);
            }

            if (input_list->head == NULL)
            {
                pre_unexpected_end_of_file(r.tail, ctx);
                throw;
            }

            /*
           parse only the pragmas used in preprocessor
        */
            if (strcmp(input_list->head->lexeme, "once") == 0)
            {
                pragma_once_add(ctx, input_list->head->token_origin ? input_list->head->token_origin->lexeme : "");
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //pragma
            }
            else if (strcmp(input_list->head->lexeme, "dir") == 0)
            {
                match_token_level(&r, input_list, TK_IDENTIFIER, level, ctx); //pragma
                skip_blanks_level(&r, input_list, level);

                if (input_list->head == NULL)
                {
                    pre_unexpected_end_of_file(r.tail, ctx);
                    throw;
                }

                if (input_list->head->type != TK_STRING_LITERAL)
                {
                    preprocessor_diagnostic(C_ERROR_UNEXPECTED, ctx, input_list->head, "expected string");
                    throw;
                }

                char path[200] = { 0 };
                strncpy(path, input_list->head->lexeme + 1, strlen(input_list->head->lexeme) - 2);
                include_dir_add(&ctx->include_dir, path);
                match_token_level(&r, input_list, TK_STRING_LITERAL, level, ctx); //pragma
            }

            struct token_list r7 = pp_tokens_opt(ctx, input_list, level, is_active);
            token_list_append_list(&r, &r7);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
            assert(r.tail != NULL);
            r.tail->type = TK_PRAGMA_END;
            r.tail->flags |= TK_FLAG_FINAL;
            token_list_destroy(&r7);
        }
        else if (input_list->head->type == TK_NEWLINE)
        {
            skip_blanks_level(&r, input_list, level);
            match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
        }
        else
        {
            //handled by the caller
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                                    ctx,
                                    input_list->head,
                                    "unexpected '%s' in preprocessor directive", get_diagnostic_token_text(input_list->head));
            throw;
        }
    }
    catch
    {
    }

    return r;
}

static struct token_list non_directive(struct preprocessor_ctx* ctx, struct token_list* input_list, int level, bool is_active)
{
    /*
  non-directive:
  pp-tokens new-line
 */
    struct token_list r = pp_tokens_opt(ctx, input_list, level, is_active);
    skip_blanks_level(&r, input_list, level);
    match_token_level(&r, input_list, TK_NEWLINE, level, ctx);
    return r;
}

static struct macro_argument_list collect_macro_arguments(struct preprocessor_ctx* ctx,
                                                          struct macro* macro,
                                                          struct token_list* input_list, int level)
{

    struct macro_argument_list macro_argument_list = { 0 };

    try
    {
        if (input_list->head == NULL)
        {
            throw;
        }

        assert(input_list->head->type == TK_IDENTIFIER); //macro name
        match_token_level(&macro_argument_list.tokens, input_list, TK_IDENTIFIER, level, ctx); //MACRO NAME
        const struct token* const macro_name_token = macro_argument_list.tokens.head;

        if (!macro->is_function)
        {
            //This function is also called for non function like macros.
            //In this case we return empty
            return macro_argument_list;
        }

        int count = 1;

        /* skip spaces after macro name */
        skip_blanks_including_newline(&macro_argument_list.tokens, input_list);

        /* macro is function-like */
        match_token_level(&macro_argument_list.tokens, input_list, '(', level, ctx);

        /* skip spaces after ( */
        skip_blanks_including_newline(&macro_argument_list.tokens, input_list);

        if (input_list->head == NULL)
        {
            pre_unexpected_end_of_file(macro_argument_list.tokens.tail, ctx);
            throw;
        }

        if (input_list->head->type == ')')
        {
            /*
           empty argument list
        */

            if (macro->parameters != NULL)
            {
                struct macro_argument* _Owner p_argument = calloc(1, sizeof(struct macro_argument));
                if (p_argument == NULL)
                {
                    throw;
                }
                struct macro_parameter* p_current_parameter = macro->parameters;
                p_argument->macro_parameter = p_current_parameter;
                argument_list_add(&macro_argument_list, p_argument);
            }
            match_token_level(&macro_argument_list.tokens, input_list, ')', level, ctx);
            return macro_argument_list;
        }

        if (macro->parameters == NULL)
        {
            //we have a non empty argument list, calling a macro without parameters
            preprocessor_diagnostic(C_ERROR_TOO_MANY_ARGUMENTS_TO_FUNCTION_LIKE_MACRO,
                                    ctx,
                                    macro_name_token, "too many arguments provided to function-like macro invocation");
            throw;
        }

        struct macro_parameter* p_current_parameter = macro->parameters;
        struct macro_argument* _Owner p_argument = calloc(1, sizeof(struct macro_argument));
        if (p_argument == NULL)
        {
            throw;
        }

        p_argument->macro_parameter = p_current_parameter;
        //collect next arguments...
        while (input_list->head != NULL)
        {
            if (input_list->head->type == '(')
            {
                count++;
                token_list_clone_and_add(&p_argument->tokens, input_list->head);
                match_token_level(&macro_argument_list.tokens, input_list, '(', level, ctx);
            }
            else if (input_list->head->type == ')')
            {
                count--;
                if (count == 0)
                {
                    match_token_level(&macro_argument_list.tokens, input_list, ')', level, ctx);
                    argument_list_add(&macro_argument_list, p_argument);
                    p_argument = NULL; //MOVED

                    if (p_current_parameter->next != NULL)
                    {
                        p_current_parameter = p_current_parameter->next;
                        if (strcmp(p_current_parameter->name, "__VA_ARGS__") == 0)
                        {
                            //we add this argument as being empty
                            p_argument = calloc(1, sizeof(struct macro_argument));
                            if (p_argument == NULL)
                            {
                                throw;
                            }

                            p_argument->macro_parameter = p_current_parameter;
                            argument_list_add(&macro_argument_list, p_argument);
                            p_argument = NULL; //MOVED
                        }
                        else
                        {
                            preprocessor_diagnostic(C_ERROR_TOO_FEW_ARGUMENTS_TO_FUNCTION_LIKE_MACRO,
                                                    ctx,
                                                    macro_name_token,
                                                    "too few arguments provided to function-like macro invocation");
                            throw;
                        }
                    }

                    break;
                }
                else
                {
                    token_list_clone_and_add(&p_argument->tokens, input_list->head);
                    match_token_level(&macro_argument_list.tokens, input_list, ')', level, ctx);
                }
            }
            else if (count == 1 && input_list->head->type == ',')
            {
                if (strcmp(p_current_parameter->name, "__VA_ARGS__") == 0)
                {
                    token_list_clone_and_add(&p_argument->tokens, input_list->head);
                    match_token_level(&macro_argument_list.tokens, input_list, ',', level, ctx);
                }
                else //if (count == 1)
                {
                    match_token_level(&macro_argument_list.tokens, input_list, ',', level, ctx);
                    argument_list_add(&macro_argument_list, p_argument);
                    p_argument = NULL; /*MOVED*/

                    p_argument = calloc(1, sizeof(struct macro_argument));
                    if (p_argument == NULL)
                    {
                        throw;
                    }

                    if (p_current_parameter->next == NULL)
                    {
                        preprocessor_diagnostic(C_ERROR_TOO_MANY_ARGUMENTS_TO_FUNCTION_LIKE_MACRO,
                                                ctx,
                                                macro_argument_list.tokens.tail,
                                                "too many arguments provided to function-like macro invocation");
                        macro_argument_delete(p_argument);
                        p_argument = NULL; //DELETED
                        throw;
                    }

                    p_current_parameter = p_current_parameter->next;

                    p_argument->macro_parameter = p_current_parameter;
                }
            }
            else
            {
                token_list_clone_and_add(&p_argument->tokens, input_list->head);
                prematch_level(ctx, &macro_argument_list.tokens, input_list, level, 1);
            }
        }

        if (p_argument != NULL)
        {
            pre_unexpected_end_of_file(macro_argument_list.tokens.tail, ctx);
            macro_argument_delete(p_argument);
            p_argument = NULL;
            throw;
        }
    }
    catch
    {
    }

    return macro_argument_list;
}

struct token_list expand_macro(struct preprocessor_ctx* ctx, struct macro_expanded* _Opt p_list, struct macro* macro, struct macro_argument_list* arguments, int level, const struct token* _Opt origin);
struct token_list replacement_list_reexamination(struct preprocessor_ctx* ctx, struct macro_expanded* _Opt p_list, struct token_list* oldlist, int level, const struct token* _Opt origin);

struct token_list macro_copy_replacement_list(struct preprocessor_ctx* ctx, const struct macro* macro, const struct token* _Opt origin);

/*
    #define hash_hash # ## #
    #define mkstr(a) # a
    #define in_between(a) mkstr(a)
    #define join(c, d) in_between(c hash_hash d)

    hash_hash

    join(x, y)
*/
static struct token_list concatenate(struct preprocessor_ctx* ctx, struct token_list* input_list)
{
    //printf("input="); print_list(input_list);

    struct token_list r = { 0 };
    try
    {
        /* TODO: merge tokens from the same macro object */
        //struct token* p_previousNonBlank = 0;
        while (input_list->head)
        {
            //printf("r="); print_list(&r);
            //printf("input="); print_list(input_list);

            //#def macro
            //_Assert(!(input_list->head->flags & TK_FLAG_HAS_NEWLINE_BEFORE));
            if (input_list->head->type == '##')
            {
                if (r.tail == NULL)
                {
                    preprocessor_diagnostic(C_ERROR_PREPROCESSOR_MISSING_MACRO_ARGUMENT,
                                            ctx,
                                            input_list->head, "missing macro argument");
                    break;
                }
                /*
            * arranca ## do input (sem adicionar)
            */
                token_list_pop_front(input_list);

                struct osstream ss = { 0 };

                /*
            *  Faz uma string com o fim r + começo do input (## ja foi removido)
            */
                if (r.tail->lexeme[0] != '\0')
                    ss_fprintf(&ss, "%s", r.tail->lexeme);

                if (input_list->head && input_list->head->lexeme[0] != '\0')
                    ss_fprintf(&ss, "%s", input_list->head->lexeme);

                /* copy the level to generate a new matching token */
                int level = input_list->head ? input_list->head->level : 0;

                /*
            * Já paga do input o token usado na concatenacao
            */
                token_list_pop_front(input_list);

                /*
            * Faz um novo token com a string montada
            */
                struct tokenizer_ctx tctx = { 0 };
                struct token_list newlist = { 0 };

                if (ss.c_str != NULL)
                {
                    newlist = tokenizer(&tctx, ss.c_str, NULL, level, TK_FLAG_NONE);
                }

                if (newlist.head)
                {
                    newlist.head->flags = r.tail->flags;
                }
                else
                {
                    struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                    if (p_new_token == NULL)
                    {
                        ss_close(&ss);
                        throw;
                    }
                    char* _Owner temp = strdup("");
                    if (temp == NULL)
                    {
                        ss_close(&ss);
                        token_delete(p_new_token);
                        throw;
                    }
                    p_new_token->lexeme = temp;
                    p_new_token->type = TK_PLACEMARKER;
                    token_list_add(&newlist, p_new_token);
                    assert(newlist.head != NULL);
                    newlist.head->flags = r.tail->flags;
                }
                /*
            * Arranca o anterior do r que foi usado para formar string
            */
                token_list_pop_back(&r);

                /* append the new token to the end of r */
                token_list_append_list(&r, &newlist);

                ss_close(&ss);

                token_list_destroy(&newlist);

                if (input_list->head == NULL)
                    break;
            }
            else
            {
                prematch(ctx, &r, input_list, true);
            }
        }
    }
    catch
    {
    }

    return r;
}

/*
check if the argument list that corresponds to a trailing ...
of the parameter list is present and has a non-empty substitution.
*/
static bool has_argument_list_empty_substitution(struct preprocessor_ctx* ctx,
                                                 struct macro_expanded* _Opt p_list_opt,
                                                 struct macro_argument_list* p_macro_argument_list,
                                                 const struct token* _Opt origin)
{
    if (p_macro_argument_list->head == NULL)
        return true;

    struct macro_argument* p_va_args_argument =
        find_macro_argument_by_name(p_macro_argument_list, "__VA_ARGS__");

    if (p_va_args_argument)
    {
        if (p_va_args_argument->tokens.head == NULL)
            return true;

        struct token_list argumentlist = copy_argument_list(p_va_args_argument);

        struct token_list r4 = replacement_list_reexamination(ctx, p_list_opt, &argumentlist, 0, origin);
        const bool results_in_empty_substituition = (r4.head == NULL || r4.head->type == TK_PLACEMARKER);
        token_list_destroy(&r4);

        token_list_destroy(&argumentlist);

        return results_in_empty_substituition;
    }

    return false;
}

static struct token_list replace_macro_arguments(struct preprocessor_ctx* ctx, struct macro_expanded* _Opt p_list_opt, struct token_list* input_list, struct macro_argument_list* arguments, const struct token* _Opt origin)
{
    struct token_list r = { 0 };

    try
    {
        while (input_list->head)
        {
            assert(!(input_list->head->flags & TK_FLAG_HAS_NEWLINE_BEFORE));
            assert(!token_is_blank(input_list->head));
            assert(r.tail == NULL || !token_is_blank(r.tail));
            struct macro_argument* p_argument = NULL;
            if (input_list->head->type == TK_IDENTIFIER)
            {
                if (strcmp(input_list->head->lexeme, "__VA_OPT__") == 0)
                {
                    token_list_pop_front(input_list); //pop __VA_OPT__
                    token_list_pop_front(input_list); //pop (
                    int parenteses_count = 1; //we already have one

                    const bool discard_va_opt =
                        has_argument_list_empty_substitution(ctx, p_list_opt, arguments, origin);

                    if (r.tail != NULL && r.tail->type == '#')
                    {
                        /* #__VA_OPT__(content): content is replaced, ## applied, then it becomes one string literal (C23 6.10.5.2) */
                        struct token* p_close = input_list->head;
                        for (; p_close; p_close = p_close->next)
                        {
                            if (p_close->type == '(') parenteses_count++;
                            else if (p_close->type == ')') parenteses_count--;

                            if (parenteses_count == 0)
                                break;
                        }

                        if (p_close == NULL)
                        {
                            pre_unexpected_end_of_file(r.tail, ctx);
                            throw;
                        }

                        struct token_list content = { 0 };
                        if (p_close != input_list->head)
                        {
                            content = token_list_remove_get(input_list, input_list->head, p_close->prev);
                        }
                        token_list_pop_front(input_list); //pop )

                        struct token_list replaced = { 0 };
                        if (!discard_va_opt && content.head != NULL)
                        {
                            struct token_list substituted = replace_macro_arguments(ctx, p_list_opt, &content, arguments, origin);
                            replaced = concatenate(ctx, &substituted);
                            token_list_destroy(&substituted);
                        }
                        token_list_destroy(&content);

                        /* placemarkers are removed before the content is stringified */
                        struct token* p_token = replaced.head;
                        while (p_token)
                        {
                            struct token* p_next = p_token->next;
                            if (p_token->type == TK_PLACEMARKER)
                            {
                                token_list_remove(&replaced, p_token, p_token);
                            }
                            p_token = p_next;
                        }

                        if (ctx->n_errors > 0)
                        {
                            token_list_destroy(&replaced);
                            throw;
                        }

                        char* _Owner s = token_list_join_tokens(&replaced, true);
                        token_list_destroy(&replaced);
                        if (s == NULL)
                        {
                            throw;
                        }

                        struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);
                        if (p_new_token == NULL)
                        {
                            free(s);
                            throw;
                        }

                        /* the # is replaced by the string literal */
                        p_new_token->lexeme = s;
                        p_new_token->type = TK_STRING_LITERAL;
                        p_new_token->flags = r.tail->flags;
                        token_list_pop_back(&r);
                        token_list_add(&r, p_new_token);
                        continue;
                    }

                    if (discard_va_opt)
                    {
                        //discard all tokens __VA_OPT__(...)
                        while (input_list->head)
                        {
                            if (input_list->head->type == '(') parenteses_count++;
                            else if (input_list->head->type == ')') parenteses_count--;
                            token_list_pop_front(input_list);
                            if (parenteses_count == 0)
                                break;
                        }

                        /*
                          When __VA_OPT__(...) is discarded it is replaced by a
                          placemarker. Without it, a neighbor ## would be left
                          with a missing operand, for example
                          __VA_OPT__(X)##__VA_OPT__(X) with no variable arguments                          
                        */
                        const bool next_is_concat =
                            input_list->head != NULL && input_list->head->type == '##';

                        const bool previous_is_concat =
                            r.tail != NULL && r.tail->type == '##';

                        if (next_is_concat || previous_is_concat)
                        {
                            struct token* _Owner p_placemarker = calloc(1, sizeof * p_placemarker);
                            if (p_placemarker == NULL)
                                throw;

                            char* _Owner temp = strdup("");
                            if (temp == NULL)
                            {
                                token_delete(p_placemarker);
                                throw;
                            }
                            p_placemarker->lexeme = temp;
                            p_placemarker->type = TK_PLACEMARKER;
                            token_list_add(&r, p_placemarker);
                        }
                    }
                    else
                    {
                        // Search and remove the last balanced ')'
                        struct token* p_token = input_list->head;
                        for (; p_token; p_token = p_token->next)
                        {
                            if (p_token->type == '(') parenteses_count++;
                            else if (p_token->type == ')') parenteses_count--;

                            if (parenteses_count == 0)
                                break;
                        }
                        if (p_token)
                        {
                            token_list_remove(input_list, p_token, p_token);
                        }
                    }
                    continue;
                }

                p_argument = find_macro_argument_by_name(arguments, input_list->head->lexeme);
            }

            if (p_argument)
            {
                if (r.tail != NULL && r.tail->type == '#')
                {

                    /*
                  deleta nome parametro da lista
                  antes copia flags dele
                */

                    const enum token_flags flags = r.tail->flags;
                    token_list_pop_front(input_list);

                    //deleta tambem # do fim
                    while (token_is_blank(r.tail))
                    {
                        token_list_pop_back(&r);
                    }
                    token_list_pop_back(&r);

                    ///----------------------------
                    //transforma tudo em string e coloca no resultado
                    struct token_list argumentlist = copy_argument_list(p_argument);
                    char* _Owner s = token_list_join_tokens(&argumentlist, true);
                    if (s == NULL)
                    {
                        token_list_destroy(&argumentlist);
                        preprocessor_diagnostic(C_ERROR_UNEXPECTED,
                                                ctx,
                                                input_list->head, "unexpected");
                        throw;
                    }
                    struct token* _Owner p_new_token = calloc(1, sizeof * p_new_token);

                    if (p_new_token == NULL)
                    {
                        free(s);
                        token_list_destroy(&argumentlist);
                        throw;
                    }

                    p_new_token->lexeme = s;
                    p_new_token->type = TK_STRING_LITERAL;
                    p_new_token->flags = flags;
                    token_list_add(&r, p_new_token);
                    token_list_destroy(&argumentlist);
                    continue;
                }
                else if (r.tail != NULL && r.tail->type == '##')
                {
                    //estou parametro e anterior era ##
                    token_list_pop_front(input_list);
                    struct token_list argumentlist = copy_argument_list(p_argument);
                    token_list_append_list(&r, &argumentlist);
                    token_list_destroy(&argumentlist);
                }
                else if (input_list->head->next && input_list->head->next->type == '##')
                {
                    //estou no parametro e o da frente eh ##
                    int flags = input_list->head->flags;
                    //tira nome parametro a lista
                    token_list_pop_front(input_list);
                    //passa tudo p resultado
                    struct token_list argumentlist = copy_argument_list(p_argument);
                    if (argumentlist.head != NULL)
                    {
                        argumentlist.head->flags = flags;
                    }
                    token_list_append_list(&r, &argumentlist);
                    // ja passa o ## tambem
                    prematch(ctx, &r, input_list, true);
                    token_list_destroy(&argumentlist);
                }
                else
                {
                    const int flags = input_list->head->flags;

                    //remove nome parametro do input
                    token_list_pop_front(input_list);

                    if (p_argument->macro_parameter == NULL)
                    {
                        throw;
                    }

                    if (!p_argument->already_expanded)
                    {
                        /*
                      https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3457.htm#number-of-expansions
                      For each such parameter this expansion is performed exactly once,
                      and then preprocessing tokens naming the parameter are each replaced
                      with the resulting token list.
                    */
                        struct token_list copy_list = copy_argument_list(p_argument);
                        struct token_list r4 = replacement_list_reexamination(ctx, p_list_opt, &copy_list, 0, origin);
                        token_list_swap(&p_argument->expanded_list, &r4);
                        token_list_destroy(&r4);
                        p_argument->already_expanded = true;
                        token_list_destroy(&copy_list);
                    }

                    //Use the previous expansion
                    struct token_list copy_list = copy_argument_list_tokens(&p_argument->expanded_list);
                    if (copy_list.head)
                    {
                        //fix flags
                        copy_list.head->flags = flags;
                    }
                    token_list_append_list(&r, &copy_list);
                    token_list_destroy(&copy_list);
                    if (ctx->n_errors > 0)
                    {
                        throw;
                    }
                }
            }
            else
            {
                prematch(ctx, &r, input_list, true);
            }
        }
    }
    catch
    {
    }

    return r;
}

struct token_list concatenate(struct preprocessor_ctx* ctx, struct token_list* input_list);

static bool macro_already_expanded(struct macro_expanded* _Opt p_list, const char* name)
{
    struct macro_expanded* p_item = p_list;
    while (p_item)
    {
        if (strcmp(name, p_item->name) == 0)
        {
            return true;
        }
        p_item = p_item->p_previous;
    }
    return false;
}

static char* _Owner decode_pragma_string(const char* literal)
{
    /*
  The string literal is destringized
  - by deleting any encoding prefix,
  - deleting the leading and trailing double-quotes,
  - replacing each escape sequence \" by a double-quote,
  - and replacing each escape sequence \\ by a single backslash.
*/

    while (*literal != '"')
        literal++; //skip string prefix u8 etc

    literal++; //skip leading double-quotes

    size_t len = 0;
    const char* p = literal;

    // Compute the maximum possible length
    p = literal;
    while (*p && *p != '"')
    {
        if (*p == '\\' && *(p + 1))
        {
            p++;
            switch (*p)
            {
            case '"':
            case '\\':
                break;

            default:
                len++;
            }
        }

        len++;
        p++;
    }

    char* _Owner result = malloc(len + 1);
    if (!result) return NULL;

    char* out = result; //lint 30
    p = literal;
    while (*p && *p != '"')
    {
        if (*p == '\\' && *(p + 1))
        {
            p++;
            switch (*p)
            {
            case '"':
            case '\\':
                break;

            default:
                *out++ = '\\';
                break;
            }
        }

        *out++ = *p;
        p++;
    }
    *out = '\0';
    return result;
}

static struct token_list operator_pragma(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    struct token_list r = { 0 };
    try
    {
        if (input_list->head == NULL ||
            input_list->head->type != TK_IDENTIFIER)
        {
            throw; //internal error
        }

        prematch(ctx, &r, input_list, is_active);

        /*
            Inside an inactive block prematch DELETES the token instead of
            appending it (unless -keep-inactive-tokens), so there may be
            nothing here to mark. `#if 0 / _Pragma("once") / #endif` used to
            dereference a null r.tail and crash.
        */
        if (r.tail != NULL)
        {
            r.tail->type = TK_PRAGMA;
            r.tail->flags |= TK_FLAG_FINAL;
        }

        skip_blanks_level(&r, input_list, level);

        if (input_list->head->type != '(')
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                                    ctx,
                                    input_list->head,
                                    "expected '('");
            throw; //internal error
        }

        token_list_pop_front(input_list); // (

        skip_blanks_level(&r, input_list, level);

        if (input_list->head->type != TK_STRING_LITERAL)
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                                    ctx,
                                    input_list->head,
                                    "expected string");
            throw; //internal error
        }

        char* _Owner line = decode_pragma_string(input_list->head->lexeme);
        if (line == NULL)
            throw;

        const struct token* p_string_origin = input_list->head->token_origin;
        const int string_line = input_list->head->line;
        const int string_col = input_list->head->col;

        token_list_pop_front(input_list); // ""

        struct tokenizer_ctx tctx = { 0 };
        struct token_list r0 = tokenizer(&tctx, line, "", 0, TK_FLAG_NONE);
        free(line);

        token_list_pop_front(&r0); /* begin of file token, the token_origin of r0 */
        token_list_set_file(&r0, p_string_origin, string_line, string_col);

        if (is_active)
        {
            token_list_append_list(&r, &r0); //)
        }
        else
        {
            /*
                An inactive block produces nothing. Letting the pragma's own
                tokens through left them in the stream for the parser to trip
                over ("expected declaration not 'once'"), and printing that
                diagnostic read the token_origin popped just above -- a
                use-after-free. See `#if 0 / _Pragma("once") / #endif`.
            */
            token_list_destroy(&r0);
        }

        skip_blanks_level(&r, input_list, level);

        if (input_list->head->type != ')')
        {
            preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                                    ctx,
                                    input_list->head,
                                    "expected '('");
            throw; //internal error
        }

        prematch(ctx, &r, input_list, is_active); //)

        /*
            Same as the opening token above: nothing was appended when the
            block is inactive.
        */
        if (r.tail != NULL)
        {
            r.tail->type = TK_PRAGMA_END;
            r.tail->flags |= TK_FLAG_FINAL;
        }
    }
    catch
    {
        token_list_clear(&r);
    }
    return r;
}

struct token_list replacement_list_reexamination(struct preprocessor_ctx* ctx,
    struct macro_expanded* _Opt p_list_opt,
                                                 struct token_list* oldlist,
                                                 int level,
                                                 const struct token* _Opt origin)
{
    struct token_list r = { 0 };
    try
    {
        /* replacement_list_reexamination */
        /*
    For both object-like and function-like macro invocations, before the replacement list is reexamined
    for more macro names to replace, each instance of a ## preprocessing token in the replacement list
    (not from an argument) is deleted and the preceding preprocessing token is concatenated with the
    following preprocessing token.
    */
        struct token_list new_list = concatenate(ctx, oldlist);
        while (new_list.head != NULL)
        {
            if (new_list.head->type == TK_IDENTIFIER &&
                strcmp(new_list.head->lexeme, "_Pragma") == 0)
            {
                struct token_list list = operator_pragma(ctx, &new_list, true, level);
                token_list_append_list(&new_list, &list);
                continue;
            }

            struct macro* macro = NULL;
            if (new_list.head->type == TK_IDENTIFIER)
            {
                macro = find_macro(ctx, new_list.head->lexeme);
                if (macro && macro_already_expanded(p_list_opt, new_list.head->lexeme))
                {
                    /* painted blue even without a '(' after it: `t(t(g)(0) + t)(1)` keeps `t(1)` (6.10.3.4) */
                    new_list.head->type = TK_IDENTIFIER_RECURSIVE_MACRO;
                    macro = NULL;
                }
                else if (macro && (new_list.head->flags & TK_FLAG_MACRO_NOT_INVOKED))
                {
                    macro = NULL;
                }
                else if (macro &&
                    macro->is_function &&
                    !preprocessor_token_ahead_skiping_blanks_and_new_line(new_list.head, '('))
                {
                    /* final unless the name is last in the list: a later '(' from another expansion must not invoke it (issue #20) */
                    if (!token_list_only_blanks_after(new_list.head))
                    {
                        new_list.head->flags |= TK_FLAG_MACRO_NOT_INVOKED;
                    }
                    macro = NULL;
                }
                else if (macro &&
                    macro->is_function &&
                    !macro_call_is_complete(new_list.head))
                {
                    /* the ')' is beyond this list (`#define h g(~` then `h 5)`): the outer scan, which has the source tokens, invokes it */
                    macro = NULL;
                }

                if (ctx->conditional_inclusion)
                {
                    /*
                    When we are expanding in conditional inclusion the defined macro or defined (macro)
                    is not expanded and is considered later
                */
                    if (r.tail &&
                        r.tail->type == TK_IDENTIFIER &&
                        strcmp(r.tail->lexeme, "defined") == 0)
                    {
                        macro = NULL;
                    }
                    else if (r.tail &&
                        r.tail->type == '(')
                    {
                        struct token* previous = r.tail->prev;
                        if (previous != NULL &&
                            previous->type == TK_IDENTIFIER &&
                            strcmp(previous->lexeme, "defined") == 0)
                        {
                            macro = NULL;
                        }
                    }
                }

            }
            if (macro)
            {
                int flags = new_list.head->flags;
                struct macro_argument_list arguments = collect_macro_arguments(ctx, macro, &new_list, level);
                if (ctx->n_errors > 0)
                {
                    macro_argument_list_destroy(&arguments);
                    token_list_destroy(&new_list);
                    throw;
                }

                struct token_list r3 = expand_macro(ctx, p_list_opt, macro, &arguments, level, origin);
                if (ctx->n_errors > 0)
                {
                    token_list_destroy(&new_list);
                    token_list_destroy(&r3);
                    macro_argument_list_destroy(&arguments);
                    throw;
                }

                if (r3.head)
                {
                    r3.head->flags = flags | (r3.head->flags & TK_FLAG_MACRO_NOT_INVOKED);
                }
                token_list_append_list_at_beginning(&new_list, &r3);
                macro_argument_list_destroy(&arguments);
                token_list_destroy(&r3);
            }
            else
            {
                /*
             This is a good place to set the level and macro flags
             because there is always a macro rescan at the end
            */
                new_list.head->level = level;
                new_list.head->flags |= TK_FLAG_MACRO_EXPANDED;

                //OBS: #def macro have newlinew
                //_Assert(!(new_list.head->flags & TK_FLAG_HAS_NEWLINE_BEFORE));
                prematch(ctx, &r, &new_list, true); //it wasn't macro
            }
        }
    }
    catch
    {
    }

    return r;
}



int lexeme_cmp(const char* s1, const char* s2)
{
    while (*s1 && *s2)
    {

        while ((s1[0] == '\\' && s1[1] == '\n'))
        {
            s1++;
            s1++;
        }

        while (s2[0] == '\\' && s2[1] == '\n')
        {
            s2++;
            s2++;
        }

        if (*s1 != *s2)
            break;

        s1++;
        s2++;
    }

    while ((s1[0] == '\\' && s1[1] == '\n'))
    {
        s1++;
        s1++;
    }

    while (s2[0] == '\\' && s2[1] == '\n')
    {
        s2++;
        s2++;
    }

    return *(const unsigned char*)s1 - *(const unsigned char*)s2;
}

void remove_line_continuation(char* s)
{
    char* pread = s;
    char* pwrite = s;
    while (*pread)
    {
        if (pread[0] == '\\' &&
            (pread[1] == '\n' ||
                (pread[1] == '\r' && pread[2] == '\n'))
            )
        {
            if (pread[1] == '\r' && pread[2] == '\n')
            {
                pread++;
                pread++;
                pread++;
            }
            else
            {
                pread++;
                pread++;
            }

        }
        else
        {
            *pwrite = *pread;
            pread++;
            pwrite++;
        }
    }
    *pwrite = *pread;
}

struct token_list copy_replacement_list_core(const struct preprocessor_ctx* ctx,
    const struct token_list* list,
    bool new_line_is_space)
{
    //Makes a copy of the tokens by trimming the beginning and end 
    //any space in comments etc. becomes a single space
    struct token_list r = { 0 };

    try
    {
        const struct token* current = list->head;

        /* remove all leading whitespace */
        if (!new_line_is_space)
        {
            while (current && token_is_blank(current))
            {
                current = current->next;
            }
        }
        else
        {
            while (current && (token_is_blank(current) || current->type == TK_NEWLINE))
            {
                current = current->next;
            }
        }

        /* remove leading space flag if present */
        bool is_first = true;

        for (; current;)
        {
            if (!new_line_is_space)
            {
                if (current && token_is_blank(current))
                {
                    if (current == list->tail)
                        break;

                    current = current->next;
                    continue;
                }
            }
            else
            {
                if (current && (token_is_blank(current) || current->type == TK_NEWLINE))
                {
                    if (current == list->tail)
                        break;

                    current = current->next;
                    continue;
                }
            }
            if (current == NULL) throw;

            struct token* token_added = token_list_clone_and_add(&r, current);
            if (token_added == NULL) throw; /* out of memory */

            if (!ctx->options.preprocess_def_macro && token_added->type == TK_PREPROCESSOR_LINE)
            {
                token_added->type = '#';
                char* _Owner p_new_lexeme = strdup("#");
                if (p_new_lexeme != NULL)
                {
                    free(token_added->lexeme);
                    token_added->lexeme = p_new_lexeme;
                }
            }

            if (token_added->flags & TK_FLAG_HAS_NEWLINE_BEFORE)
            {
                token_added->flags = token_added->flags & ~TK_FLAG_HAS_NEWLINE_BEFORE;
                token_added->flags |= TK_FLAG_HAS_SPACE_BEFORE;
            }
            if (is_first)
            {
                token_added->flags = token_added->flags & ~TK_FLAG_HAS_SPACE_BEFORE;
                token_added->flags = token_added->flags & ~TK_FLAG_HAS_NEWLINE_BEFORE;
                is_first = false;
            }
            remove_line_continuation(token_added->lexeme);

            if (current == list->tail)
                break;
            current = current->next;

        }
    }
    catch
    {
    }
    return r;
}

struct token_list copy_replacement_list(const struct preprocessor_ctx* ctx,
    const struct token_list* list)
{
    return copy_replacement_list_core(ctx, list, !ctx->options.preprocess_def_macro);
}

struct token_list macro_copy_replacement_list(struct preprocessor_ctx* ctx, const struct macro* macro, const struct token* _Opt origin)
{
    /*dynamic content macros*/
    if (strcmp(macro->name, "__LINE__") == 0)
    {
        struct tokenizer_ctx tctx = { 0 };
        char line[50] = { 0 };

        assert(origin != NULL);
        snprintf(line, sizeof line, "%d", origin->line); //lint 33 assert line 6508

        struct token_list r = tokenizer(&tctx, line, "", 0, TK_FLAG_NONE);

        token_list_pop_front(&r);

        if (r.head != NULL)
        {
            r.head->flags = TK_FLAG_NONE;
        }
        return r;
    }
    else if (strcmp(macro->name, "__FILE__") == 0)
    {
        char buffer[300] = { 0 };
        if (origin &&
            stringify(origin->token_origin ? origin->token_origin->lexeme : "", sizeof buffer, buffer) < 0)
        {
            //ops TODO
        }

        struct tokenizer_ctx tctx = { 0 };
        struct token_list r = tokenizer(&tctx, buffer, "", 0, TK_FLAG_NONE);
        token_list_pop_front(&r);
        if (r.head)
        {
            r.head->flags = TK_FLAG_NONE;
        }
        return r;
    }
    else if (strcmp(macro->name, "__COUNTER__") == 0)
    {
        char line[50] = { 0 };
        snprintf(line, sizeof line, "%d", ctx->count_macro_value);
        ctx->count_macro_value++;

        struct tokenizer_ctx tctx = { 0 };
        struct token_list r = tokenizer(&tctx, line, "", 0, TK_FLAG_NONE);
        token_list_pop_front(&r);

        if (r.head != NULL)
        {
            r.head->flags = TK_FLAG_NONE;
        }
        return r;
    }

    return copy_replacement_list(ctx, &macro->replacement_list);
}

void print_literal2(const char* s);

struct token_list expand_macro(struct preprocessor_ctx* ctx,
    struct macro_expanded* _Opt p_list_of_macro_expanded_opt,
                               struct macro* macro,
                               struct macro_argument_list* arguments,
                               int level,
                               const struct token* _Opt origin)
{
    macro->used = true;

    struct token_list r = { 0 };
    try
    {
        assert(!macro_already_expanded(p_list_of_macro_expanded_opt, macro->name));

        if (macro->is_function)
        {
            /* clear previous usage: each argument is expanded once per invocation, also inside #__VA_OPT__ */
            struct macro_argument* p_argument = arguments->head;
            while (p_argument)
            {
                p_argument->already_expanded = false;
                token_list_clear(&p_argument->expanded_list);
                p_argument = p_argument->next;
            }

            struct token_list copy = macro_copy_replacement_list(ctx, macro, origin);
            struct token_list copy2 = replace_macro_arguments(ctx, p_list_of_macro_expanded_opt, &copy, arguments, origin);

            struct macro_expanded macro_expanded = { 0 };
            macro_expanded.name = macro->name;
            macro_expanded.p_previous = p_list_of_macro_expanded_opt;

            struct token_list r2 = replacement_list_reexamination(ctx, &macro_expanded, &copy2, level, origin);

            token_list_append_list(&r, &r2);

            token_list_destroy(&copy);
            token_list_destroy(&copy2);
            token_list_destroy(&r2);

            if (ctx->n_errors > 0) throw;
        }
        else
        {
            struct token_list copy = macro_copy_replacement_list(ctx, macro, origin);

            struct macro_expanded macro_expanded = { 0 };
            macro_expanded.name = macro->name;
            macro_expanded.p_previous = p_list_of_macro_expanded_opt;

            struct token_list r3 = replacement_list_reexamination(ctx, &macro_expanded, &copy, level, origin);
            if (ctx->n_errors > 0)
            {
                token_list_destroy(&copy);
                token_list_destroy(&r3);
                throw;
            }

            token_list_append_list(&r, &r3);
            token_list_destroy(&copy);
            token_list_destroy(&r3);
        }


        if (ctx->options.preprocess_def_macro && macro->def_macro)
        {
            struct token_list r0 = { 0 };
            token_list_append_list(&r0, &r);

            struct token_list list2 = preprocessor(ctx, &r0, level + 1);
            struct tokenizer_ctx tctx = { 0 };
            const char* _Owner result = print_preprocessed_to_string2(list2.head);
            if (result == NULL)
            {
                token_list_destroy(&list2);
                token_list_destroy(&r0);
                throw;
            }

            token_list_clear(&r);
            r = tokenizer(&tctx, result, "", 0, TK_FLAG_MACRO_EXPANDED);
            struct token_list list3 = copy_replacement_list_core(ctx, &r, true);
            token_list_swap(&list3, &r);
            free(result);

            token_list_destroy(&list2);
            token_list_destroy(&list3);
            token_list_destroy(&r0);
        }

    }
    catch
    {
    }

    //printf("result=");
    //print_tokens(r.head);
    return r;
}
void print_token(bool color_enabled, const struct token* p_token);

static struct token_list text_line(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
      text-line:
      pp-tokens_opt new-line
*/
    struct token_list r = { 0 };

    try
    {
        while (input_list->head &&
            input_list->head->type != TK_PREPROCESSOR_LINE)
        {
            struct macro* macro = NULL;
            struct token* start_token = input_list->head;
            const struct token* origin = NULL;

            if (input_list->head->type == TK_IDENTIFIER &&
                strcmp(input_list->head->lexeme, "_Pragma") == 0)
            {
                struct token_list r0 = operator_pragma(ctx, input_list, is_active, level);
                token_list_append_list(&r, &r0);
                continue;
            }

            if (is_active && input_list->head->type == TK_IDENTIFIER)
            {
                /* -rename phase 2: the file is parsed only if the name appears */
                if (!ctx->rename_old_name_found &&
                    ctx->options.rename_old_name[0] != '\0' &&
                    strcmp(input_list->head->lexeme, ctx->options.rename_old_name) == 0)
                {
                    ctx->rename_old_name_found = true;
                }

                origin = input_list->head;
                if (!ctx->conditional_inclusion)
                    complete_identifier(ctx, input_list->head);
                macro = find_macro(ctx, input_list->head->lexeme);
                if (macro &&
                    ((input_list->head->flags & TK_FLAG_MACRO_NOT_INVOKED) ||
                        (macro->is_function &&
                            !preprocessor_token_ahead_skiping_blanks_and_new_line(input_list->head, '('))))
                {
                    macro = NULL;
                }

                if (ctx->conditional_inclusion)
                {
                    /*
                 Quando estamos expandindo em condinonal inclusion o defined macro ou defined (macro)
                 não é expandido e é considerado depois
                */

                    if (r.tail &&
                        r.tail->type == TK_IDENTIFIER &&
                        strcmp(r.tail->lexeme, "defined") == 0)
                    {
                        macro = NULL;
                    }
                    else if (r.tail &&
                        r.tail->type == '(')
                    {
                        struct token* previous = r.tail->prev;
                        if (previous != NULL &&
                            previous->type == TK_IDENTIFIER &&
                            strcmp(previous->lexeme, "defined") == 0)
                        {
                            macro = NULL;
                        }
                    }
                }
            }
            if (macro)
            {
                /* "Tetris" effect */
                // #define f(a) a
                // #define F g
                // F(1)
                //quero deixar F(g) na saida.
                //e toda parte de dentro escondida no caso  1
                //F(1)`a` acho que vou imprimir desta forma ou so fundo diferente
                //
                enum token_flags flags = input_list->head->flags;
                struct macro_argument_list arguments = collect_macro_arguments(ctx, macro, input_list, level);
                if (ctx->n_errors > 0)
                {
                    macro_argument_list_destroy(&arguments);
                    throw;
                }

                /* the macro name token was moved into arguments */
                assert(arguments.tokens.head != NULL);
                origin = arguments.tokens.head;
                start_token = arguments.tokens.head;

                /* expand_macro may change arguments, keep the position of the macro name */
                const struct token* const start_token_origin = start_token->token_origin; //lint 33 assert line 6745
                const int start_line = start_token->line; //lint 33 assert line 6745
                const int start_col = start_token->col; //lint 33 assert line 6745

                /* -find-definition: the macro name, or a macro name inside its arguments as written */
                if ((options_is_find_request(&ctx->options) && ctx->p_find_definition == NULL) || ctx->options.p_rename_list)
                {
                    find_definition_macro(ctx, origin, macro);
                    for (struct token* p = arguments.tokens.head; p && ctx->p_find_definition == NULL; p = p->next)
                    {
                        if (p->type == TK_IDENTIFIER)
                            find_definition_macro(ctx, p, find_macro(ctx, p->lexeme));
                    }

                    if (ctx->p_find_definition)
                    {
                        /* found: leave the preprocessor like an error */
                        macro_argument_list_destroy(&arguments);
                        throw;
                    }
                }

                struct token_list start_macro = expand_macro(ctx, NULL, macro, &arguments, level, origin);
                if (start_macro.head)
                {
                    start_macro.head->flags |= flags;
                }

                //seta nos tokens expandidos da onde eles vieram
                token_list_set_file(&start_macro, start_token_origin, start_line, start_col);

                token_list_append_list_at_beginning(input_list, &start_macro);

                if (ctx->flags & PREPROCESSOR_CTX_FLAGS_ONLY_FINAL)
                {
                }
                else
                {
                    if (level == 0 || CAKE_INCLUDE_EXTRA_TOKENS)
                        token_list_append_list(&r, &arguments.tokens);
                }

                //print_tokens(r.head);
                while (macro)
                {
                    macro = NULL;
                    if (input_list->head && input_list->head->type == TK_IDENTIFIER)
                    {
                        macro = find_macro(ctx, input_list->head->lexeme);
                        if (macro &&
                            ((input_list->head->flags & TK_FLAG_MACRO_NOT_INVOKED) ||
                                (macro->is_function &&
                                    !preprocessor_token_ahead_skiping_blanks_and_new_line(input_list->head, '('))))
                        {
                            macro = NULL;
                        }
                        if (macro)
                        {
                            // printf("tetris\n");
                            int flags2 = input_list->head->flags;
                            struct macro_argument_list arguments2 = collect_macro_arguments(ctx, macro, input_list, level);
                            if (ctx->n_errors > 0)
                            {
                                macro_argument_list_destroy(&arguments2);
                                macro_argument_list_destroy(&arguments);
                                token_list_destroy(&start_macro);
                                throw;
                            }

                            if (ctx->flags & PREPROCESSOR_CTX_FLAGS_ONLY_FINAL)
                            {
                            }
                            else
                            {
                                if (level == 0 || CAKE_INCLUDE_EXTRA_TOKENS)
                                {
                                    token_list_append_list(&r, &arguments2.tokens);
                                }
                            }

                            struct token_list r3 = expand_macro(ctx, NULL, macro, &arguments2, level, arguments2.tokens.head);
                            if (ctx->n_errors > 0)
                            {
                                macro_argument_list_destroy(&arguments2);
                                token_list_destroy(&r3);
                                macro_argument_list_destroy(&arguments);
                                token_list_destroy(&start_macro);
                                throw;
                            }

                            //seta nos tokens expandidos da onde eles vieram
                            token_list_set_file(&r3, start_token_origin, start_line, start_col);

                            if (r3.head)
                            {
                                r3.head->flags = flags2 | (r3.head->flags & TK_FLAG_MACRO_NOT_INVOKED);
                            }
                            token_list_append_list_at_beginning(input_list, &r3);
                            macro_argument_list_destroy(&arguments2);
                            token_list_destroy(&r3);
                        }
                    }
                }

                macro_argument_list_destroy(&arguments);
                token_list_destroy(&start_macro);

                continue;
                //exit tetris...
                //entao tudo foi expandido desde a primeiroa
            }
            else
            {
                if (input_list->head->flags & TK_FLAG_LINE_CONTINUATION &&
                    !(input_list->head->flags & TK_FLAG_MACRO_EXPANDED)
                    )
                {
                    /*
                   The only place were line-continuation are really necessary is
                   inside preprocessor directives.
                   Here we are inside text-line so we can send a info that
                   here is optional.
                */
                    if (input_list->head->type == TK_STRING_LITERAL)
                    {
                        preprocessor_diagnostic(W_LOCATION, ctx, input_list->head, "you can use \"adjacent\" \"strings\"");
                    }
                    else if (input_list->head->type == TK_LINE_COMMENT)
                        preprocessor_diagnostic(W_MULTI_LINE_COMMENT, ctx, input_list->head, "multi-line //comment");
                    else
                        preprocessor_diagnostic(W_LINE_SLICING, ctx, input_list->head, "unnecessary line-slicing");
                }

                bool blanks = token_is_blank(input_list->head) || input_list->head->type == TK_NEWLINE;
                bool is_final = is_active && !is_never_final(input_list->head->type);

                if (ctx->flags & PREPROCESSOR_CTX_FLAGS_ONLY_FINAL)
                {
                    if (is_final)
                    {
                        prematch(ctx, &r, input_list, is_active);
                        assert(r.tail != NULL);
                        r.tail->flags |= TK_FLAG_FINAL;
                    }
                    else
                    {
                        token_list_pop_front(input_list);
                    }
                }
                else
                {
                    if (blanks)
                    {
                        if (level == 0 || CAKE_INCLUDE_EXTRA_TOKENS)
                        {
                            prematch(ctx, &r, input_list, is_active);
                        }
                        else
                            token_list_pop_front(input_list);
                    }
                    else
                    {
                        if (level == 0 || CAKE_INCLUDE_EXTRA_TOKENS)
                        {
                            prematch(ctx, &r, input_list, is_active);
                            if (is_final)
                            {
                                assert(r.tail != NULL);
                                r.tail->flags |= TK_FLAG_FINAL;
                            }
                        }
                        else
                        {
                            if (is_final)
                            {
                                prematch(ctx, &r, input_list, is_active);
                                assert(r.tail != NULL);
                                r.tail->flags |= TK_FLAG_FINAL;
                            }
                            else
                            {
                                token_list_pop_front(input_list);
                            }
                        }
                    }
                }

            }
        }
    }
    catch
    {
    }

    return r;
}

struct token_list group_part(struct preprocessor_ctx* ctx, struct token_list* input_list, bool is_active, int level)
{
    /*
        group-part:
         if-section
         control-line
         text-line
         # non-directive
    */

    assert(input_list->head != NULL);

    if (input_list->head->type == TK_PREPROCESSOR_LINE) //lint 33 assert line 6957
    {
        if (preprocessor_token_ahead_is_identifier(input_list->head, "if") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "ifdef") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "ifndef"))
        {
            return if_section(ctx, input_list, is_active, level);
        }
        else if (preprocessor_token_ahead_is_identifier(input_list->head, "def"))
        {
            //C2Y
            return def_section(ctx, input_list, is_active, level);
        }
        else if (preprocessor_token_ahead_is_identifier(input_list->head, "include") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "include_next") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "embed") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "define") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "undef") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "warning") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "line") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "error") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "pragma") ||
            preprocessor_token_ahead_is(input_list->head, TK_NEWLINE)) //lint 35 assert line 6957
        {
            return control_line(ctx, input_list, is_active, level);
        }
        else
        {
            /* #de| - a directive name being typed */
            preprocessor_auto_complete(ctx, input_list->head); //lint 35 assert line 6957

            if (is_active)
            {
                struct token* p_token = preprocessor_look_ahead_core(input_list->head); //lint 35 assert line 6957
                const char* directive_name = p_token ? p_token->lexeme : "";
                /*
               13 The execution of a non-directive preprocessing directive results in undefined behavior.
            */
                preprocessor_diagnostic(C_ERROR_INVALID_PREPROCESSING_DIRECTIVE,
                                        ctx,
                                        input_list->head,
                                        "invalid preprocessor directive '#%s'", directive_name);
            }
            /* consume the # to keep it symmetrical */
            return non_directive(ctx, input_list, level, is_active);
        }
    }
    return text_line(ctx, input_list, is_active, level);
}

struct token_list preprocessor(struct preprocessor_ctx* ctx, struct token_list* input_list, int level)
{
    struct token_list r = { 0 };
    if (input_list->head == NULL)
    {
        return r;
    }

    if (input_list->head->type == TK_BEGIN_OF_FILE)
    {
        prematch_level(ctx, &r, input_list, 1, true); //sempre coloca
    }

    struct token_list g = group_opt(ctx, input_list, true /*active*/, level);
    token_list_append_list(&r, &g);
    token_list_destroy(&g);

    if (ctx->n_errors == 0 &&
        input_list->head != NULL &&
        input_list->head->type == TK_PREPROCESSOR_LINE &&
        (preprocessor_token_ahead_is_identifier(input_list->head, "endif") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "else") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "elif") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "elifdef") ||
            preprocessor_token_ahead_is_identifier(input_list->head, "elifndef")))
    {
        /*
           endif etc, are all consumed after group->group-part->if-section.
           Findind any of then here means it was not inside if-section.
         */

        struct token* p_token = preprocessor_look_ahead_core(input_list->head);
        const char* directive_name = p_token ? p_token->lexeme : "";
        preprocessor_diagnostic(C_ERROR_UNEXPECTED_TOKEN,
                                ctx,
                                input_list->head,
                                "#%s without #if", directive_name);
    }

    return r;
}

/*
  Macros defined outside the source (standard, builtin, -D): never reported
  as unused, and with no definition token - the tokens that defined them
  are destroyed right after, so p_name_token would dangle.
*/
void preprocessor_mark_predefined_macros(struct preprocessor_ctx* ctx)
{
    struct hash_map* map = &ctx->macros;
    if (map->table != NULL)
    {
        for (int i = 0; i < map->capacity; i++)
        {
            struct map_entry* pentry = map->table[i];

            while (pentry != NULL)
            {
                assert(pentry->data.p_macro != NULL);
                struct macro* macro = pentry->data.p_macro;
                macro->used = true;
                macro->p_name_token = NULL;
                pentry = pentry->next;
            }
        }
    }
}

bool is_file_under_project_folder(const struct global_unused_list* p, const char* file)
{
    return p->root_dir == NULL || path_is_under(file, p->root_dir);
}

void preprocessor_register_unused_macros(const struct preprocessor_ctx* ctx, struct global_unused_list* p)
{
    const struct hash_map* map = &ctx->macros;
    if (map->table == NULL)
        return;

    for (int i = 0; i < map->capacity; i++)
    {
        for (const struct map_entry* pentry = map->table[i]; pentry != NULL; pentry = pentry->next)
        {
            assert(pentry->data.p_macro != NULL);

            const struct macro* macro = pentry->data.p_macro;
            const struct token* p_name = macro->p_name_token; //lint 33 assert line 7092
            if (p_name == NULL || p_name->token_origin == NULL)
                continue; /* standard, builtin or -D */

            /* reported only when defined under the project directory: not system or library headers */
            const char* file = p_name->token_origin->lexeme;
            if (!is_file_under_project_folder(p, file))
                continue; /* never reported, so not kept */

            global_unused_register(p, GLOBAL_UNUSED_MACRO, macro->name, file, p_name->line, macro->used, true); //lint 33 33 assert line 7092
        }
    }
}

// cake.json always lives next to the cake executable
void get_cake_config_path(char* out, size_t out_size)
{
    char executable_path[FS_MAX_PATH - sizeof(CAKE_CONFIG_FILE_NAME)] = { 0 };
    get_self_path(executable_path, sizeof(executable_path));
    dirname(executable_path);
    snprintf(out, out_size, "%s/" CAKE_CONFIG_FILE_NAME, executable_path);
}

int preprocessor_load_config(struct preprocessor_ctx* ctx)
{
    ctx->cake_config_found = false;

    /*
        cake's own headers (<exe dir>/include) are always the first include
        directory - built in, not listed in cake.json.
    */
    char executable_path[FS_MAX_PATH - sizeof("/include")] = { 0 };
    get_self_path(executable_path, sizeof(executable_path));
    dirname(executable_path);
    char cake_include_dir[FS_MAX_PATH] = { 0 };
    snprintf(cake_include_dir, sizeof cake_include_dir, "%s/include", executable_path);
    include_dir_add(&ctx->include_dir, cake_include_dir);
    if (ctx->options.show_includes)
    {
        printf(".%s (built-in)\n", cake_include_dir);
    }

    if (ctx->options.no_includes)
    {
        /* -no-includes: every include directory comes from -I */
        return 0;
    }

    char cake_config_path[FS_MAX_PATH] = { 0 };
    get_cake_config_path(cake_config_path, sizeof cake_config_path);

    char* _Owner str = read_file(cake_config_path, true);

    if (str)
    {
        ctx->cake_config_found = true;
        if (ctx->options.show_includes)
        {
            printf(".%s\n", cake_config_path);
        }
    }
    else
    {
        if (ctx->options.show_includes)
        {
            printf(".(" CAKE_CONFIG_FILE_NAME " not found)\n");
        }
        return ENOENT;
    }

    struct json_value* _Owner root = json_parse(str, NULL);
    free(str);

    if (root == NULL)
    {
        return 0;
    }

    const struct json_value* dirs = json_find_member(root, "include_dirs");
    if (dirs && dirs->type == JSON_ARRAY)
    {
        for (const struct json_value* item = dirs->first_child;
             item != NULL;
             item = item->next)
        {
            if (item->type == JSON_STRING && item->string != NULL)
            {
                include_dir_add(&ctx->include_dir, item->string);
            }
        }
    }

    /*
        cake.json "diagnostics-color": boolean default for diagnostics.
        false = no colors, true = colors.
    */
    const struct json_value* color = json_find_member(root, "diagnostics-color");
    if (color != NULL && color->type == JSON_FALSE)
    {
        ctx->options.color_disabled = true;
    }
    else if (color != NULL && color->type == JSON_TRUE)
    {
        ctx->options.color_disabled = false;
    }

    json_delete(root);

    return 0;
}

static bool is_builtin_macro(const char* name)
{
    if (strcmp(name, "__FILE__") == 0)
        return true;

    if (strcmp(name, "__CAKE__") == 0)
        return true;

    return false;
}

static void add_builtin_define(struct preprocessor_ctx* ctx, const char* text)
{
    struct tokenizer_ctx tctx = { 0 };
    struct token_list l2 = tokenizer(&tctx, text, "define", 0, TK_FLAG_NONE);
    struct token_list tl2 = preprocessor(ctx, &l2, 0);
    token_list_append_list(&ctx->input_list, &tl2);
    token_list_append_list(&ctx->input_list, &l2);
}

/* C spelling of an integer object_type; with is_unsigned, the unsigned one */
static const char* _Notnull object_type_spelling(enum object_type type, bool is_unsigned)
{
    switch (type)
    {
    case TYPE_SIGNED_CHAR:
    case TYPE_UNSIGNED_CHAR:
        return is_unsigned ? "unsigned char" : "signed char";
    case TYPE_SIGNED_SHORT:
    case TYPE_UNSIGNED_SHORT:
        return is_unsigned ? "unsigned short" : "short";
    case TYPE_SIGNED_INT:
    case TYPE_UNSIGNED_INT:
        return is_unsigned ? "unsigned int" : "int";
    case TYPE_SIGNED_LONG:
    case TYPE_UNSIGNED_LONG:
        return is_unsigned ? "unsigned long" : "long";
    case TYPE_SIGNED_LONG_LONG:
    case TYPE_UNSIGNED_LONG_LONG:
        return is_unsigned ? "unsigned long long" : "long long";
    default:
        break;
    }
    return "int";
}

void add_standard_macros(struct preprocessor_ctx* ctx, const struct platform* target)
{
    const struct diagnostic w =
        ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index];

    options_set_clear_all_warnings(&ctx->options);

    static char mon[][4] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };




    struct tokenizer_ctx tctx = { 0 };
    add_builtin_define(ctx, "#define __CAKE__  1\n");
    add_builtin_define(ctx, "#define __FILE__ \"\" \n");
    add_builtin_define(ctx, "#define __LINE__  0 \n");
    add_builtin_define(ctx, "#define __COUNTER__  0 \n");
    add_builtin_define(ctx, "#define __STDC_VERSION__  202311L \n");
    add_builtin_define(ctx, "#define __STDC_EMBED_NOT_FOUND__ 0 \n");
    add_builtin_define(ctx, "#define __STDC_EMBED_FOUND__ 1 \n");
    add_builtin_define(ctx, "#define __STDC_EMBED_EMPTY__ 2 \n");
    {
        char bitint_maxwidth[100] = { 0 };
        snprintf(bitint_maxwidth, sizeof bitint_maxwidth, "#define __BITINT_MAXWIDTH__  %d \n", target_bitint_maxwidth(target));
        add_builtin_define(ctx, bitint_maxwidth);
    }

    const time_t now = time(NULL);
    struct tm* const tm = localtime(&now);
    if (tm)
    {
        char datastr[100] = { 0 };
        snprintf(datastr, sizeof datastr, "#define __DATE__ \"%s %2d %d\"\n", mon[tm->tm_mon], tm->tm_mday, tm->tm_year + 1900);
        add_builtin_define(ctx, datastr);

        char timestr[100] = { 0 };
        snprintf(timestr, sizeof timestr, "#define __TIME__ \"%02d:%02d:%02d\"\n", tm->tm_hour, tm->tm_min, tm->tm_sec);
        add_builtin_define(ctx, timestr);
    }
    else
    {
        assert(0);
    }

    if (ctx->options.use_cake_headers)
    {
        add_builtin_define(ctx, "#define CAKE_HEADERS\n");
    }

    /* the target's type sizes and signedness (struct platform), for cake's headers */
    const struct platform* p_platform = target;
    char platformstr[1024] = { 0 };
    snprintf(platformstr, sizeof platformstr,
             "#define __CAKE_SIZEOF_SHORT__ %d\n"
             "#define __CAKE_SIZEOF_INT__ %d\n"
             "#define __CAKE_SIZEOF_LONG__ %d\n"
             "#define __CAKE_SIZEOF_LONG_LONG__ %d\n"
             "#define __CAKE_SIZEOF_INT128__ %d\n"
             "#define __CAKE_SIZEOF_POINTER__ %d\n"
             "#define __CAKE_SIZEOF_LONG_DOUBLE__ %d\n"
             "#define __CAKE_SIZEOF_WCHAR_T__ %d\n"
             "#define __CAKE_SIZEOF_FLOAT__ %d\n"
             "#define __CAKE_SIZEOF_DOUBLE__ %d\n"
             "#define __CAKE_SIZEOF_SIZE_T__ %d\n"
             "#define __CAKE_SIZEOF_PTRDIFF_T__ %d\n",
             p_platform->short_n_bits / 8,
             p_platform->int_n_bits / 8,
             p_platform->long_n_bits / 8,
             p_platform->long_long_n_bits / 8,
             p_platform->int128_n_bits / 8,
             p_platform->pointer_n_bits / 8,
             p_platform->long_double_n_bits / 8,
             target_get_num_of_bits(target, p_platform->wchar_t_type) / 8,
             p_platform->float_n_bits / 8,
             p_platform->double_n_bits / 8,
             target_get_num_of_bits(target, p_platform->size_t_type) / 8,
             target_get_num_of_bits(target, p_platform->ptrdiff_type) / 8);
    add_builtin_define(ctx, platformstr);

    /* the target's typedefs (struct platform) */
    snprintf(platformstr, sizeof platformstr,
             "#define __CAKE_SIZE_TYPE__ %s\n"
             "#define __CAKE_PTRDIFF_TYPE__ %s\n"
             "#define __CAKE_WCHAR_TYPE__ %s\n"
             "#define __CAKE_INT8_TYPE__ %s\n"
             "#define __CAKE_INT16_TYPE__ %s\n"
             "#define __CAKE_INT32_TYPE__ %s\n"
             "#define __CAKE_INT64_TYPE__ %s\n"
             "#define __CAKE_UINT8_TYPE__ %s\n"
             "#define __CAKE_UINT16_TYPE__ %s\n"
             "#define __CAKE_UINT32_TYPE__ %s\n"
             "#define __CAKE_UINT64_TYPE__ %s\n",
             object_type_spelling(p_platform->size_t_type, true),
             object_type_spelling(p_platform->ptrdiff_type, false),
             object_type_spelling(p_platform->wchar_t_type, p_platform->wchar_t_type == TYPE_UNSIGNED_SHORT || p_platform->wchar_t_type == TYPE_UNSIGNED_INT),
             object_type_spelling(p_platform->int8_type, false),
             object_type_spelling(p_platform->int16_type, false),
             object_type_spelling(p_platform->int32_type, false),
             object_type_spelling(p_platform->int64_type, false),
             object_type_spelling(p_platform->int8_type, true),
             object_type_spelling(p_platform->int16_type, true),
             object_type_spelling(p_platform->int32_type, true),
             object_type_spelling(p_platform->int64_type, true));
    add_builtin_define(ctx, platformstr);

    if (p_platform->char_t_type == TYPE_UNSIGNED_CHAR)
        add_builtin_define(ctx, "#define __CAKE_CHAR_UNSIGNED__ 1\n");

    if (p_platform->wchar_t_type == TYPE_UNSIGNED_SHORT || p_platform->wchar_t_type == TYPE_UNSIGNED_INT)
        add_builtin_define(ctx, "#define __CAKE_WCHAR_UNSIGNED__ 1\n");

    /* compiler, os and arch of the target, each on its own macro */
    char targetstr[200] = { 0 };
    if (p_platform->compiler)
    {
        snprintf(targetstr, sizeof targetstr, "#define __CAKE_TARGET_COMPILER_%s 1\n", p_platform->compiler);
        add_builtin_define(ctx, targetstr);
    }
    if (p_platform->os)
    {
        snprintf(targetstr, sizeof targetstr, "#define __CAKE_TARGET_OS_%s 1\n", p_platform->os);
        add_builtin_define(ctx, targetstr);
    }
    if (p_platform->arch)
    {
        snprintf(targetstr, sizeof targetstr, "#define __CAKE_TARGET_ARCH_%s 1\n", p_platform->arch);
        add_builtin_define(ctx, targetstr);
    }

    /* 32-bit ARM covers armv6 and armv7; built on an ARM host, follow the host compiler */
#if defined(__arm__) && defined(__ARM_ARCH)
    snprintf(targetstr, sizeof targetstr, "#define __CAKE_ARM32_ARCH %d\n", __ARM_ARCH);
#else
    snprintf(targetstr, sizeof targetstr, "#define __CAKE_ARM32_ARCH 7\n");
#endif
    add_builtin_define(ctx, targetstr);

    /*
     Some macros are dynamic like __LINE__ they are replaced  at
     macro_copy_replacement_list but they need to be registered here.
   */

    const char* pre_defined_macros_text = target->predefined_macros ? target->predefined_macros : "";

    struct token_list l = tokenizer(&tctx, pre_defined_macros_text, "add_standard_macros", 0, TK_FLAG_NONE);
    struct token_list l10 = preprocessor(ctx, &l, 0);

    /* do not warn about unused standard macros */
    preprocessor_mark_predefined_macros(ctx);
    token_list_destroy(&l);
    token_list_destroy(&l10);

    /*restore*/
    ctx->options.diagnostic_stack.stack[ctx->options.diagnostic_stack.top_index] = w;
}

const char* _Notnull get_token_name(enum token_type tk)
{
    switch (tk)
    {
    case TK_NONE: return "TK_NONE";
    case TK_NEWLINE: return "TK_NEWLINE";
    case TK_WHITE_SPACE: return "TK_WHITE_SPACE";
    case TK_EXCLAMATION_MARK: return "TK_EXCLAMATION_MARK";
    case TK_QUOTATION_MARK: return "TK_QUOTATION_MARK";
    case TK_NUMBER_SIGN: return "TK_NUMBER_SIGN";
    case TK_DOLLAR_SIGN: return "TK_DOLLAR_SIGN";
    case TK_PERCENT_SIGN: return "TK_PERCENT_SIGN";
    case TK_AMPERSAND: return "TK_AMPERSAND";
    case TK_APOSTROPHE: return "TK_APOSTROPHE";
    case TK_LEFT_PARENTHESIS: return "TK_LEFT_PARENTHESIS";
    case TK_RIGHT_PARENTHESIS: return "TK_RIGHT_PARENTHESIS";
    case TK_ASTERISK: return "TK_ASTERISK";
    case TK_PLUS_SIGN: return "TK_PLUS_SIGN";
    case TK_COMMA: return "TK_COMMA";
    case TK_HYPHEN_MINUS: return "TK_HYPHEN_MINUS";
    case TK_FULL_STOP: return "TK_FULL_STOP";
    case TK_SOLIDUS: return "TK_SOLIDUS";
    case TK_COLON: return "TK_COLON";
    case TK_SEMICOLON: return "TK_SEMICOLON";
    case TK_LESS_THAN_SIGN: return "TK_LESS_THAN_SIGN";
    case TK_EQUALS_SIGN: return "TK_EQUALS_SIGN";
    case TK_GREATER_THAN_SIGN: return "TK_GREATER_THAN_SIGN";
    case TK_LESS_EQUAL: return "TK_LESS_EQUAL";
    case TK_GREATER_EQUAL: return "TK_GREATER_EQUAL";
    case TK_EQUAL_EQUAL: return "TK_EQUAL_EQUAL";
    case TK_NOT_EQUAL: return "TK_NOT_EQUAL";
    case TK_QUESTION_MARK: return "TK_QUESTION_MARK";
    case TK_COMMERCIAL_AT: return "TK_COMMERCIAL_AT";
    case TK_LEFT_SQUARE_BRACKET: return "TK_LEFT_SQUARE_BRACKET";
    case TK_REVERSE_SOLIDUS: return "TK_REVERSE_SOLIDUS";
    case TK_RIGHT_SQUARE_BRACKET: return "TK_RIGHT_SQUARE_BRACKET";
    case TK_CIRCUMFLEX_ACCENT: return "TK_CIRCUMFLEX_ACCENT";
    case TK_FLOW_LINE: return "TK_FLOW_LINE";
    case TK_GRAVE_ACCENT: return "TK_GRAVE_ACCENT";
    case TK_LEFT_CURLY_BRACKET: return "TK_LEFT_CURLY_BRACKET";
    case TK_VERTICAL_LINE: return "TK_VERTICAL_LINE";
    case TK_RIGHT_CURLY_BRACKET: return "TK_RIGHT_CURLY_BRACKET";
    case TK_TILDE: return "TK_TILDE";
    case TK_PREPROCESSOR_LINE: return "TK_PREPROCESSOR_LINE";
    case TK_PRAGMA: return "TK_PRAGMA";
    case TK_STRING_LITERAL: return "TK_STRING_LITERAL";
    case TK_CHAR_CONSTANT: return "TK_CHAR_CONSTANT";
    case TK_LINE_COMMENT: return "TK_LINE_COMMENT";
    case TK_COMMENT: return "TK_COMMENT";
    case TK_PPNUMBER: return "TK_PPNUMBER";

    case TK_KEYWORD_GCC__ATTRIBUTE:return "TK_KEYWORD_GCC__ATTRIBUTE";
    case TK_KEYWORD_GCC__BUILTIN_VA_LIST:return "TK_KEYWORD_GCC__BUILTIN_VA_LIST";
    case TK_KEYWORD_MSVC__PTR32:return "TK_KEYWORD_MSVC__PTR32";
    case TK_KEYWORD_MSVC__PTR64:return "TK_KEYWORD_MSVC__PTR64";

    case ANY_OTHER_PP_TOKEN: return "ANY_OTHER_PP_TOKEN"; //@ por ex

        /*PPNUMBER sao convertidos para constantes antes do parse*/
    case TK_COMPILER_DECIMAL_CONSTANT: return "TK_COMPILER_DECIMAL_CONSTANT";
    case TK_COMPILER_OCTAL_CONSTANT: return "TK_COMPILER_OCTAL_CONSTANT";
    case TK_COMPILER_HEXADECIMAL_CONSTANT: return "TK_COMPILER_HEXADECIMAL_CONSTANT";
    case TK_COMPILER_BINARY_CONSTANT: return "TK_COMPILER_BINARY_CONSTANT";
    case TK_COMPILER_DECIMAL_FLOATING_CONSTANT: return "TK_COMPILER_DECIMAL_FLOATING_CONSTANT";
    case TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT: return "TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT";

    case TK_PLACEMARKER: return "TK_PLACEMARKER";

    case TK_BLANKS: return "TK_BLANKS";
    case TK_PLUSPLUS: return "TK_PLUSPLUS";
    case TK_MINUSMINUS: return "TK_MINUSMINUS";
    case TK_ARROW: return "TK_ARROW";
    case TK_SHIFTLEFT: return "TK_SHIFTLEFT";
    case TK_SHIFTRIGHT: return "TK_SHIFTRIGHT";
    case TK_LOGICAL_OPERATOR_OR: return "TK_LOGICAL_OPERATOR_OR";
    case TK_LOGICAL_OPERATOR_AND: return "TK_LOGICAL_OPERATOR_AND";

    case TK_MACRO_CONCATENATE_OPERATOR: return "TK_MACRO_CONCATENATE_OPERATOR";

    case TK_IDENTIFIER: return "TK_IDENTIFIER";
    case TK_IDENTIFIER_RECURSIVE_MACRO: return "TK_IDENTIFIER_RECURSIVE_MACRO"; /*usado para evitar recursao expansao macro*/

    case TK_BEGIN_OF_FILE: return "TK_BEGIN_OF_FILE";

        //C23 keywords
    case TK_KEYWORD_AUTO: return "TK_KEYWORD_AUTO";
    case TK_KEYWORD_BREAK: return "TK_KEYWORD_BREAK";
    case TK_KEYWORD_CASE: return "TK_KEYWORD_CASE";
    case TK_KEYWORD_CONSTEXPR: return "TK_KEYWORD_CONSTEXPR";
    case TK_KEYWORD_CHAR: return "TK_KEYWORD_CHAR";
    case TK_KEYWORD_CONST: return "TK_KEYWORD_CONST";
    case TK_KEYWORD_CONTINUE: return "TK_KEYWORD_CONTINUE";
    case TK_KEYWORD_CAKE_CATCH: return "TK_KEYWORD_CAKE_CATCH"; /*extension*/
    case TK_KEYWORD_DEFAULT: return "TK_KEYWORD_DEFAULT";
    case TK_KEYWORD_DO: return "TK_KEYWORD_DO";
    case TK_KEYWORD_DEFER: return "TK_KEYWORD_DEFER"; /*extension*/
    case TK_KEYWORD_DOUBLE: return "TK_KEYWORD_DOUBLE";
    case TK_KEYWORD_ELSE: return "TK_KEYWORD_ELSE";
    case TK_KEYWORD_ENUM: return "TK_KEYWORD_ENUM";
    case TK_KEYWORD_EXTERN: return "TK_KEYWORD_EXTERN";
    case TK_KEYWORD_FLOAT: return "TK_KEYWORD_FLOAT";
    case TK_KEYWORD_FOR: return "TK_KEYWORD_FOR";
    case TK_KEYWORD_GOTO: return "TK_KEYWORD_GOTO";
    case TK_KEYWORD_IF: return "TK_KEYWORD_IF";
    case TK_KEYWORD_INLINE: return "TK_KEYWORD_INLINE";
    case TK_KEYWORD_INT: return "TK_KEYWORD_INT";
    case TK_KEYWORD_LONG: return "TK_KEYWORD_LONG";
    case TK_KEYWORD_MSVC__INT8: return "TK_KEYWORD_MSVC__INT8";
    case TK_KEYWORD_MSVC__INT16: return "TK_KEYWORD_MSVC__INT16";
    case TK_KEYWORD_MSVC__INT32: return "TK_KEYWORD_MSVC__INT32";
    case TK_KEYWORD_MSVC__INT64: return "TK_KEYWORD_MSVC__INT64";
    case TK_KEYWORD_GCC__INT128: return "TK_KEYWORD_GCC__INT128";

    case TK_KEYWORD_REGISTER: return "TK_KEYWORD_REGISTER";
    case TK_KEYWORD_RESTRICT: return "TK_KEYWORD_RESTRICT";
    case TK_KEYWORD_RETURN: return "TK_KEYWORD_RETURN";
    case TK_KEYWORD_SHORT: return "TK_KEYWORD_SHORT";
    case TK_KEYWORD_SIGNED: return "TK_KEYWORD_SIGNED";
    case TK_KEYWORD_SIZEOF: return "TK_KEYWORD_SIZEOF";

    case TK_KEYWORD_STATIC: return "TK_KEYWORD_STATIC";
    case TK_KEYWORD_STRUCT: return "TK_KEYWORD_STRUCT";
    case TK_KEYWORD_SWITCH: return "TK_KEYWORD_SWITCH";
    case TK_KEYWORD_TYPEDEF: return "TK_KEYWORD_TYPEDEF";
    case TK_KEYWORD_CAKE_TRY: return "TK_KEYWORD_CAKE_TRY"; /*extension*/
    case TK_KEYWORD_CAKE_THROW: return "TK_KEYWORD_CAKE_THROW"; /*extension*/
    case TK_KEYWORD_UNION: return "TK_KEYWORD_UNION";
    case TK_KEYWORD_UNSIGNED: return "TK_KEYWORD_UNSIGNED";
    case TK_KEYWORD_VOID: return "TK_KEYWORD_VOID";
    case TK_KEYWORD_VOLATILE: return "TK_KEYWORD_VOLATILE";
    case TK_KEYWORD_WHILE: return "TK_KEYWORD_WHILE";

    case TK_KEYWORD__ALIGNAS: return "TK_KEYWORD__ALIGNAS";
    case TK_KEYWORD__ALIGNOF: return "TK_KEYWORD__ALIGNOF";
    case TK_KEYWORD__ATOMIC: return "TK_KEYWORD__ATOMIC";

        //#ifdef _WIN32
    case TK_KEYWORD_MSVC__FASTCALL: return "TK_KEYWORD_MSVC__FASTCALL";
    case TK_KEYWORD_MSVC__STDCALL:return "TK_KEYWORD_MSVC__STDCALL";
    case TK_KEYWORD_MSVC__CDECL:return "TK_KEYWORD_MSVC__CDECL";
    case TK_KEYWORD_MSVC__DECLSPEC:return "TK_KEYWORD_MSVC__DECLSPEC";
        //#endif
    case TK_KEYWORD__ASM: return "TK_KEYWORD__ASM";
        //end microsoft
    case TK_KEYWORD__BOOL: return "TK_KEYWORD__BOOL";
    case TK_KEYWORD__COMPLEX: return "TK_KEYWORD__COMPLEX";
    case TK_KEYWORD__DECIMAL128: return "TK_KEYWORD__DECIMAL128";
    case TK_KEYWORD__DECIMAL32: return "TK_KEYWORD__DECIMAL32";
    case TK_KEYWORD__DECIMAL64: return "TK_KEYWORD__DECIMAL64";
    case TK_KEYWORD__GENERIC: return "TK_KEYWORD__GENERIC";
    case TK_KEYWORD__IMAGINARY: return "TK_KEYWORD__IMAGINARY";
    case TK_KEYWORD__NORETURN: return "TK_KEYWORD__NORETURN";
    case TK_KEYWORD__STATIC_ASSERT: return "TK_KEYWORD__STATIC_ASSERT";
    case TK_KEYWORD__COMPILE_ASSERT: return "TK_KEYWORD__COMPILE_ASSERT";
    case TK_KEYWORD_RUNTIME_ASSERT: return "TK_KEYWORD_RUNTIME_ASSERT";

    case TK_KEYWORD__THREAD_LOCAL: return "TK_KEYWORD__THREAD_LOCAL";

    case TK_KEYWORD_TYPEOF: return "TK_KEYWORD_TYPEOF"; /*C23*/

    case TK_KEYWORD_TRUE: return "TK_KEYWORD_TRUE"; /*C23*/
    case TK_KEYWORD_FALSE: return "TK_KEYWORD_FALSE"; /*C23*/
    case TK_KEYWORD_NULLPTR: return "TK_KEYWORD_NULLPTR"; /*C23*/
    case TK_KEYWORD_TYPEOF_UNQUAL: return "TK_KEYWORD_TYPEOF_UNQUAL"; /*C23*/
    case TK_KEYWORD__BITINT: return "TK_KEYWORD__BITINT"; /*C23*/

        /*cake extension*/
    case TK_KEYWORD_CAKE_OWNER: return "TK_KEYWORD_CAKE_OWNER";
    case TK_KEYWORD_CAKE_OUT: return "TK_KEYWORD__OUT";
    case TK_KEYWORD_CAKE_DTOR: return "TK_KEYWORD__OBJ_OWNER";
    case TK_KEYWORD_CAKE_VIEW: return "TK_KEYWORD_CAKE_VIEW";
    case TK_KEYWORD_CAKE_OPT: return "TK_KEYWORD_CAKE_OPT";
    case TK_KEYWORD_CAKE_NONNULL: return "TK_KEYWORD_CAKE_NONNULL";
    case TK_KEYWORD_CAKE_UNINITIALIZED: return "TK_KEYWORD_CAKE_UNINITIALIZED";
    case TK_KEYWORD_CAKE_CLEAR: return "TK_KEYWORD_CAKE_CLEAR";

        /*extension compile time functions*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG: return "TK_KEYWORD_CAKE_STATIC_DEBUG"; /*extension*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG_EX: return "TK_KEYWORD_CAKE_STATIC_DEBUG_EX"; /*extension*/
    case TK_KEYWORD_STATIC_STATE: return "TK_KEYWORD_STATIC_STATE"; /*extension*/


        /*https://en.cppreference.com/w/cpp/header/type_traits*/

    case TK_KEYWORD_IS_POINTER: return "TK_KEYWORD_IS_POINTER";
    case TK_KEYWORD_IS_LVALUE: return "TK_KEYWORD_IS_LVALUE";
    case TK_KEYWORD_IS_CONST: return "TK_KEYWORD_IS_CONST";
    case TK_KEYWORD_IS_OWNER: return "TK_KEYWORD_IS_OWNER";
    case TK_KEYWORD_IS_ARRAY: return "TK_KEYWORD_IS_ARRAY";
    case TK_KEYWORD_IS_FUNCTION: return "TK_KEYWORD_IS_FUNCTION";
    case TK_KEYWORD_IS_SCALAR: return "TK_KEYWORD_IS_SCALAR";
    case TK_KEYWORD_IS_ARITHMETIC: return "TK_KEYWORD_IS_ARITHMETIC";
    case TK_KEYWORD_IS_FLOATING_POINT: return "TK_KEYWORD_IS_FLOATING_POINT";
    case TK_KEYWORD_IS_INTEGRAL: return "TK_KEYWORD_IS_INTEGRAL";
    case TK_PRAGMA_END: return "TK_PRAGMA_END";
    case TK_KEYWORD__COUNTOF: return "TK_KEYWORD__COUNTOF";
    case TK_PLUS_ASSIGN: return "TK_PLUS_ASSIGN";
    case TK_MINUS_ASSIGN: return "TK_MINUS_ASSIGN";
    case TK_MULTI_ASSIGN: return "TK_MULTI_ASSIGN";
    case TK_DIV_ASSIGN: return "TK_DIV_ASSIGN";
    case TK_MOD_ASSIGN: return "TK_MOD_ASSIGN";
    case TK_SHIFT_LEFT_ASSIGN: return "TK_SHIFT_LEFT_ASSIGN";
    case TK_SHIFT_RIGHT_ASSIGN: return "TK_SHIFT_RIGHT_ASSIGN";
    case TK_AND_ASSIGN: return "TK_AND_ASSIGN";
    case TK_OR_ASSIGN: return "TK_OR_ASSIGN";
    case TK_NOT_ASSIGN: return "TK_NOT_ASSIGN";

    case TK_KEYWORD_GCC__BUILTIN_VA_END: return "TK_KEYWORD_GCC__BUILTIN_VA_END";
    case TK_KEYWORD_GCC__BUILTIN_VA_ARG: return "TK_KEYWORD_GCC__BUILTIN_VA_ARG";
    case TK_KEYWORD_GCC__BUILTIN_C23_VA_START: return "TK_KEYWORD_GCC__BUILTIN_C23_VA_START";
    case TK_KEYWORD_GCC__BUILTIN_VA_COPY: return "TK_KEYWORD_GCC__BUILTIN_VA_COPY";
    case TK_KEYWORD_GCC__BUILTIN_OFFSETOF: return "TK_KEYWORD_GCC__BUILTIN_OFFSETOF";

    case TK_KEYWORD_MSVC__UNALIGNED: return "TK_KEYWORD_MSVC__UNALIGNED";
    case TK_KEYWORD_MSVC__TRY: return "TK_KEYWORD_MSVC__TRY";
    case TK_KEYWORD_MSVC__EXCEPT: return "TK_KEYWORD_MSVC__EXCEPT";
    case TK_KEYWORD_MSVC__FINALLY: return "TK_KEYWORD_MSVC__FINALLY";
    case TK_KEYWORD_MSVC__LEAVE: return "TK_KEYWORD_MSVC__LEAVE";
    }
    return "TK_X_MISSING_NAME";
};

/* the text the user wrote, or a readable name for tokens without visible text */
const char* _Notnull get_diagnostic_token_text(const struct token* _Opt p_token)
{
    if (p_token == NULL)
        return "end of file";
    if (p_token->type == TK_NEWLINE || p_token->lexeme[0] == '\0')
        return get_diagnostic_friendly_token_name(p_token->type);
    return p_token->lexeme;
}

const char* _Notnull get_diagnostic_friendly_token_name(enum token_type tk)
{
    switch (tk)
    {
    case TK_NONE: return "?";
    case TK_NEWLINE: return "new line";
    case TK_WHITE_SPACE: return "white space";
    case TK_EXCLAMATION_MARK: return "!";
    case TK_QUOTATION_MARK: return "\"";
    case TK_NUMBER_SIGN: return "#";
    case TK_DOLLAR_SIGN: return "$";
    case TK_PERCENT_SIGN: return "%";
    case TK_AMPERSAND: return "&";
    case TK_APOSTROPHE: return "\'";
    case TK_LEFT_PARENTHESIS: return "(";
    case TK_RIGHT_PARENTHESIS: return ")";
    case TK_ASTERISK: return "*";
    case TK_PLUS_SIGN: return "+";
    case TK_COMMA: return ",";
    case TK_HYPHEN_MINUS: return "-";
    case TK_FULL_STOP: return ",";
    case TK_SOLIDUS: return "/";
    case TK_COLON: return ":";
    case TK_SEMICOLON: return ";";
    case TK_LESS_THAN_SIGN: return "<";
    case TK_EQUALS_SIGN: return "=";
    case TK_GREATER_THAN_SIGN: return ">";
    case TK_LESS_EQUAL: return "<=";
    case TK_GREATER_EQUAL: return ">=";
    case TK_EQUAL_EQUAL: return "==";
    case TK_NOT_EQUAL: return "!=";
    case TK_QUESTION_MARK: return "?";
    case TK_COMMERCIAL_AT: return "@";
    case TK_LEFT_SQUARE_BRACKET: return "[";
    case TK_REVERSE_SOLIDUS: return "//";
    case TK_RIGHT_SQUARE_BRACKET: return "]";
    case TK_CIRCUMFLEX_ACCENT: return "^";
    case TK_FLOW_LINE: return "_";
    case TK_GRAVE_ACCENT: return "`";
    case TK_LEFT_CURLY_BRACKET: return "{";
    case TK_VERTICAL_LINE: return "|";
    case TK_RIGHT_CURLY_BRACKET: return "}";
    case TK_TILDE: return "~";
    case TK_PREPROCESSOR_LINE: return "# preprocessor line";
    case TK_PRAGMA: return "pragma";
    case TK_STRING_LITERAL: return "\"literal-string\"";
    case TK_CHAR_CONSTANT: return "'char-constant'";
    case TK_LINE_COMMENT: return "//comment";
    case TK_COMMENT: return "/*comment*/";
    case TK_PPNUMBER: return "pp-number";

    case TK_KEYWORD_GCC__ATTRIBUTE:return "__attribute__";
    case TK_KEYWORD_GCC__BUILTIN_VA_LIST:return "__builtin_va_list";
    case TK_KEYWORD_MSVC__PTR32:return "__ptr32";
    case TK_KEYWORD_MSVC__PTR64:return "__ptr64";

    case ANY_OTHER_PP_TOKEN: return "any_other_pp_token"; //@ por ex

        /*PPNUMBER sao convertidos para constantes antes do parse*/
    case TK_COMPILER_DECIMAL_CONSTANT: return "decimal_constant";
    case TK_COMPILER_OCTAL_CONSTANT: return "octal_constant";
    case TK_COMPILER_HEXADECIMAL_CONSTANT: return "hexadecimal_constant";
    case TK_COMPILER_BINARY_CONSTANT: return "binary_constant";
    case TK_COMPILER_DECIMAL_FLOATING_CONSTANT: return "decimal_floating_constant";
    case TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT: return "hexadecimal_floating_constant";

    case TK_PLACEMARKER: return "place-marker";

    case TK_BLANKS: return "blanks";
    case TK_PLUSPLUS: return "++";
    case TK_MINUSMINUS: return "--";
    case TK_ARROW: return "->";
    case TK_SHIFTLEFT: return "<<";
    case TK_SHIFTRIGHT: return ">>";
    case TK_LOGICAL_OPERATOR_OR: return "||";
    case TK_LOGICAL_OPERATOR_AND: return "&&";

    case TK_MACRO_CONCATENATE_OPERATOR: return "TK_MACRO_CONCATENATE_OPERATOR";

    case TK_IDENTIFIER: return "identifier";
    case TK_IDENTIFIER_RECURSIVE_MACRO: return "recursive-macro"; /*usado para evitar recursao expansao macro*/

    case TK_BEGIN_OF_FILE: return "begin-of-file";

        //C23 keywords
    case TK_KEYWORD_AUTO: return "auto";
    case TK_KEYWORD_BREAK: return "break";
    case TK_KEYWORD_CASE: return "case";
    case TK_KEYWORD_CONSTEXPR: return "constexpr";
    case TK_KEYWORD_CHAR: return "char";
    case TK_KEYWORD_CONST: return "const";
    case TK_KEYWORD_CONTINUE: return "continue";
    case TK_KEYWORD_CAKE_CATCH: return "catch"; /*extension*/
    case TK_KEYWORD_DEFAULT: return "default";
    case TK_KEYWORD_DO: return "do";
    case TK_KEYWORD_DEFER: return "defer"; /*extension*/
    case TK_KEYWORD_DOUBLE: return "double";
    case TK_KEYWORD_ELSE: return "else";
    case TK_KEYWORD_ENUM: return "enum";
    case TK_KEYWORD_EXTERN: return "extern";
    case TK_KEYWORD_FLOAT: return "float";
    case TK_KEYWORD_FOR: return "for";
    case TK_KEYWORD_GOTO: return "goto";
    case TK_KEYWORD_IF: return "if";
    case TK_KEYWORD_INLINE: return "inline";
    case TK_KEYWORD_INT: return "int";
    case TK_KEYWORD_LONG: return "long";
    case TK_KEYWORD_MSVC__INT8: return "__int8";
    case TK_KEYWORD_MSVC__INT16: return "__int16";
    case TK_KEYWORD_MSVC__INT32: return "__int32";
    case TK_KEYWORD_MSVC__INT64: return "__int64";
    case TK_KEYWORD_GCC__INT128: return "__int128";

    case TK_KEYWORD_REGISTER: return "register";
    case TK_KEYWORD_RESTRICT: return "restrict";
    case TK_KEYWORD_RETURN: return "return";
    case TK_KEYWORD_SHORT: return "short";
    case TK_KEYWORD_SIGNED: return "signed";
    case TK_KEYWORD_SIZEOF: return "sizeof";

    case TK_KEYWORD_STATIC: return "static";
    case TK_KEYWORD_STRUCT: return "struct";
    case TK_KEYWORD_SWITCH: return "switch";
    case TK_KEYWORD_TYPEDEF: return "typedef";
    case TK_KEYWORD_CAKE_TRY: return "try"; /*extension*/
    case TK_KEYWORD_CAKE_THROW: return "throw"; /*extension*/
    case TK_KEYWORD_UNION: return "union";
    case TK_KEYWORD_UNSIGNED: return "unsigned";
    case TK_KEYWORD_VOID: return "void";
    case TK_KEYWORD_VOLATILE: return "volatile";
    case TK_KEYWORD_WHILE: return "while";

    case TK_KEYWORD__ALIGNAS: return "alignas";
    case TK_KEYWORD__ALIGNOF: return "alingof";
    case TK_KEYWORD__ATOMIC: return "atomic";

        //#ifdef _WIN32
    case TK_KEYWORD_MSVC__FASTCALL: return "fastcall";
    case TK_KEYWORD_MSVC__STDCALL:return "stdcall";
    case TK_KEYWORD_MSVC__CDECL:return "__cdecl";
    case TK_KEYWORD_MSVC__DECLSPEC:return "__declspec";
        //#endif
    case TK_KEYWORD__ASM: return "__ASM";
        //end microsoft
    case TK_KEYWORD__BOOL: return "bool";
    case TK_KEYWORD__COMPLEX: return "__COMPLEX";
    case TK_KEYWORD__DECIMAL128: return "_DECIMAL128";
    case TK_KEYWORD__DECIMAL32: return "_DECIMAL32";
    case TK_KEYWORD__DECIMAL64: return "_DECIMAL64";
    case TK_KEYWORD__GENERIC: return "_Generic";
    case TK_KEYWORD__IMAGINARY: return "_IMAGINARY";
    case TK_KEYWORD__NORETURN: return "_Noreturn";
    case TK_KEYWORD__STATIC_ASSERT: return "static_assert";
    case TK_KEYWORD__COMPILE_ASSERT: return "compile_assert";
    case TK_KEYWORD__THREAD_LOCAL: return "_THREAD_LOCAL";

    case TK_KEYWORD_TYPEOF: return "typeof"; /*C23*/

    case TK_KEYWORD_TRUE: return "true"; /*C23*/
    case TK_KEYWORD_FALSE: return "false"; /*C23*/
    case TK_KEYWORD_NULLPTR: return "nullptr"; /*C23*/
    case TK_KEYWORD_TYPEOF_UNQUAL: return "typeof_unqual"; /*C23*/
    case TK_KEYWORD__BITINT: return "_BitInt"; /*C23*/

        /*cake extension*/
    case TK_KEYWORD_CAKE_OWNER: return "_Owner";
    case TK_KEYWORD_CAKE_OUT: return "Out";
    case TK_KEYWORD_CAKE_DTOR: return "_OBJ_OWNER";
    case TK_KEYWORD_CAKE_VIEW: return "_view";
    case TK_KEYWORD_CAKE_OPT: return "_Opt";
    case TK_KEYWORD_CAKE_NONNULL: return "_Notnull";

        /*extension compile time functions*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG: return "static_debugex"; /*extension*/
    case TK_KEYWORD_CAKE_STATIC_DEBUG_EX: return "static_debug_ex"; /*extension*/
    case TK_KEYWORD_STATIC_STATE: return "assert_state"; /*extension*/


        /*https://en.cppreference.com/w/cpp/header/type_traits*/

    case TK_KEYWORD_IS_POINTER: return "IS_POINTER";
    case TK_KEYWORD_IS_LVALUE: return "IS_LVALUE";
    case TK_KEYWORD_IS_CONST: return "IS_CONST";
    case TK_KEYWORD_IS_OWNER: return "IS_OWNER";
    case TK_KEYWORD_IS_ARRAY: return "_is_array";
    case TK_KEYWORD_IS_FUNCTION: return "_is_function";
    case TK_KEYWORD_IS_SCALAR: return "_is_scalar";
    case TK_KEYWORD_IS_ARITHMETIC: return "_is_arithmetic";
    case TK_KEYWORD_IS_FLOATING_POINT: return "is_floating_point";
    case TK_KEYWORD_IS_INTEGRAL: return "_is_integral";
    case TK_PRAGMA_END: return "pragma-end";
    case TK_KEYWORD__COUNTOF: return "_Countof";
    case TK_PLUS_ASSIGN: return "+=";
    case TK_MINUS_ASSIGN: return "-=";
    case TK_MULTI_ASSIGN: return "*=";
    case TK_DIV_ASSIGN: return "/=";
    case TK_MOD_ASSIGN: return "%=";
    case TK_SHIFT_LEFT_ASSIGN: return "<<=";
    case TK_SHIFT_RIGHT_ASSIGN: return ">>=";
    case TK_AND_ASSIGN: return "&=";
    case TK_OR_ASSIGN: return "|=";
    case TK_NOT_ASSIGN: return "^=";

    case TK_KEYWORD_GCC__BUILTIN_VA_END: return "__builtin_va_end";
    case TK_KEYWORD_GCC__BUILTIN_VA_ARG: return "__builtin_va_arg";
    case TK_KEYWORD_GCC__BUILTIN_C23_VA_START: return "__builtin_c23_va_start";
    case TK_KEYWORD_GCC__BUILTIN_VA_COPY: return "__builtin_va_copy";
    case TK_KEYWORD_GCC__BUILTIN_OFFSETOF: return "__builtin_offsetof";

    default:
        break;

    }
    return get_token_name(tk);

}

int stringify(const char* input, int n, char output[])
{
    int count = 0;
    if (count < n)
        output[count++] = '"';

    const char* p = input;
    while (*p)
    {
        if (*p == '\"' ||
            *p == '\\')
        {
            if (count < n)
                output[count++] = '\\';

            if (count < n)
                output[count++] = *p;
            p++;
        }
        else
        {
            if (count < n)
                output[count++] = *p;
            p++;
        }
    }

    if (count < n)
        output[count++] = '"';
    if (count < n)
        output[count++] = 0;

    if (count >= n)
        return -count;

    return count;
}

/*useful to debug visit.c*/
void print_literal(const char* _Opt s)
{
    if (s == NULL)
    {
        printf("\"");
        printf("\"");
        return;
    }
    printf("\"");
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
    printf("\"");
}

void print_code_as_we_see(const struct token_list* list, bool remove_comments)
{
    if (list->head == NULL || list->tail == NULL)
    {
        return;
    }

    const struct token* current = list->head;
    while (current && current != list->tail->next)
    {
        if (current->level == 0 &&
            !(current->flags & TK_FLAG_MACRO_EXPANDED) &&
            !(current->flags & TK_C_BACKEND_FLAG_HIDE) &&
            current->type != TK_BEGIN_OF_FILE)
        {
            if ((current->flags & TK_FLAG_HAS_SPACE_BEFORE) &&
                (current->prev != NULL && current->prev->type != TK_BLANKS))
            {
                //if an expanded macro is shown it does not have spaces so we insert
                printf(" ");
            }

            if (remove_comments)
            {
                if (current->type == TK_LINE_COMMENT)
                    printf("\n");
                else if (current->type == TK_COMMENT)
                    printf(" ");
                else
                    printf("%s", current->lexeme);
            }
            else
            {
                printf("%s", current->lexeme);
            }
        }
        current = current->next;
    }
}
const char* _Owner get_code_as_we_see(const struct token_list* list, bool remove_comments)
{
    if (list->head == NULL || list->tail == NULL)
        return NULL;

    struct osstream ss = { 0 };
    const struct token* current = list->head;
    while (current && current != list->tail->next)
    {
        if (current->level == 0 &&
            !(current->flags & TK_FLAG_MACRO_EXPANDED) &&
            !(current->flags & TK_C_BACKEND_FLAG_HIDE) &&
            current->type != TK_BEGIN_OF_FILE)
        {
            if ((current->flags & TK_FLAG_HAS_SPACE_BEFORE) &&
                (current->prev != NULL && current->prev->type != TK_BLANKS))
            {
                //if an expanded macro is shown it has no spaces so we insert
                ss_fprintf(&ss, " ");
            }

            if (remove_comments)
            {
                if (current->type == TK_LINE_COMMENT)
                    ss_fprintf(&ss, "\n");
                else if (current->type == TK_COMMENT)
                    ss_fprintf(&ss, " ");
                else
                    ss_fprintf(&ss, "%s", current->lexeme);
            }
            else
            {
                ss_fprintf(&ss, "%s", current->lexeme);
            }
        }
        current = current->next;
    }

    const char* _Owner cstr = ss.c_str;
    ss.c_str = NULL; /*MOVED*/

    ss_close(&ss);

    return cstr;
}

const char* _Owner get_code_as_compiler_see(const struct token_list* list)
{
    if (list->head == NULL || list->tail == NULL)
    {
        return NULL;
    }

    struct osstream ss = { 0 };

    const struct token* current = list->head;
    while (current && current != list->tail->next)
    {
        if (!(current->flags & TK_C_BACKEND_FLAG_HIDE) &&
            current->type != TK_BEGIN_OF_FILE &&
            (current->flags & TK_FLAG_FINAL))
        {
            if (current->flags & TK_FLAG_HAS_SPACE_BEFORE)
                ss_fprintf(&ss, " ");

            if (current->flags & TK_FLAG_HAS_NEWLINE_BEFORE)
                ss_fprintf(&ss, "\n");

            if (current->type == TK_LINE_COMMENT)
                ss_fprintf(&ss, "\n");
            else if (current->type == TK_COMMENT)
                ss_fprintf(&ss, " ");
            else
                ss_fprintf(&ss, "%s", current->lexeme);
        }
        current = current->next;
    }

    return ss.c_str;
}

const char* _Owner print_preprocessed_to_string2(const struct token* _Opt p_token)
{
    /*
  * At level > 0 (i.e. inside the includes)
  * This function prints the tokens as the compiler sees them
  * and inserts a space or line break to represent
  * the separation between tokens.

  * At level 0 (main file) it prints spaces, comments
  * etc. and inserts spaces in the macro expansion.
*/

    if (p_token == NULL)
        return strdup("(null)");

    struct osstream ss = { 0 };
    const struct token* current = p_token;
    while (current)
    {

        //We ignored the line continuation and it can appear anywhere in the lexemes. 
        //instead of removing it, you could just skip it when printing
        remove_line_continuation(current->lexeme);

        if (current->flags & TK_FLAG_FINAL)
        {
            if (current->level > 0)
            {
                //at the include levels we may be ignoring all
                //the spaces. in this case it is necessary to include them so as not to add the tokens
                if ((current->flags & TK_FLAG_HAS_NEWLINE_BEFORE))
                    ss_fprintf(&ss, "\n");
                else if ((current->flags & TK_FLAG_HAS_SPACE_BEFORE))
                    ss_fprintf(&ss, " ");
            }
            else
            {
                /*
             at level 0 we print the spaces.. however in the case of macros
             it is necessary to put a space because it does not exist.
            */
                if (current->flags & TK_FLAG_MACRO_EXPANDED)
                {
                    if ((current->flags & TK_FLAG_HAS_SPACE_BEFORE))
                        ss_fprintf(&ss, " ");
                }
            }

            if (current->type == TK_PRAGMA)
            {
                /*
               This is not exactly how the compiler interprets see pragma;
               it is representation where _Pragma and #pragma are printed in the same way.
               Compiler sees TK_PRAGMA ..tokens.. TK_PRAGMA_END
            */
                if (strcmp(current->lexeme, "_Pragma") == 0)
                {
                    ss_fprintf(&ss, "\n"); /*added for visualization*/
                }

                ss_fprintf(&ss, "#pragma ");

                current = current->next;

                while (current && current->type != TK_PRAGMA_END)
                {
                    ss_fprintf(&ss, "%s", current->lexeme);
                    current = current->next;
                }

                ss_fprintf(&ss, "\n"); /*added for visualization*/
                if (current)
                    current = current->next;
                continue;
            }

            if (current->lexeme[0] != '\0')
            {
                ss_fprintf(&ss, "%s", current->lexeme);
            }

            current = current->next;
        }
        else
        {
            if (current->level == 0)
            {
                if (current->type == TK_BLANKS ||
                    current->type == TK_NEWLINE)
                {
                    ss_fprintf(&ss, "%s", current->lexeme);
                }
            }

            current = current->next;
        }
    }

    return ss.c_str;
}

const char* _Owner print_preprocessed_to_string(const struct token* p_token)
{
    /*
* Esta funcao imprime os tokens como o compilador ve
* e insere um espaco ou quebra de linha para poder representar
* a separacao entre os tokens.
*/

    struct osstream ss = { 0 };
    const struct token* current = p_token;

    /*
* Ignora tudo o que é espaço no início
*/
    while (!(current->flags & TK_FLAG_FINAL) ||
        current->type == TK_BLANKS ||
        current->type == TK_COMMENT ||
        current->type == TK_LINE_COMMENT ||
        current->type == TK_NEWLINE ||
        current->type == TK_PREPROCESSOR_LINE)
    {
        current = current->next;
        if (current == NULL)
            return ss.c_str; /*MOVED*/
    }

    bool first = true;
    while (current)
    {
        assert(current->token_origin != NULL);
        if (current->flags & TK_FLAG_FINAL)
        {
            if (!first && current->flags & TK_FLAG_HAS_NEWLINE_BEFORE)
                ss_fprintf(&ss, "\n");
            else if (!first && current->flags & TK_FLAG_HAS_SPACE_BEFORE)
                ss_fprintf(&ss, " ");
            if (current->lexeme[0] != '\0')
                ss_fprintf(&ss, "%s", current->lexeme);
            first = false;
            current = current->next;
        }
        else
        {
            current = current->next;
        }
    }

    return ss.c_str; /*MOVED*/
}

void print_preprocessed(const struct token* p_token)
{
    const char* _Owner s = print_preprocessed_to_string(p_token);
    if (s)
    {
        printf("%s", s);
        free(s);
    }
}

static bool is_screaming_case(const char* text)
{

    bool screaming_case = false;

    while (*text)
    {
        if ((*text >= 'A' && *text <= 'Z') ||
            (*text >= '0' && *text <= '9') ||
            (*text == '_'))
        {
            /* ok */
            screaming_case = true;
        }
        else
            return false;
        text++;
    }

    return screaming_case;
}

void print_all_macros(const struct preprocessor_ctx* prectx)
{
    for (int i = 0; i < prectx->macros.capacity; i++)
    {
        const struct map_entry* entry = prectx->macros.table[i]; //lint 33
        if (entry == NULL) continue;
        assert(entry->data.p_macro != NULL);

        const struct macro* macro = entry->data.p_macro;
        printf("#define %s", macro->name);
        if (macro->is_function)
        {
            printf("(");

            const struct macro_parameter* parameter = macro->parameters;
            while (parameter)
            {
                printf("%s", parameter->name);
                if (parameter->next)
                    printf(",");
                parameter = parameter->next;
            }
            printf(")");
        }
        printf(" ");

        const struct token* token = macro->replacement_list.head;
        while (token)
        {
            printf("%s", token->lexeme);

            if (token == macro->replacement_list.tail)
                break;

            token = token->next;
        }
        printf("\n");
    }
}
void naming_convention_macro(struct preprocessor_ctx* ctx, const struct token* token)
{
    if (!is_diagnostic_enabled(&ctx->options, W_STYLE) || token->level != 0)
    {
        return;
    }

    if (!is_screaming_case(token->lexeme))
    {
        preprocessor_diagnostic(W_LOCATION, ctx, token, "use SCREAMING_CASE for macros");
    }

}

static bool copy_file_bytes(const char* src, const char* dst)
{
    FILE* _Owner  in = fopen(src, "rb");
    if (!in) return false;

    FILE* _Owner out = fopen(dst, "wb");
    if (!out)
    {
        fclose(in); return false;
    }

    char buf[8192];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0)
    {
        if (fwrite(buf, 1, n, out) != n)
        {
            ok = false; break;
        }
    }
    fclose(in);
    fclose(out);
    return ok;
}

/* Find the last occurrence of c1 or c2 in s. */
static char* strrchr_ex(const char* s, int c1)
{
    const char* last = NULL;
    const char* p = s;
    while (*p)
    {
        if (*p == c1)
        {
            last = p;
        }
        p++;
    }
    return (char*)last;
}

int preprocessor_copy_included_headers(const struct preprocessor_ctx* ctx,
                                       const char* dest_dir)
{
    if (dest_dir == NULL || dest_dir[0] == '\0' ||
        ctx->copy_headers.table == NULL)
        return 0;

    int count = 0;

    for (int i = 0; i < ctx->copy_headers.capacity; i++)
    {
        const struct map_entry* p = ctx->copy_headers.table[i];

        while (p)
        {
            const char* full = p->key;

            /* Extract filename */
            const char* name1 = strrchr_ex(full, '/'); //TODO problem in strrchr
            const char* name2 = strrchr_ex(full, '\\');

            const char* name = name1;
            if (name2 && (!name || name2 > name))
                name = name2;

            name = name ? name + 1 : full;

            char dest_path[FS_MAX_PATH];
            snprintf(dest_path, sizeof(dest_path), "%s/%s", dest_dir, name);

            /* Fail if destination already exists */
            FILE* _Owner fp = fopen(dest_path, "rb");
            if (fp)
            {
                fclose(fp);
                fprintf(stderr,
                        "error: destination file already exists: %s\n",
                        dest_path);
                return -1;
            }

            if (!copy_file_bytes(full, dest_path))
            {
                fprintf(stderr,
                        "error: failed to copy %s -> %s\n",
                        full, dest_path);
                return -1;
            }

            count++;
            p = p->next;
        }
    }

    return count;
}

#ifdef TEST

#include "unit_test.h"

void print_asserts(struct token* p_token)
{
    struct token* current = p_token;
    printf("struct { const char* lexeme; enum token_type token; int is_active; int is_final; } result[] = { \n");
    while (current)
    {
        printf("{ %-20s, %d, ", get_token_name(current->type), (current->flags & TK_FLAG_FINAL));
        print_literal(current->lexeme);
        printf("},\n");
        current = current->next;
    }
    printf("}\n");
}

void show_all(struct token* p_token)
{
    struct token* current = p_token;
    while (current)
    {
        if (current->flags & TK_FLAG_FINAL)
        {
            if (current->level == 0)
                printf(WHITE);
            else
                printf(BROWN);
        }
        else
        {
            if (current->level == 0)
                printf(LIGHTGRAY);
            else
                printf(BLACK);
        }
        printf("%s", current->lexeme);
        printf(COLOR_RESET);
        current = current->next;
    }
}

void print_preprocessed_to_file(const struct token* p_token, const char* filename)
{
    FILE* _Owner f = fopen(filename, "r");
    if (f)
    {
        const char* _Owner s = print_preprocessed_to_string(p_token);
        if (s)
        {
            fprintf(f, "%s", s);
            free(s);
        }
        fclose(f);
    }
}

void show_visible(struct token* p_token)
{
    printf(WHITE "visible used   / " LIGHTGRAY "visible ignored\n" COLOR_RESET);
    struct token* current = p_token;
    while (current)
    {
        if (current->level == 0)
        {
            if (current->flags & TK_FLAG_FINAL)
                printf(WHITE);
            else
                printf(LIGHTGRAY);
        }
        else
        {
            if (current->level == 0)
                printf(BLACK);
            else
                printf(BLACK);
        }
        printf("%s", current->lexeme);
        printf(COLOR_RESET);
        current = current->next;
    }
}

void show_visible_and_invisible(struct token* p_token)
{
    printf(LIGHTGREEN "visible used   / " LIGHTGRAY "visible ignored\n" COLOR_RESET);
    printf(LIGHTBLUE "invisible used / " BROWN "invisible ignored\n" COLOR_RESET);
    struct token* current = p_token;
    while (current)
    {
        if (current->level == 0)
        {
            if (current->flags & TK_FLAG_FINAL)
                printf(LIGHTGREEN);
            else
                printf(LIGHTGRAY);
        }
        else
        {
            if (current->flags & TK_FLAG_FINAL)
                printf(LIGHTBLUE);
            else
                printf(BROWN);
        }
        printf("%s", current->lexeme);
        printf(COLOR_RESET);
        current = current->next;
    }
}

int test_preprossessor_input_output(const char* input, const char* output)
{
    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);

    struct preprocessor_ctx ctx = { 0 };
    platform_default(&ctx.options.platform);

    struct token_list r = preprocessor(&ctx, &list, 0);
    const char* _Owner s = r.head ? print_preprocessed_to_string(r.head) : NULL;
    int result = 0;
    if (s == NULL || strcmp(s, output) != 0)
    {
        printf("~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");
        printf("expected\n%s", output);
        printf("HAS\n%s", s ? s : "");
        printf("\n~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~\n");
        print_tokens(false, r.head);
        printf("TEST 0 FAILED\n");
        result = 1;
    }
    free(s);
    token_list_destroy(&r);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&ctx);
    return result;
}

char* normalize_line_end(char* input)
{
    if (input == NULL)
        return NULL;
    char* pwrite = input;
    const char* p = input;
    while (*p)
    {
        if (p[0] == '\r' && p[1] == '\n')
        {
            *pwrite = '\n';
            p++;
            p++;
            pwrite++;
        }
        else
        {
            *pwrite = *p;
            p++;
            pwrite++;
        }
    }
    *pwrite = 0;
    return input;
}

bool test_preprocessor_in_out_match(const char* input, const char* output)
{
    bool res = true;

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);

    struct preprocessor_ctx ctx = { 0 };
    platform_default(&ctx.options.platform);
    ctx.options.color_disabled = true;

    struct token_list r = preprocessor(&ctx, &list, 0);
    const char* _Owner result = r.head ? print_preprocessed_to_string(r.head) : NULL;

    if (strcmp(result ? result : "", output) != 0)
    {
        res = false;
    }

    free(result);
    token_list_destroy(&r);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&ctx);

    return res;
}

void test_lexeme_cmp()
{
    assert(lexeme_cmp("a", "\\\na") == 0);
    assert(lexeme_cmp("a", "a\\\n") == 0);
    assert(lexeme_cmp("\\\na", "a") == 0);
    assert(lexeme_cmp("a\\\n", "a") == 0);
    assert(lexeme_cmp("a\\\nb", "ab") == 0);
    assert(lexeme_cmp("define", "define") == 0);
    assert(lexeme_cmp("de\\\nfine", "define") == 0);
}

void token_list_pop_front_test()
{

    struct token_list list = { 0 };
    token_list_pop_front(&list);
    token_list_destroy(&list);
    struct tokenizer_ctx tctx = { 0 };
    list = tokenizer(&tctx, "a", NULL, 0, TK_FLAG_NONE);
    token_list_pop_front(&list);
    token_list_destroy(&list);

    list = tokenizer(&tctx, "a,", NULL, 0, TK_FLAG_NONE);
    token_list_pop_front(&list);
    token_list_destroy(&list);

    list = tokenizer(&tctx, "a,b", NULL, 0, TK_FLAG_NONE);
    token_list_pop_front(&list);
    token_list_destroy(&list);
}

void token_list_pop_back_test()
{

    struct token_list list = { 0 };
    token_list_pop_back(&list);

    /*pop back quando so tem 1*/
    token_list_clear(&list);
    struct tokenizer_ctx tctx = { 0 };
    list = tokenizer(&tctx, "a", NULL, 0, TK_FLAG_NONE);
    token_list_pop_back(&list);
    assert(list.head == NULL && list.tail == NULL);

    /*
* pop bacl com 2
*/

    token_list_clear(&list);
    list = tokenizer(&tctx, "a,", NULL, 0, TK_FLAG_NONE);
    token_list_pop_back(&list);

    assert(strcmp(list.head->lexeme, "a") == 0);

    assert(list.head != NULL &&
        list.head->prev == NULL &&
        list.head->next == NULL &&
        list.tail->prev == NULL &&
        list.tail->next == NULL &&
        list.tail == list.head);

    /*
* pop back com 3
*/

    token_list_clear(&list);
    list = tokenizer(&tctx, "a,b", NULL, 0, TK_FLAG_NONE);
    token_list_pop_back(&list);
    assert(strcmp(list.head->lexeme, "a") == 0);
    assert(strcmp(list.head->next->lexeme, ",") == 0);
    assert(strcmp(list.tail->lexeme, ",") == 0);
    assert(strcmp(list.tail->prev->lexeme, "a") == 0);
    assert(list.head->prev == NULL);
    assert(list.tail->next == NULL);
    token_list_destroy(&list);
}

int token_list_append_list_test()
{

    struct tokenizer_ctx tctx = { 0 };
    struct token_list source = { 0 };
    struct token_list dest = tokenizer(&tctx, "a", NULL, 0, TK_FLAG_NONE);
    token_list_append_list(&dest, &source);
    assert(strcmp(dest.head->lexeme, "a") == 0);

    token_list_clear(&source);
    token_list_clear(&dest);

    dest = tokenizer(&tctx, "a", NULL, 0, TK_FLAG_NONE);
    token_list_append_list(&dest, &source);

    assert(strcmp(dest.head->lexeme, "a") == 0);

    token_list_clear(&source);
    token_list_clear(&dest);
    source = tokenizer(&tctx, "a,", NULL, 0, TK_FLAG_NONE);
    dest = tokenizer(&tctx, "1", NULL, 0, TK_FLAG_NONE);
    token_list_append_list(&dest, &source);
    assert(strcmp(dest.head->lexeme, "1") == 0);
    assert(strcmp(dest.tail->lexeme, ",") == 0);
    assert(dest.tail->next == NULL);
    assert(dest.head->next->next == dest.tail);
    assert(dest.tail->prev->prev == dest.head);

    token_list_destroy(&source);
    token_list_destroy(&dest);
    return 0;
}

void test_collect()
{
    const char* input =
        "#define F(A, B) A ## B\n"
        "F(a \n, b)";

    const char* output =
        "ab"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_0()
{
    const char* input =
        "#define F(...)  f(0 __VA_OPT__(,) __VA_ARGS__)\n"
        "F(a, b, c)";
    const char* output =
        "f(0, a, b, c)";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_1()
{
    const char* input =
        "#define F(...)  f(0 __VA_OPT__(,) __VA_ARGS__)\n"
        "F()";
    const char* output =
        "f(0)";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_2()
{
    const char* input =
        "#define empty(...) (__VA_OPT__(!)1)\n"
        "empty()";
    const char* output =
        "(1)";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_3()
{
    const char* input =
        "#define empty(...) (__VA_OPT__(!)1)\n"
        "empty(1)";
    const char* output =
        "(!1)";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_4()
{
    const char* input =
        "#define LPAREN() (\n"
        "#define G(Q) 42\n"
        "#define F(R, X, ...) __VA_OPT__(G R X) )\n"
        "int x = F(LPAREN(), 0, <:-);\n"
        ;
    const char* output =
        "int x = 42;";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_5()
{
    const char* input =
        "#define F(...) f(0 __VA_OPT__(,) __VA_ARGS__)\n"
        "#define EMPTY\n"
        "F(EMPTY)"
        ;
    const char* output =
        "f(0)";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_6()
{
    const char* input =
        "#define G(X, ...) f(0, X __VA_OPT__(,) __VA_ARGS__)\n"
        "G(a)"
        ;

    const char* output =
        "f(0, a)";

    assert(test_preprocessor_in_out_match(input, output));
}
void test_va_opt_7()
{
    const char* input =
        "#define H4(X, ...) __VA_OPT__(a X ## X) ## b\n"
        "H4(, 1)"
        ;

    const char* output =
        "a b";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_concat_both_empty()
{
    /* https://github.com/thradams/cake/issues/534 - GCC and Clang expand to nothing */
    const char* input =
        "#define CAT(X, Y, ...) __VA_OPT__(X)##__VA_OPT__(X)\n"
        "CAT(1, 2)";
    const char* output =
        "";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_concat_one_side_empty()
{
    const char* input =
        "#define CAT(X, ...) X ## __VA_OPT__(X)\n"
        "CAT(1)";
    const char* output =
        "1";
    assert(test_preprocessor_in_out_match(input, output));
}

void concatenation_problem()
{
    const char* input =
        "#define H4(X, ...) a X ## X ## b\n"
        "H4()"
        ;

    const char* output =
        "a b";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_G2()
{
    const char* input =
        "#define G(X, ...) f(0, X __VA_OPT__(,) __VA_ARGS__)\n"
        "G(a, )"
        ;

    const char* output =
        "f(0, a)";

    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt()
{
    const char* input =
        "#define F(...)  f(0 __VA_OPT__(,) __VA_ARGS__)\n"
        "#define EMPTY\n"
        "F(EMPTY)";
    const char* output =
        "f(0)";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_empty_va_args()
{
    const char* input = "#define M(a, ...) a, __VA_ARGS__\n"
        "M(1)\n";
    const char* output =
        "1,";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_args_single()
{
    const char* input =
        "#define F(...) __VA_ARGS__\n"
        "F(1, 2)";
    const char* output =
        "1, 2";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_args_extra_args()
{
    const char* input =
        "#define F(a, ...) a __VA_ARGS__\n"
        "F(0, 1, 2)";
    const char* output =
        "0 1, 2";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_empty_va_args_empty()
{
    const char* input =
        "#define F(...) a __VA_ARGS__\n"
        "F()";
    const char* output =
        "a";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_defined()
{
    const char* input =
        "#if defined X || defined (X)\n"
        "A\n"
        "#else\n"
        "B\n"
        "#endif\n";
    const char* output =
        "B";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_char_constant_if()
{
    const char* input =
        "#if 'a' == 0\n"
        "WRONG_ZERO\n"
        "#elif 'a' == 97\n"
        "CORRECT\n"
        "#else\n"
        "WRONG_OTHER\n"
        "#endif\n";
    const char* output =
        "CORRECT";
    assert(test_preprocessor_in_out_match(input, output));
}

void testline()
{
    const char* input =
        "#define M \\\n"
        "        a\\\n"
        "        b\n"
        "M";
    const char* output =
        "a b";
    assert(test_preprocessor_in_out_match(input, output));
}

void ifelse()
{
    const char* input =
        "#if 1\n"
        "A\n"
        "#else\n"
        "B\n"
        "#endif\n";
    const char* output =
        "A";
    assert(test_preprocessor_in_out_match(input, output));
}

void T1()
{
    const char* input =
        "#define f(a) f(x * (a))\n"
        "f(2 * (0, 1))";
    const char* output =
        "f(x * (2 * (0, 1)))";
    //se f tivesse 2 parametros
    //error: too few arguments provided to function-like macro invocation
    //se f nao tivesse nenhum ou menus
    //too many arguments provided to function-like macro invocation
    assert(test_preprocessor_in_out_match(input, output));
}

int EXAMPLE5()
{
    /*
//EXAMPLE 5 To illustrate the rules for placemarker preprocessing tokens, the sequence

//const char* input =
//"#define t(x,y,z) x ## y ## z\n"
//"int j[] = {t(+1,2,3), t(,4,5), t(6,,7), t(8,9,),t(10,,), t(,11,), t(,,12), t(,,) };";

//const char* output =
  //  "int j[] = {+123, 45, 67, 89,10, 11, 12, };";

const char* input =
    "#define t(x,y,z) x ## y ## z\n"
    "t(+1,2,3)";

const char* output =
    "int j[] = {+123, 45, 67, 89,10, 11, 12, };";

//se f tivesse 2 parametros
//error: too few arguments provided to function-like macro invocation

//se f nao tivesse nenhum ou menus
//too many arguments provided to function-like macro invocation
//test_preprocessor_in_out(input, output);
*/
    return 0;
}

void recursivetest1()
{
    /* this is likely the case that requires the hidden set */
    const char* input =
        "#define x 2\n"
        "#define f(a) f(x * (a))\n"
        "#define z z[0]\n"
        "f(f(z))";
    //resultado gcc da
    //const char* output =
    //  "f(2 * (f(2 * (z[0]))))";
    const char* output =
        "f(2 * (f(2 * (z[0]))))";
    assert(test_preprocessor_in_out_match(input, output));
}

void rectest()
{
    const char* input =
        "#define x 2\n"
        "#define f(a) f(x * (a))\n"
        "#define g f\n"
        "#define z z[0]\n"
        "f(y + 1) + f(f(z)) % t(t(g)(0) + t)(1);";
    //GCC
    //const char* output =
    //  "f(2 * (y + 1)) + f(2 * (f(2 * (z[0])))) % t(t(f)(0) + t)(1);";
    const char* output =
        "f(2 * (y + 1)) + f(2 * (f(2 * (z[0])))) % t(t(f)(0) + t)(1);";
    assert(test_preprocessor_in_out_match(input, output));
}

void emptycall()
{
    const char* input =
        "#define F(x) x\n"
        "F()"
        ;
    const char* output =
        ""
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void semiempty()
{
    const char* input =
        "#define F(x,y) x ## y\n"
        "F(1,)"
        ;
    const char* output =
        "1"
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void calling_one_arg_with_empty_arg()
{
    const char* input =
        "#define F(a) # a\n"
        "F()"
        ;
    const char* output =
        "\"\""
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void test_argument_with_parentesis()
{
    const char* input =
        "#define F(a, b) a ## b\n"
        "F((1, 2, 3),4)"
        ;
    const char* output =
        "(1, 2, 3)4"
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void two_empty_arguments()
{
    const char* input =
        "#define F(a, b) a ## b\n"
        "F(,)\n"
        ;
    const char* output =
        ""
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void simple_object_macro()
{
    const char* input = "#define B b\n"
        "#define M a B\n"
        "M\n"
        "c\n";
    const char* output =
        "a b\n"
        "c";
    assert(test_preprocessor_in_out_match(input, output));
}

void test2()
{
    const char* input =
        "#define F(a, b) 1 a ## b 4\n"
        "F(  2  ,  3 )"
        ;
    const char* output =
        "1 23 4"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test3()
{
#if 0
    const char* input =
        "#define F(a, b) 1 a ## 3 4\n"
        "F(  2   )"
        ;
    const char* output =
        "1 23 4"
        ;
#endif
    //este erro falta parametro b
    //too few arguments provided to function - like macro invocation
    //test_preprocessor_in_out(input, output);
}

void tetris()
{
    const char* input =
        "#define D(a) a\n"
        "#define C(a) a\n"
        "#define F(a) a\n"
        "#define M F\n"
        "M(F)(C)(D)e"
        ;

    /* M(F) is F(F), and the F it yields is painted blue, so (C) cannot invoke it (6.10.3.4) */
    const char* output =
        "F(C)(D)e"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void recursive_macro_expansion()
{
    const char* input =
        "#define A 3 4 B\n"
        "#define B 1 2 A\n"
        "B";
    const char* output =
        "1 2 3 4 B"
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void empty_and_no_args()
{
    const char* input =
        "#define F() 1\n"
        "F()";
    const char* output =
        "1"
        ;
    assert(test_preprocessor_in_out_match(input, output));
}

void empty_and_args()
{
    const char* input =
        "#define F(a) 1 a\n"
        "F()";
    const char* output =
        "1"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test4()
{
    const char* input =
        "#define F(a) 1 2 ## a 4\n"
        "F(  3   )"
        ;
    const char* output =
        "1 23 4"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_string()
{
    /*
  #define M(a, b) a # b
  M(A, "B")

  ->

  A "\"B\""
*/
    const char* input =
        "   #define M(a, b) a # b\n"
        "   M(A, \"B\")";

    const char* output =
        "A \"\\\"B\\\"\"";

    assert(test_preprocessor_in_out_match(input, output));
}

void test6()
{
    /*

#define Y
#define X defined (Y)

#if X
#warning !
#endif
*/
}

void testerror()
{
    /*
const char* input =
    "#define F(a) #b\n"
    "F(1)\n"
    ;
const char* output =
    ""
    ;
//tem que dar error
test_preprocessor_in_out(input, output);
*/
}

int test_preprocessor_expression(const char* expr, long long expected)
{

    struct preprocessor_ctx ctx = { 0 };
    platform_default(&ctx.options.platform);

    struct token_list r = { 0 };
    struct tokenizer_ctx tctx = { 0 };
    struct token_list input = tokenizer(&tctx, expr, "", 0, TK_FLAG_NONE);

    long long result = preprocessor_constant_expression(&ctx, &r, &input);
    token_list_destroy(&input);
    token_list_destroy(&r);
    preprocessor_ctx_destroy(&ctx);
    return result == expected ? 0 : 1;
}

int test_expression()
{

    //TODO preprocessador eh sempre long long.. signed passadno maior
    //deve dar erro

    if (test_preprocessor_expression("true", true) != 0)
        return __LINE__;

    if (test_preprocessor_expression("false", false) != 0)
        return __LINE__;

    if (test_preprocessor_expression("'A'", 'A') != 0)
        return __LINE__;

    if (test_preprocessor_expression("'ab'", 'ab') != 0)
        return __LINE__;

    if (test_preprocessor_expression("1+2", 1 + 2) != 0)
        return __LINE__;

    //if (test_preprocessor_expression("1 + 2 * 3 / 2 ^ 2 & 4 | 3 % 6 >> 2 << 5 - 4 + !7",
    //  1 + 2 * 3 / 2 ^ 2 & 4 | 3 % 6 >> 2 << 5 - 4 + !7) != 0)
    //return __LINE__;

    if (test_preprocessor_expression("1ull + 2l * 3ll",
        1ull + 2l * 3ll) != 0)
        return __LINE__;

    return 0;
}

void test_concatenation_o()
{
    const char* input =
        "# define F(t1, t2, t3) *i_##t1##_j k\n"
        "F(A, B, C)\n";

    const char* output =
        "*i_A_j k"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_concatenation()
{
    const char* input =
        "#define F(t1, t2, t3) i##j##k\n"
        "F(A, B, C)\n";

    const char* output =
        "ijk"
        ;

    assert(test_preprocessor_in_out_match(input, output));

}

void bad_test()
{
    const char* input = "#define BAD(x) ((x) & 0xff)\n"
        "0xfe-BAD(3);";
    const char* output =
        "0xfe-BAD(3);"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

/*
#define A0
#define B0
#define A1(x) x B##x(
#define B1(x) x A##x(
A1(1)1)1)1)1)0))
*/
void test_spaces()
{
    const char* input =
        "#define throw A B\n"
        "throw\n"
        ;
    const char* output =
        "A B"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_stringfy()
{
    const char* input =
        "#define M(T) #T\n"
        "M(unsigned   int)\n"
        ;
    const char* output =
        "\"unsigned int\""
        ;

    assert(test_preprocessor_in_out_match(input, output));

}

void test_stringfy_scape()
{
    /*
   #define STRINGIFY(x) #x
   STRINGIFY("\"ab\\c\"");

   ->

   "\"\\\"ab\\\\c\\\"\""
*/

    const char* input =
        "#define STRINGIFY(x) #x\n"
        "STRINGIFY(\"\\\"ab\\\\c\\\"\")\n"
        ;
    const char* output =
        "\"\\\"\\\\\\\"ab\\\\\\\\c\\\\\\\"\\\"\""
        ;

    assert(test_preprocessor_in_out_match(input, output));

}

void test_stringfy_scape3()
{
    /*
   #define STRINGIFY(x) #x
   STRINGIFY("\n")

   ->

   "\"\\n\""
*/

    const char* input
        =
        "       #define STRINGIFY(x) #x\n"
        "       STRINGIFY(\"\\n\")";

    const char* output =
        "\"\\\"\\\\n\\\"\"";

    assert(test_preprocessor_in_out_match(input, output));

}

int test_tokens()
{
    const char* input =
        "L\"s1\" u8\"s2\""
        ;

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "", 0, TK_FLAG_NONE);

    int result = tctx.n_errors;
    if (list.head == NULL || list.head->next == NULL ||
        list.head->next->type != TK_STRING_LITERAL)
    {
        result = __LINE__;
    }
    else if (list.head->next->next == NULL || list.head->next->next->next == NULL ||
             list.head->next->next->next->type != TK_STRING_LITERAL)
    {
        result = __LINE__;
    }

    token_list_destroy(&list);
    return result;
}

int test_predefined_macros()
{
    const char* input =
        "__LINE__ __FILE__"
        ;
    const char* output =
        "1 \"source\""
        ;

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);

    struct preprocessor_ctx prectx = { 0 };
    prectx.macros.capacity = 5000;
    struct platform host;
    platform_default(&host);
    add_standard_macros(&prectx, &host);
    struct token_list list2 = preprocessor(&prectx, &list, 0);

    const char* _Owner result = list2.head ? print_preprocessed_to_string(list2.head) : NULL;
    if (strcmp(result ? result : "", output) != 0)
    {

    }
    free(result);
    token_list_destroy(&list2);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&prectx);

    return 0;
}

int test_utf8()
{

    const char* input =
        "u8\"maçã\"";

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);
    int result = 0;
    if (list.head == NULL || list.head->next == NULL ||
        strcmp(list.head->next->lexeme, "u8\"maçã\"") != 0)
        result = __LINE__;
    token_list_destroy(&list);
    return result;
}

void test_counter()
{
    //https://www.open-std.org/jtc1/sc22/wg14/www/docs/n3457.htm#number-of-expansions

    const char* input =
        "#define X(Z) Z Z\n"
        "X(__COUNTER__)\n";

    const char* output =
        "0 0"
        ;

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);

    struct preprocessor_ctx ctx = { 0 };
    platform_default(&ctx.options.platform);
    ctx.options.color_disabled = true;
    add_macro(&ctx, "__COUNTER__");

    struct token_list r = preprocessor(&ctx, &list, 0);
    const char* _Owner result = r.head ? print_preprocessed_to_string(r.head) : NULL;

    assert(strcmp(result ? result : "", output) == 0);

    free(result);
    token_list_destroy(&r);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&ctx);
}

void bug_test()
{
    const char* input =
        "#define M(b) a #b \n"
        "M(1)\n";

    const char* output =
        "a \"1\""
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_nested_same_macro_argument_expansion()
{
    /*
      The expansion of each argument is cached (n3457 number-of-expansions).
      The cache must be per invocation: the inner macro(var, 512) must not
      leak its b = 512 into the outer invocation.
    */
    const char* input =
        "#define macro(a,b) function(a,b)\n"
        "macro(macro(var, 512), var)\n";

    const char* output =
        "function(function(var,512),var)"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_rescan_does_not_invoke_passed_over_macro()
{
    /* https://github.com/thradams/cake/issues/20 */
    const char* input =
        "#define CAT(a,b) a ## b\n"
        "#define ECHO(...) __VA_ARGS__\n"
        "#define IMPL1(prefix,value) do_thing_one( prefix, value)\n"
        "#define DO_THING(macro_switch, b) CAT(IMPL, macro_switch) ECHO(( \"Hello\", b))\n"
        "DO_THING(1, \"World\");\n";

    /* IMPL1 was rescanned before ECHO produced the '(' */
    const char* output =
        "IMPL1 ( \"Hello\", \"World\");"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_rescan_completes_last_token_with_source()
{
    /* the name is the last token of the list, the '(' from the source invokes it */
    const char* input =
        "#define f(a) a*2\n"
        "#define F f\n"
        "F(1)\n";

    const char* output =
        "1*2"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void test_c11_6_10_3_5_example_3()
{
    /* https://github.com/thradams/cake/issues/320 */
    const char* input =
        "#define x      3\n"
        "#define f(a)   f(x * (a))\n"
        "#undef x\n"
        "#define x      2\n"
        "#define g      f\n"
        "#define z      z[0]\n"
        "#define h      g(~\n"
        "#define m(a)   a(w)\n"
        "#define w      0,1\n"
        "#define t(a)   a\n"
        "#define p()    int\n"
        "#define q(x)   x\n"
        "#define r(x,y) x ## y\n"
        "#define str(x) # x\n"
        "f(y+1) + f(f(z)) % t(t(g)(0) + t)(1);\n"
        "g(x+(3,4)-w) | h 5) & m\n"
        "      (f)^m(m);\n"
        "p() i[q()] = { q(1), r(2,3), r(4,), r(,5), r(,) };\n"
        "char c[2][6] = { str(hello), str() };\n";

    const char* output =
        "f(2 * (y+1)) + f(2 * (f(2 * (z[0])))) % f(2 * (0)) + t(1);\n"
        "f(2 * (2+(3,4)-0,1)) | f(2 * (~ 5)) & f(2 * (0,1))^m(0,1);\n"
        "int i[] = { 1, 23, 4, 5, };\n"
        "char c[2][6] = { \"hello\", \"\" };"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

int test_line_continuation()
{

    const char* input =
        "#define A B \\\n"
        "C\n"
        "A";

    const char* output =
        "1 \"source\""
        ;

    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "", 0, TK_FLAG_NONE);

    struct preprocessor_ctx prectx = { 0 };
    prectx.macros.capacity = 5000;

    struct token_list list2 = preprocessor(&prectx, &list, 0);

    const char* _Owner result = list2.head ? print_preprocessed_to_string(list2.head) : NULL;
    if (strcmp(result ? result : "", output) != 0)
    {
    }

    free(result);
    token_list_destroy(&list2);
    token_list_destroy(&list);
    preprocessor_ctx_destroy(&prectx);
    return 0;
}

#define STRINGIFY_IMPL(x) #x
#define STRINGIFY(x) STRINGIFY_IMPL(x)

int stringify_test()
{
    char buffer[200] = { 0 };
    int n = stringify("\"ab\\c\"", sizeof buffer, buffer);
    assert(n == sizeof(STRINGIFY("\"ab\\c\"")));
    const char* r = STRINGIFY("\"ab\\c\"");

    assert(strcmp(buffer, r) == 0);
    return 0;

}

void recursive_macro_expr()
{

    const char* input =
        "#define A A\n"
        "#if A == 0\n"
        "1\n"
        "#endif";

    const char* output =
        "1"
        ;

    assert(test_preprocessor_in_out_match(input, output));
}

void quasi_recursive_macro()
{

    const char* input =
        "#define M(a) a\n"
        "M(M(2))\n";

    const char* output =
        "2"
        ;

    assert(test_preprocessor_in_out_match(input, output));

}

void newline_macro_func()
{
    const char* input =
        "#define F(A) A\n"
        "F\n"
        "(1)\n";

    const char* output =
        "1"
        ;

    assert(test_preprocessor_in_out_match(input, output));

}

static int preprocessor_error_count(const char* input)
{
    struct tokenizer_ctx tctx = { 0 };
    struct token_list list = tokenizer(&tctx, input, "source", 0, TK_FLAG_NONE);

    struct preprocessor_ctx ctx = { 0 };
    platform_default(&ctx.options.platform);
    ctx.options.color_disabled = true;

    struct token_list r = preprocessor(&ctx, &list, 0);
    token_list_clear(&r);
    token_list_clear(&list);

    const int n_errors = ctx.n_errors;
    preprocessor_ctx_destroy(&ctx);
    return n_errors;
}

void hash_hash_at_ends_of_replacement_list()
{
    /*
      6.10.5.4 A ## preprocessing token shall not occur at the beginning
      or at the end of a replacement list.
    */
    assert(preprocessor_error_count("#define F(A, B) A ##\n") == 1);
    assert(preprocessor_error_count("#define F(A, B) ## A\n") == 1);
    assert(preprocessor_error_count("#define X ##\n") == 1);

    /* ## in the middle is fine */
    assert(preprocessor_error_count("#define F(A, B) A ## B\n") == 0);
}


void test_va_opt_concat_right_empty()
{
    const char* input =
        "#define CAT(X, ...) X ## __VA_OPT__(X)\n"
        "CAT(1)";
    const char* output = "1";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_concat_left_empty()
{
    const char* input =
        "#define CAT(X, ...) __VA_OPT__(X) ## X\n"
        "CAT(1)";
    const char* output = "1";
    assert(test_preprocessor_in_out_match(input, output));
}

void test_va_opt_concat_both_present()
{
    /* with variable arguments nothing is discarded, so both sides paste: 1 ## 1 */
    const char* input =
        "#define CAT(X, Y, ...) __VA_OPT__(X)##__VA_OPT__(X)\n"
        "CAT(1, 2, 3)";
    const char* output = "11";
    assert(test_preprocessor_in_out_match(input, output));
}

#endif
