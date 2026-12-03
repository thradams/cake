/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake 
*/

#pragma once

#include <stdbool.h>
#include "cake_compat.h"
#include "options.h" /*enum diagnostic_ouput_format*/

enum token_type
{ 
    TK_NONE = 0,
    TK_NEWLINE = '\n',
    TK_WHITE_SPACE = ' ',
    TK_EXCLAMATION_MARK = '!',
    TK_QUOTATION_MARK = '"',
    TK_NUMBER_SIGN = '#',
    TK_DOLLAR_SIGN = '$',
    TK_PERCENT_SIGN = '%',
    TK_AMPERSAND = '&',
    TK_APOSTROPHE = '\'',
    TK_LEFT_PARENTHESIS = '(',
    TK_RIGHT_PARENTHESIS = ')',
    TK_ASTERISK = '*',
    TK_PLUS_SIGN = '+',
    TK_COMMA = ',',
    TK_HYPHEN_MINUS = '-',
    TK_FULL_STOP = '.',
    TK_SOLIDUS = '/',
    TK_COLON = ':',
    TK_SEMICOLON = ';',
    TK_LESS_THAN_SIGN = '<',
    TK_EQUALS_SIGN = '=',
    TK_GREATER_THAN_SIGN = '>',
    TK_QUESTION_MARK = '?',
    TK_COMMERCIAL_AT = '@',
    TK_LEFT_SQUARE_BRACKET = '[',
    TK_REVERSE_SOLIDUS = '//',
    TK_RIGHT_SQUARE_BRACKET = ']',
    TK_CIRCUMFLEX_ACCENT = '^',
    TK_FLOW_LINE = '_',
    TK_GRAVE_ACCENT = '`',
    TK_LEFT_CURLY_BRACKET = '{',
    TK_VERTICAL_LINE = '|',
    TK_RIGHT_CURLY_BRACKET = '}',
    TK_TILDE = '~',
    TK_PREPROCESSOR_LINE,
    TK_PRAGMA,
    TK_PRAGMA_END, /*marks the end of pragma internal usage*/
    TK_STRING_LITERAL,
    TK_CHAR_CONSTANT,    
    TK_LINE_COMMENT,
    TK_COMMENT,
    TK_PPNUMBER,

    ANY_OTHER_PP_TOKEN, //@ por ex

    /*PPNUMBER is converted to one of these at parser phase*/
    TK_COMPILER_DECIMAL_CONSTANT,
    TK_COMPILER_OCTAL_CONSTANT,
    TK_COMPILER_HEXADECIMAL_CONSTANT,
    TK_COMPILER_BINARY_CONSTANT,
    TK_COMPILER_DECIMAL_FLOATING_CONSTANT,
    TK_COMPILER_HEXADECIMAL_FLOATING_CONSTANT,


    TK_PLACEMARKER,

    TK_BLANKS,
    TK_PLUSPLUS = '++',
    TK_MINUSMINUS = '--',
    TK_ARROW = '->',
    TK_SHIFTLEFT = '<<',
    TK_SHIFTRIGHT = '>>',
    TK_LOGICAL_OPERATOR_OR = '||',
    TK_LOGICAL_OPERATOR_AND = '&&',
    
    TK_PLUS_ASSIGN = '+=',
    TK_MINUS_ASSIGN = '-=',
    TK_MULTI_ASSIGN = '*=',
    TK_DIV_ASSIGN = '/=',
    TK_MOD_ASSIGN = '%=',
    TK_SHIFT_LEFT_ASSIGN = '<<=',
    TK_SHIFT_RIGHT_ASSIGN = '>>=',
    TK_AND_ASSIGN = '&=',
    TK_OR_ASSIGN ='|=',
    TK_NOT_ASSIGN = '^=',

    TK_LESS_EQUAL = '<=',
    TK_GREATER_EQUAL = '>=',
    TK_EQUAL_EQUAL = '==',
    TK_NOT_EQUAL = '!=',

    TK_MACRO_CONCATENATE_OPERATOR = '##',

    TK_IDENTIFIER,
    TK_IDENTIFIER_RECURSIVE_MACRO, /*used to avoid macro recursion*/

    TK_BEGIN_OF_FILE,

    //C23 keywords
    TK_KEYWORD_AUTO,
    TK_KEYWORD_BREAK,
    TK_KEYWORD_CASE,
    TK_KEYWORD_CONSTEXPR,
    TK_KEYWORD_CHAR,
    TK_KEYWORD_CONST,
    TK_KEYWORD_CONTINUE,
    TK_KEYWORD_CAKE_CATCH, /*extension*/
    TK_KEYWORD_DEFAULT,
    TK_KEYWORD_DO,
    TK_KEYWORD_DEFER, /*extension*/
    TK_KEYWORD_DOUBLE,
    TK_KEYWORD_ELSE,
    TK_KEYWORD_ENUM,
    TK_KEYWORD_EXTERN,
    TK_KEYWORD_FLOAT,
    TK_KEYWORD_FOR,
    TK_KEYWORD_GOTO,
    TK_KEYWORD_IF,
    TK_KEYWORD_INLINE,
    TK_KEYWORD_INT,
    TK_KEYWORD_LONG,
    TK_KEYWORD_MSVC__INT8,
    TK_KEYWORD_MSVC__INT16,
    TK_KEYWORD_MSVC__INT32,
    TK_KEYWORD_MSVC__INT64,
    TK_KEYWORD_GCC__INT128, /* the 128-bit integer of gcc and clang */

    TK_KEYWORD_REGISTER,
    TK_KEYWORD_RESTRICT,
    TK_KEYWORD_RETURN,
    TK_KEYWORD_SHORT,
    TK_KEYWORD_SIGNED,
    
    TK_KEYWORD_SIZEOF,
    TK_KEYWORD__COUNTOF, //C2Y

    
    TK_KEYWORD_STATIC,
    TK_KEYWORD_STRUCT,
    TK_KEYWORD_SWITCH,
    TK_KEYWORD_TYPEDEF,
    TK_KEYWORD_CAKE_TRY, /*extension*/
    TK_KEYWORD_CAKE_THROW, /*extension*/
    TK_KEYWORD_UNION,
    TK_KEYWORD_UNSIGNED,
    TK_KEYWORD_VOID,
    TK_KEYWORD_VOLATILE,
    TK_KEYWORD_WHILE,
    
    TK_KEYWORD__ALIGNAS,
    TK_KEYWORD__ALIGNOF,
    TK_KEYWORD__ATOMIC,
    
    TK_KEYWORD_GCC__ATTRIBUTE,

    TK_KEYWORD_GCC__BUILTIN_VA_LIST,

    TK_KEYWORD_GCC__BUILTIN_VA_END,
    TK_KEYWORD_GCC__BUILTIN_VA_ARG,
    TK_KEYWORD_GCC__BUILTIN_C23_VA_START,    
    TK_KEYWORD_GCC__BUILTIN_VA_COPY,
    TK_KEYWORD_GCC__BUILTIN_OFFSETOF,


    //https://learn.microsoft.com/en-us/cpp/cpp/ptr32-ptr64?view=msvc-170&redirectedfrom=MSDN
    TK_KEYWORD_MSVC__PTR32,
    TK_KEYWORD_MSVC__PTR64,
    TK_KEYWORD_MSVC__UNALIGNED,
    TK_KEYWORD_MSVC__FASTCALL,
    TK_KEYWORD_MSVC__STDCALL,
    TK_KEYWORD_MSVC__CDECL,    
    TK_KEYWORD_MSVC__DECLSPEC,
    
    TK_KEYWORD_MSVC__TRY,
    TK_KEYWORD_MSVC__EXCEPT,
    TK_KEYWORD_MSVC__FINALLY,
    TK_KEYWORD_MSVC__LEAVE,

    TK_KEYWORD__ASM, 
    TK_KEYWORD__BOOL,
    TK_KEYWORD__COMPLEX,
    TK_KEYWORD__DECIMAL128,
    TK_KEYWORD__DECIMAL32,
    TK_KEYWORD__DECIMAL64,
    TK_KEYWORD__GENERIC,
    TK_KEYWORD__IMAGINARY,
    TK_KEYWORD__NORETURN,
    TK_KEYWORD__STATIC_ASSERT,
    TK_KEYWORD__COMPILE_ASSERT,
    TK_KEYWORD_RUNTIME_ASSERT,
     /*extension*/
    TK_KEYWORD__THREAD_LOCAL,

    TK_KEYWORD_TYPEOF, /*C23*/
    
    TK_KEYWORD_TRUE,  /*C23*/
    TK_KEYWORD_FALSE,  /*C23*/
    TK_KEYWORD_NULLPTR,  /*C23*/
    TK_KEYWORD_TYPEOF_UNQUAL, /*C23*/
    TK_KEYWORD__BITINT /*C23*/,

    

    /*cake extension*/
    TK_KEYWORD_CAKE_OWNER,
    TK_KEYWORD_CAKE_OUT,
    TK_KEYWORD_CAKE_DTOR,
    TK_KEYWORD_CAKE_UNINITIALIZED,
    TK_KEYWORD_CAKE_CLEAR,
    TK_KEYWORD_CAKE_VIEW,    
    TK_KEYWORD_CAKE_OPT,
    TK_KEYWORD_CAKE_NONNULL,
    

    /*extension compile time functions*/
    TK_KEYWORD_CAKE_STATIC_DEBUG, /*extension*/
    TK_KEYWORD_CAKE_STATIC_DEBUG_EX, /*extension*/
    TK_KEYWORD_STATIC_STATE, /*extension*/
    
    /*https://en.cppreference.com/w/cpp/header/type_traits*/
    
    TK_KEYWORD_IS_POINTER,
    TK_KEYWORD_IS_LVALUE,
    TK_KEYWORD_IS_CONST,
    TK_KEYWORD_IS_OWNER,
    TK_KEYWORD_IS_ARRAY,
    TK_KEYWORD_IS_FUNCTION,
    TK_KEYWORD_IS_SCALAR,
    TK_KEYWORD_IS_ARITHMETIC,
    TK_KEYWORD_IS_FLOATING_POINT,
    TK_KEYWORD_IS_INTEGRAL,
    
};

enum token_flags
{
    TK_FLAG_NONE = 0,
    TK_FLAG_FINAL = 1 << 0,                    /*compiler will see this token*/
    TK_FLAG_MACRO_EXPANDED = 1 << 1,           /*this token was generated from macro expansion*/
    TK_FLAG_HAS_SPACE_BEFORE = 1 << 2,         /*this token has spaces before*/
    TK_FLAG_HAS_NEWLINE_BEFORE = 1 << 3,       /*this token has newline before*/
    TK_FLAG_IDENTIFIER_IS_TYPEDEF = 1 << 4,    /*saves time on typedef search*/
    TK_FLAG_IDENTIFIER_IS_NOT_TYPEDEF = 1 << 5,

    TK_C_BACKEND_FLAG_HIDE = 1 << 6,                 /*c backend hidden*/
    
    TK_FLAG_IDENTIFIER_IS_ENUMERATOR = 1 << 7,       /*saves time on search*/

    TK_FLAG_IDENTIFIER_IS_NOT_ENUMERATOR = 1 << 8,   /*we know it is not enumerator*/    

    TK_FLAG_SLICED = 1 << 9,                         /*line-slicing in the middle*/

    TK_FLAG_LINE_CONTINUATION = 1 << 10 ,            /*token has one or more line-slicing*/

    TK_C_BACKEND_FLAG_SHOW_AGAIN = 1 << 11,          /*was hidden but maybe reappears*/

    TK_FLAG_ACTIVE = 1 << 12,                        /* ACTIVE means it is inside a if group that is active (final is always active) */

    TK_FLAG_MACRO_NOT_INVOKED = 1 << 13               /* function-like macro name rescanned without '(' after it; stays unreplaced */,

    TK_FLAG_OPT_CHECKED = 1 << 14                /* _Opt on the top level of a parameter (accepted), or in a cast (already error 2400) */
};

struct token
{
    enum token_type type;
    char* _Notnull _Owner lexeme; //TODO make const
    char* original;

    int line;
    int col;

    /*include level - 0 is the current file*/
    int level;

    enum token_flags flags;

    /*points to the token with file name or macro*/
    const struct token* token_origin;

    struct token* _Owner next;
    struct token* prev;
};

void token_delete( _Dtor struct token* _Owner _Opt p);

struct token_list
{
    struct token* _Owner head;
    struct token* tail;
};

void token_list_set_file(struct token_list* list, const struct token* _Opt filetoken, int line, int col);
bool token_list_is_empty(const struct token_list* p);
void token_list_swap(struct token_list* a, struct token_list* b);

struct token* _Owner clone_token(const struct token* p);
struct token* _Notnull token_list_add(struct token_list* list, struct token* _Owner pnew);
void token_list_remove(struct token_list* list, struct token* first, struct token* last);
struct token_list token_list_remove_get(struct token_list* list, struct token* first, struct token* last);
void token_list_append_list(struct token_list* restrict dest, _Clear struct token_list* restrict source);
void token_list_append_list_at_beginning(struct token_list* restrict dest, struct token_list* restrict source);
struct token* token_list_clone_and_add(struct token_list* list, const struct token* pnew);
char* _Owner token_list_join_tokens(struct token_list* list, bool bliteral);
void token_list_clear(_Clear struct token_list* list);


bool token_is_one_space(const struct token* _Opt token);
bool token_is_newline(const struct token* _Opt token);

bool token_is_blank(const struct token* _Opt p);
bool token_is_final(const struct token* _Opt p);
bool token_is_identifier_or_keyword(enum token_type t);


struct marker
{    
    const char* file;
    int line;
    int start_col;
    int end_col;

    // Line
    //~~~~~~~~^~~~~~~~~
    //begin  caret   end

    const struct token* p_token_caret;
    const struct token* p_token_begin;
    const struct token* p_token_end;
};


void print_line_and_token(struct marker* p_marker, bool color_enabled);
/* -find-definition: p_token comes from the file the cursor is in (the main file or a header) */
bool token_is_in_find_definition_file(const struct token* p_token, const struct options* options);

/* -find-definition: p_token covers the cursor line:col */
bool token_is_find_definition_cursor(const struct token* p_token, const struct options* options);

/* -rename: the identifiers found in phase 2, from all files */
struct rename_item
{
    char* _Notnull _Owner file;
    int line;
    int col;
};

/* an occurrence of the current file and the declaration it has in this file */
struct rename_pending
{
    struct rename_item item;
    struct rename_item declaration;
};

struct rename_list
{
    struct rename_item* _Owner data;
    int size;
    int capacity;
    struct rename_pending* _Owner pending;
    int pending_size;
    int pending_capacity;
    char old_name[200];
};

void rename_list_clear(_Clear struct rename_list* p);

/* -rename phase 2: records p_token and its declaration, decided by rename_list_commit */
void rename_record(struct options* options, const struct token* p_token, const struct token* _Opt p_declaration_name);

/*
    end of one file: keeps the occurrences whose declaration is the target or the declaration of an occurrence already kept;
    returns false when the file had occurrences but none could be decided
*/
bool rename_list_commit(struct rename_list* p, const struct options* options);

/* phase 3: the pairs of an undecided file, decided again later without compiling it */
struct rename_pairs
{
    struct rename_pending* _Owner data;
    int size;
    int capacity;
};

/* after rename_list_commit returned false: moves the pending pairs to out */
void rename_list_save_pending(struct rename_list* list, struct rename_pairs* out);

/* rename_list_commit on saved pairs; true (and saved cleared) when they were decided */
bool rename_list_commit_saved(struct rename_list* list, struct rename_pairs* saved, const struct options* options);

void rename_pairs_clear(_Clear struct rename_pairs* p);

void print_position(const char* _Opt path, int line, int col, enum diagnostic_ouput_format format, bool color_enabled, bool fullpath);

struct osstream;

void ss_print_position(struct osstream* ss,
                       const char* _Opt path,
                       int line, int col,
                       enum diagnostic_ouput_format format,
                       bool color_enabled,
                       bool fullpath);

/*
  The first line of a diagnostic, as diagnostic() and pos_diagnostic()
  print it: "file:line:col: warning N: text\n" (colors and msvc format
  included). Kept in one place so both stay identical.
*/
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
                                const char* text);

void ss_print_line_and_token(struct osstream* ss,
                             struct marker* p_marker,
                             bool color_enabled);

struct stream
{
    const char* _Notnull const source;
    const char* _Notnull current;
    int line;
    int col;
    int line_continuation_count;
    const char* _Notnull path;
};

int is_digit(const struct stream* p);
int is_nondigit(const struct stream* p);
void stream_match(struct stream* stream);


enum token_type parse_number(const char* lexeme, char suffix[4], _Out char erromsg[100]);
const unsigned char* str_utf8_decode(const unsigned char* s, _Out unsigned int* c);
const unsigned char* escape_sequences_decode_opt(const unsigned char* p, unsigned int* out_value);
