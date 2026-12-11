/*
 *  This file is part of cake compiler
 *  https://github.com/thradams/cake
*/

#pragma once
#include <stdbool.h>
#include "target.h"
#include <limits.h>
#include "fs.h"

struct global_unused_list;
struct rename_list;

/* options.request: what is asked besides compiling; only one at a time */
enum request_action
{
    REQUEST_NONE,
    REQUEST_FIND_DEFINITION,  /* -find-definition line col */
    REQUEST_FIND_DECLARATION, /* -find-declaration line col */
    REQUEST_RENAME,           /* -rename line col newname */
    REQUEST_FIND_USAGES,      /* -find-usages line col */
    REQUEST_REPORT_UNUSED,    /* -unused-extern-report */
    REQUEST_COMPLETE,         /* -complete line col */
};

enum standard_version
{
    STD_C23,
    STD_C2Y,
    STD_EXT,
};

enum diagnostic_ouput_format
{
    DIAGNOSTIC_OUTPUT_FORMAT_GCC,
    DIAGNOSTIC_OUTPUT_FORMAT_MSVC,
    DIAGNOSTIC_OUTPUT_FORMAT_CAKE,
};

enum diagnostic_id {

    W_LOCATION = 0,

    W_WARNING_DIRECTIVE = 1,
    W_UNUSED_VARIABLE = 2,
    W_DEPRECATED = 3,
    W_ENUN_CONVERSION = 4,

    W_TOKEN_SLICED = 5,
    W_UNUSED_PARAMETER = 6,
    W_DECLARATOR_HIDE = 7,
    W_TYPEOF_ARRAY_PARAMETER = 8,
    W_ATTRIBUTES = 9,
    W_EXPRESSION_RESULT_NOT_USED = 10,
    W_STYLE = 11,
    W_MULTI_LINE_COMMENT = 12,
    W_LINE_SLICING = 13,
    W_STRING_SLICED = 14,
    W_DISCARDED_QUALIFIERS = 15,
    W_MACRO_REDEFINITION = 16,
    W_UNINITIALZED = 17,
    W_RETURN_LOCAL_ADDR = 18, //(TODO)
    W_MUST_USE_ADDRESSOF = 19,
    W_ARRAY_INDIRECTION = 20,

    W_UNUSED_WARNING_21 = 21,
    W_FLOW_NOT_OWNER = 22,
    W_FLOW_USING_TEMPORARY_OWNER = 23,
    W_FLOW_MOVE_ASSIGNMENT_OF_NON_OWNER = 24,
    W_FLOW_NON_OWNER_TO_OWNER_ASSIGN = 25,
    W_FLOW_DISCARDING_OWNER = 26,
    W_UNUSED_WARNING_27 = 27,

    W_FLOW_NON_NULL = 28,
    W_FLOW_MISSING_DTOR = 29,
    W_FLOW_UNINITIALIZED = 30,
    W_FLOW_LIFETIME_ENDED = 31,
    W_FLOW_MOVED = 32,
    W_FLOW_NULL_DEREFERENCE = 33,
    W_FLOW_NOT_USED_34 = 34,
    W_FLOW_NULLABLE_TO_NON_NULLABLE = 35,
    W_FLOW_DIVISION_BY_ZERO = 36,

    W_DIVISION_BY_ZERO = 37,
    W_UNUSED_WARNING_38 = 38,
    W_PASSING_NULL_AS_ARRAY = 39,
    W_INCOMPATIBLE_ENUN_TYPES = 40,
    W_MULTICHAR_ERROR = 41,
    W_OUT_OF_BOUNDS = 42,
    W_ASSIGNMENT_OF_ARRAY_PARAMETER = 43,
    W_CONDITIONAL_IS_CONSTANT = 44,

    W_SWITCH = 45,

    W_UNSUAL_NULL_POINTER_CONSTANT = 46,
    W_SIZEOF_ARRAY_ARGUMENT = 47,
    W_CONST_NOT_INITIALIZED = 48,
    W_NULL_CONVERTION = 49,
    W_IMPLICITLY_UNSIGNED_LITERAL = 50,
    W_INTEGER_OVERFLOW = 51,
    W_ARRAY_SIZE = 52,

    W_SIZEOF_FUNCTION = 53,
    W_ERROR_INCOMPATIBLE_TYPES = 54,

    W_UNUSED_LABEL = 55,

    W_REDEFINING_BUITIN_MACRO = 56,
    W_UNUSED_FUNCTION = 57,
    W_BOOL_COMPARISON = 58,
    W_WARNING_DID_NOT_HAPPEN = 59,
    W_NULLABLE_TO_NON_NULLABLE = 60,
    W_CAST_TO_SAME_TYPE = 61,

    W_TO_MANY_INITIALIZERS = 62,
    W_FLOAT_RANGE = 63,

    W_WARNING_LIT_STRING = 64,
    W_SIGNED_TO_UNSIGNED = 65,
    W_INFO = 66,
    W_COMPILE_ASSERT_UNPROVEM = 67,
    W_FLOW_UNREACHABLE_CODE = 68,
    W_FLOW_CLEAR_NOT_ZERO_AT_EXIT = 69,
    /*
       Flow-derived out-of-bounds. Deliberately a DIFFERENT id from
       W_OUT_OF_BOUNDS (42), which expressions.c reports at parse time for a
       constant index. get_diagnostic_phase is per-id, so one id emitted from
       two phases cannot have a correct phase -- and `//lint` is checked at
       that phase, so a suppression written for the flow form was tested
       before flow analysis had queued anything. Splitting the id gives each
       form an unambiguous phase: 42 -> phase 0, this -> phase 2.
       See samples/flow3/array-bounds.c.
    */
    W_FLOW_OUT_OF_BOUNDS = 70,
    W_FLOW_CTOR_NOT_INITIALIZED_AT_EXIT = 71,
    W_FLOW_PARAM_OWNER_CONSUMED_AT_EXIT = 72,
    W_UNKNOWN_ESCAPE_SEQUENCE = 73,
    W_CONSTANT_VALUE_NOT_REPRESENTABLE = 74,
    W_POINTER_TO_INT = 75,
    W_STRING_LITERAL_COMPARISON = 76,
    W_STATIC_FUNCTION_NOT_DEFINED = 77,

    /*
        Parse-time (phase 0) counterparts of W_FLOW_NON_OWNER_TO_OWNER_ASSIGN /
        W_FLOW_USING_TEMPORARY_OWNER, emitted by expressions.c's
        extended_check_assigment. Distinct ids are needed because those two
        are hard-registered as phase 2 (flow analysis) below in
        diagnostic_get_phase -- a `//lint` comment checked during parsing
        would look for them in the wrong phase and report "not recognized"
        even though the (correct) warning fired. See samples/flow3/array-bounds.c
        for the same phase-split precedent (W_OUT_OF_BOUNDS / W_FLOW_OUT_OF_BOUNDS).
    */
    W_NON_OWNER_TO_OWNER_ASSIGN = 78,
    W_USING_TEMPORARY_OWNER = 79,
    W_POINTER_TO_OWNER_EXPECTED = 80,
    W_OWNER_ALIASED_BY_NON_OWNER_POINTER = 81,
    W_PARAM_COULD_BE_CONST = 82,
    W_PARAM_SET_BUT_NOT_USED = 83,
    W_SET_BUT_NOT_USED = 84,
    W_FLOW_CONDITION_KNOWN_AT_COMPILE_TIME = 85,
    W_FORMAT = 86,
    W_INT_TO_ENUM_CONVERSION = 87,
    W_FLOW_FALLTHROUGH = 88,
    W_MALLOC_SIZE_NOT_MULTIPLE_OF_SIZEOF = 89,
    W_FLOW_PARAM_UNINITIALIZED_AT_EXIT = 90,
    W_ASSIGNMENT_IN_CONDITION = 91,
    W_QUALIFIER_ON_RETURN_TYPE = 92,
    W_FIND_DEFINITION = 93, /* -find-definition result, the only diagnostic reported in that mode */
    W_UNUSED_MACRO = 94, /* macro defined in the source file and never used; off by default, on with -unused-extern-report */
    W_UNUSED_EXTERN_FUNCTION = 95, /* -unused-extern-report: external function not used in any of the files */
    W_UNUSED_ENUMERATOR = 96, /* -unused-extern-report: enumerator not used in any of the files */
    W_FLOW_NOT_DONE = 97, /* flow analysis of a function was not done, the message says why */
    W_FLOW_RETURN_TYPE = 98, /* non-void function can reach the end without return */
    W_MOVE_FROM_CONST_OWNER = 99, /* const object cannot be moved: someone may be pointing to it */
    W_FLOW_PARAM_MAY_ALIAS = 100, /* the function has an error when two pointer parameters point to the same object */
    W_FLOW_RESTRICT_ARGUMENTS_ALIAS = 101, /* arguments of a restrict parameter may point to the same object */
    W_FLOW_RESTRICT_PARAMETER_RETURNED = 102, /* the function returns a pointer into the object of a restrict parameter */
    W_FLOW_ARGUMENT_SMALLER_THAN_ARRAY_PARAMETER = 103, /* pointer argument reaches fewer elements than the array parameter size */
    W_FLOW_VALUE_NOT_TRACKED = 104, /* a value of the flow analysis does not fit in 64 bits: it is treated as unknown */
    W_UNRECHEBABLE_CATCH = 105,
    W_FLOW_FUNCTION_NEVER_RETURNS = 106, /* every path of the function ends in a noreturn call, but it is not noreturn */
    W_ENUMERATOR_TRUNCATED = 107, /* MSVC-like enum type: enumerator value does not fit in int */
    W_UNUSED_WARNING_108 = 108,
    W_UNUSED_WARNING_109 = 109,
    W_UNUSED_WARNING_110 = 110,
    W_UNUSED_WARNING_111 = 111,
    W_UNUSED_WARNING_112 = 112,
    W_UNUSED_WARNING_113 = 113,
    W_UNUSED_WARNING_114 = 114,
    W_UNUSED_WARNING_115 = 115,
    W_UNUSED_WARNING_116 = 116,
    W_UNUSED_WARNING_117 = 117,
    W_UNUSED_WARNING_118 = 118,
    W_UNUSED_WARNING_119 = 119,
    W_CONST_REACHABLE_MODIFIED = 120,
    W_UNUSED_WARNING_121 = 121,
    W_REDUNDANT_NULLABILITY = 122,
    W_SHORT_STRUCT_CAST = 123,
    W_UNUSED_WARNING_124 = 124,
    W_UNUSED_WARNING_125 = 125,
    W_VA_START_REQUIRES_C23 = 126,
    W_UNARY_MINUS_ON_UNSIGNED = 127,


    C_ERROR_TOKENIZER_MISSING_TERMINATING = 630,
    C_ERROR_TOKENIZER_MISSING_TERMINATING_QUOTE = 631,
    C_ERROR_TOKENIZER_MISSING_END_OF_COMMENT = 632,
    C_ERROR_TOKENIZER_EMPTY_CHARACTER_CONSTANT = 633,

    C_ERROR_INVALID_QUALIFIER_FOR_POINTER = 640,
    C_ERROR_UNEXPECTED = 650,
    C_ERROR_TOO_MANY_ARGUMENTS = 660,
    C_ERROR_TOO_FEW_ARGUMENTS = 670,
    C_ERROR_NOT_FOUND = 680,
    C_ERROR_NO_MATCH_FOR_GENERIC = 690,
    C_ERROR_SUBSCRIPTED_VALUE_IS_NEITHER_ARRAY_NOR_POINTER = 700,
    C_ERROR_CALLED_OBJECT_IS_NOT_FUNCTION_OR_FUNCTION_POINTER = 710,
    C_ERROR_STRUCT_MEMBER_NOT_FOUND = 720,
    C_ERROR_STRUCTURE_OR_UNION_REQUIRED = 730,
    C_ERROR_STRUCT_IS_INCOMPLETE = 740,

    C_ERROR_CASE_NOT_IN_SWITCH = 750,

    C_ERROR_BREAK_NOT_WITHIN_ITERATION = 760,
    C_ERROR_CONTINUE_NOT_WITHIN_ITERATION = 770,

    C_ERROR_INDIRECTION_REQUIRES_POINTER_OPERAND = 780,
    C_ERROR_INVALID_TOKEN = 790,
    C_ERROR_EXPECTED_STRUCT_TYPE = 800,
    C_ERROR_EXPECTED_TYPE_NAME = 810,
    C_ERROR_LEFT_IS_NOT_ARITHMETIC = 820,
    C_ERROR_RIGHT_IS_NOT_ARITHMETIC = 830,
    C_ERROR_LEFT_IS_NOT_INTEGER = 840,
    C_ERROR_RIGHT_IS_NOT_INTEGER = 850,
    C_ERROR_INVALID_TYPE = 860,
    C_ERROR_LEFT_IS_NOT_SCALAR = 870,
    C_ERROR_RIGHT_IS_NOT_SCALAR = 880,
    C_ERROR_INCOMPATIBLE_POINTER_TYPES = 890,
    C_ERROR_ASSIGNMENT_OF_FUNCTION = 900,
    C_ERROR_ASSIGNMENT_TO_EXPRESSION_WITH_ARRAY_TYPE = 910,
    C_ERROR_ASSIGNMENT_OF_READ_ONLY_OBJECT = 920,
    C_ERROR_LVALUE_ASSIGNMENT = 930,
    C_ERROR_CONDITION_MUST_HAVE_SCALAR_TYPE = 940,
    C_ERROR_INCOMPATIBLE_TYPES = 950,
    C_ERROR_EXPECTED_CONSTANT_EXPRESSION = 960,
    C_ERROR_UNEXPECTED_TOKEN = 970,
    C_ERROR_CANNOT_COMBINE_WITH_PREVIOUS_LONG_LONG = 980,
    C_ERROR_EXPECTED_DECLARATION = 990,
    C_ERROR_STATIC_OR_TYPE_QUALIFIERS_NOT_ALLOWED_IN_NON_PARAMETER = 1000,
    C_ERROR_OBJ_OWNER_CAN_BE_USED_ONLY_IN_POINTER = 1010,
    C_ERROR_REDECLARATION = 1020,
    C_ERROR_TAG_TYPE_DOES_NOT_MATCH_PREVIOUS_DECLARATION = 1030,
    C_ERROR_MISSING_ENUM_TAG_NAME = 1040,
    C_ERROR_MULTIPLE_DEFINITION_ENUM = 1050,
    C_ERROR_STATIC_ASSERT_FAILED = 1060,
    C_ERROR_STATIC_SET = 1070,
    C_FLOW_ANALIZER_ERROR_STATIC_STATE_FAILED = 1080,
    C_ERROR_ATTR_UNBALANCED = 1090,
    C_ERROR_UNEXPECTED_END_OF_FILE = 1100,
    C_ERROR_THROW_STATEMENT_NOT_WITHIN_TRY_BLOCK = 1110,
    C_ERROR_VOID_FUNCTION_SHOULD_NOT_RETURN_VALUE = 1120,
    C_ERROR_NON_VOID_FUNCTION_SHOULD_RETURN_VALUE = 1121,
    C_ERROR_ARGUMENT_SIZE_SMALLER_THAN_PARAMETER_SIZE = 1130,
    C_ERROR_TOKEN_NOT_VALID_IN_PREPROCESSOR_EXPRESSIONS = 1140,
    C_ERROR_FILE_NOT_FOUND = 1150,
    C_ERROR_MISSING_CLOSE_PARENTHESIS = 1160,
    C_ERROR_EXPRESSION_ERROR = 1170,
    C_ERROR_PREPROCESSOR_C_ERROR_DIRECTIVE = 1180,
    C_ERROR_TOO_FEW_ARGUMENTS_TO_FUNCTION_LIKE_MACRO = 1190,
    C_ERROR_TOO_MANY_ARGUMENTS_TO_FUNCTION_LIKE_MACRO = 1191,
    C_ERROR_EXIT_DEFER = 1200,
    C_ERROR_JUMP_OVER_DEFER = 1201,
    C_ERROR_JUMP_OVER_VLA = 1202,
    C_ERROR_PREPROCESSOR_MISSING_MACRO_ARGUMENT = 1210,
    C_ERROR_ADDRESS_OF_REGISTER = 1220,
    C_ERROR_OPERATOR_NEEDS_LVALUE = 1230,
    C_ERROR_CHARACTER_TOO_LARGE = 1240,
    C_ERROR_PRAGMA_ERROR = 1250,
    C_ERROR_OUT_OF_MEM = 1260,
    C_ERROR_STORAGE_SIZE = 1270,
    C_ERROR_RETURN_LOCAL_OWNER_TO_NON_OWNER = 1280,
    C_ERROR_AUTO_NEEDS_SINGLE_DECLARATOR = 1290,
    C_ERROR_TWO_OR_MORE_SPECIFIERS = 1300,
    C_ERROR_FLOW_OPERATOR_INCREMENT_CANNOT_BE_USED_IN_OWNER = 1310,
    C_ERROR_FLOW_OPERATOR_DECREMENT_CANNOT_BE_USED_IN_OWNER = 1320,
    C_PRE_DIVISION_BY_ZERO = 1330,
    C_ERROR_INT_TO_POINTER = 1340,
    C_ERROR_LITERAL_OVERFLOW = 1350,
    C_CHARACTER_NOT_ENCODABLE_IN_A_SINGLE_CODE_UNIT = 1360,
    C_MULTICHAR_ERROR = 1370,
    C_INVALID_TOKEN = 1380,
    C_INVALID_ARGUMENT_NELEMENTSOF = 1390,
    C_ERROR_RETURN_CANNOT_BE_USED_INSIDE_DEFER = 1400,
    C_ERROR_FUNCTION_RETURNS_FUNCTION = 1410,
    C_ERROR_FUNCTION_RETURNS_ARRAY = 1420,

    C_ERROR_LABEL_NOT_DEFINED = 1430,

    C_ERROR_DUPLICATED_LABEL = 1440,
    C_ERROR_DUPLICATED_CASE = 1450,
    C_ERROR_SUBSCRIPT_IS_NOT_AN_INTEGER = 1560,
    C_ERROR_DUPLICATE_DEFAULT_GENERIC_ASSOCIATION = 1570,
    C_ERROR_MULTIPLE_DEFAULT_LABELS_IN_ONE_SWITCH = 1780,
    C_ERROR_POINTER_TO_FLOATING_TYPE = 1790,
    C_ERROR_FLOATING_TYPE_TO_POINTER = 1800,
    C_ERROR_NULLPTR_CAST_ERROR = 1810,
    C_ERROR_MACRO_REDEFINITION = 1820,
    C_ERROR_INVALID_PREPROCESSING_DIRECTIVE = 1830,
    C_ERROR_FUNCTION_CANNOT_BE_MEMBER = 1840,
    C_ERROR_NON_INTEGRAL_ENUM_TYPE = 1850,
    C_ERROR_REQUIRES_COMPILE_TIME_VALUE = 1860,
    C_ERROR_OUTER_SCOPE = 1870,
    C_ERROR_VARIABLY_MODIFIED_MEMBER = 1880,
    C_ERROR_LOCAL_FUNCTION_STORAGE = 1890,
    C_ERROR_TYPEOF_BITFIELD = 1900,
    C_ERROR_INVALID_VLA_INITIALIZATION = 1910,
    C_ERROR_PATH_TOO_LONG = 1920,
    C_ERROR_FLOW_WRITE_QUALIFIER_CANNOT_BE_CONST = 1930,
    C_ERROR_FLOW_WRITE_QUALIFIER_MUST_QUALIFY_POINTEE = 1940,
    C_ERROR_CONSTANT_VALUE_NOT_REPRESENTABLE = 1950,
    C_ERROR_STRUCT_UNION_COMPARISON_ILLEGAL = 1960,
    C_ERROR_ILLEGAL_USE_OF_TYPE_VOID = 1970,
    C_ERROR_EXTERN_WITH_INITIALIZER_AT_BLOCK_SCOPE = 1980,
    C_ERROR_VOID_PARAMETER_NOT_ALONE = 1990,
    C_ERROR_OPERATOR_CANNOT_BE_APPLIED = 2000,
    C_ERROR_TYPEDEF_CANNOT_BE_USED_FOR_FUNCTION_DEFINITION = 2010,
    C_ERROR_DUPLICATE_TYPE_QUALIFIER = 2020,
    C_ERROR_TYPEDEF_MISSING_TAG_NAME = 2030,
    C_ERROR_REDEFINITION_CANNOT_BE_OVERLOADED_WITH_TYPEDEF = 2040,
    C_ERROR_INVALID_DECLARATION_CONDITION = 2050,
    C_ERROR_INVALID_BITINT_WIDTH = 2060,
    C_ERROR_TAG_REDEFINITION = 2070,
    C_ERROR_TOO_MANY_STORAGE_CLASS_SPECIFIERS = 2080,
    C_ERROR_ATOMIC_QUALIFIER_ON_ARRAY = 2090,
    C_ERROR_ATOMIC_QUALIFIER_ON_FUNCTION = 2100,
    C_ERROR_ALIGNMENT_SPECIFIER_ON_BITFIELD = 2110,
    C_ERROR_ALIGNMENT_SPECIFIER_ON_FUNCTION = 2120,
    C_ERROR_ALIGNMENT_SPECIFIER_LESS_STRICT = 2130,
    C_ERROR_ALIGNMENT_SPECIFIER_WITH_REGISTER = 2140,
    C_ERROR_ALIGNMENT_SPECIFIER_WITH_TYPEDEF = 2150,
    C_ERROR_ALIGNMENT_SPECIFIER_NOT_INTEGER_CONSTANT = 2160,
    C_ERROR_AUTO_AT_FILE_SCOPE = 2170,
    C_ERROR_REGISTER_AT_FILE_SCOPE = 2180,
    C_ERROR_ARRAY_DESIGNATOR_NOT_INTEGER_CONSTANT = 2190,
    C_ERROR_ENUM_TAG_WITHOUT_BODY_OR_UNDERLYING_TYPE = 2200,
    C_ERROR_DUPLICATE_ENUMERATOR = 2210,
    C_ERROR_BITINT_ENUM_UNDERLYING_TYPE = 2220,
    C_ERROR_RESTRICT_ON_NON_POINTER_TYPE = 2230,
    C_ERROR_NOT_USED = 2240,
    C_ERROR_FUNCTION_SPECIFIER_ON_NON_FUNCTION = 2250,
    C_ERROR_CAST_TO_NON_SCALAR_TYPE = 2260,
    C_ERROR_NULLPTR_COMPARISON = 2270,
    C_ERROR_THREAD_LOCAL_ON_FUNCTION = 2280,
    C_ERROR_INVALID_STORAGE_CLASS_IN_PARAMETER = 2290,
    C_ERROR_THREAD_LOCAL_MISMATCH_IN_REDECLARATION = 2300,
    C_ERROR_INCONSISTENT_ALIGNMENT_IN_REDECLARATION = 2310,
    C_ERROR_FUNCTION_POINTER_TO_OBJECT_POINTER = 2320,
    C_ERROR_EMPTY_INITIALIZER_FOR_ARRAY_OF_UNKNOWN_SIZE = 2330,
    C_ERROR_CONSTEXPR_INVALID_QUALIFIED_TYPE = 2340,
    C_ERROR_DECLARATION_DOES_NOT_DECLARE_ANYTHING = 2350,
    C_ERROR_FLEXIBLE_ARRAY_MEMBER_IN_UNION = 2360,
    C_ERROR_ARRAY_DESIGNATOR_IN_NON_ARRAY = 2370,
    C_ERROR_CONSTEXPR_POINTER_NOT_NULL = 2380,
    C_ERROR_CODEGEN_UNSUPPORTED = 2390,
    C_ERROR_ANNOTATION_IN_CAST = 2400,
    C_ERROR_OPT_NOT_ON_PARAMETER = 2410,
    C_ERROR_RESERVED_PREFIX = 2420,
    C_ERROR_SHORT_STRUCT_CONVERSION = 2430,
    C_ERROR_SHORT_STRUCT_MEMBER = 2440,
    C_ERROR_SHORT_STRUCT_INCOMPLETE_MEMBER = 2450,
    C_ERROR_SHORT_STRUCT_NO_COMMON_MEMBER = 2460,
    C_ERROR_ABSTRACT_STRUCT_OBJECT = 2470,
    C_ERROR_SHORT_STRUCT_NOT_DEFINITION = 2480,
    C_ERROR_FLEXIBLE_ARRAY_MEMBER_COPY = 2490,
};


bool is_diagnostic_configurable(enum diagnostic_id id);

int get_diagnostic_phase(enum diagnostic_id w);

enum case_style
{
    CASE_SNAKE,
    CASE_CAMELCASE,
    CASE_PASCALCASE,
    CASE_UPPERCASE,
};

enum brace_style
{
    BRACE_STYLE_ALLMAN, // { on its own line
    BRACE_STYLE_KNR,    // { on the same line as the controlling statement,
};


enum func_brace_style
{
    FUNC_BRACE_STYLE_ALLMAN, // { on its own line
    FUNC_BRACE_STYLE_KNR,    // { on the same line as the controlling statement,
};

enum else_style
{
    ELSE_STYLE_NEW_LINE,  
    ELSE_STYLE_SAME_LINE, 
};

enum pointer_style
{
    POINTER_STYLE_WEST,
    POINTER_STYLE_EAST,
};

enum indent_style
{
    INDENT_STYLE_SPACES,
    INDENT_STYLE_TABS,
};

struct style_options
{
    enum case_style struct_name_case;    
    enum case_style enum_name_case;      
    enum case_style function_name_case;  
    enum case_style global_name_case;    
    enum case_style local_name_case;     
    enum case_style enumerator_name_case;
    enum case_style member_name_case;
    enum case_style parameter_name_case;

    enum brace_style      open_brace_style;       /* control-flow blocks  */
    enum func_brace_style func_open_brace_style;  /* function bodies      */
    enum else_style else_style;                   /* new line, same line  */
    enum pointer_style pointer_style;             /*west, east            */

    enum indent_style indent_style;               /* tabs or spaces       */
    int               indent_width;               /* number of spaces     */

    
    bool space_after_comma;                       /* one space after ','                 */
    bool no_space_before_semicolon;               /* no space before ';'                 */
    bool space_after_keyword;                     /* one space between keyword and '('   */
    bool space_after_return;                      /* one space between 'return' and expr */
    bool no_space_before_call_paren;              /* no space between callee and '('     */
    bool space_around_binary_operators;           /* one space on each side of binary op */
    bool single_declarator_per_declaration;       /* no "int i, j;" - one declarator per declaration */
};


struct style_options style_options_cake(void);
struct style_options style_options_gnu(void);
struct style_options style_options_microsoft(void);

#define BITSET_SIZE 128
#define BITSET_WORD_BITS (CHAR_BIT * sizeof(unsigned long))
#define BITSET_WORDS ((BITSET_SIZE + BITSET_WORD_BITS - 1) / BITSET_WORD_BITS)

struct bitset
{
    unsigned long bits[BITSET_WORDS];
};

struct diagnostic
{
    struct bitset errors;   /* set of warnings reported as errors */
    struct bitset warnings; /* set of warnings reported as warnings */
    struct bitset notes;    /* set of warnings reported as notes */
};

extern struct diagnostic default_diagnostic;

void diagnostic_remove(struct diagnostic* d, enum diagnostic_id w);

struct diagnostic_stack
{
    int top_index;
    struct diagnostic stack[10];
};

int diagnostic_stack_push_empty(struct diagnostic_stack* diagnostic_stack);
void diagnostic_stack_pop(struct diagnostic_stack* diagnostic_stack);


struct options
{
    enum standard_version input; /* check code againt this standard */
    struct platform platform;    /* output target (gcc, msvc...), filled by -target= */

    /*
      #pragma CAKE diagnostic push
      #pragma CAKE diagnostic pop
    */
    struct diagnostic_stack diagnostic_stack;

    struct style_options style; /* format and check style settings */

    bool quiet;                 /* -quiet: no report on success */
    bool show_includes;         /* -show-includes:  ouput the include file path       */
    char copy_headers[200];     /* -copy-headers: mode that can copy included headers */
    bool format;                /* -format: format code                               */
    int format_first_line;      /* -format-lines=first:last                           */
    int format_last_line;       /* -format-lines=first:last                           */

    /* output */
    bool line_directives;       /* emmit #line directorives */
    bool no_register_temporaries; /* -no-register: temporaries are not declared register */
    bool runtime_asserts;       /* -runtime-asserts: generate runtime code for _Assert */


    bool flow_analysis;         /* run flow analysis */
    int flow_max_tracked_objects; /* objects tracked per function before warning 97: -flow-limit=N, #pragma flow limit N; 0 uses the default */
    bool test_mode;             /* -testmode : reports success with 0 errors/warnings */
    bool clear_error_at_end;    /* used by tests*/

    bool enable_cake_contracts; /* -safety: Cake contracts (_Owner, _Opt, _Out..., non-null default) are checked */
    bool preprocess_only;       /* -E: preprocess only */

    bool preprocess_def_macro;  /* -preprocess-def-macro : preprocess #def */

    bool warnings_as_errors;    /* -Werror: Reports every enabled warning as an error.    */    

    bool sarif_output;          /* -sarif: generates SARIF output file */    
    bool no_output;             /* -no-output:  if true cake does not generate output */

    bool ignore_lint;           /* -ignore-lint: //lint comments are plain comments */

    bool const_literal;         /* -const-literal: makes literal strings const */
    bool no_bitfields;          /* -no-bitfields: generated code has no bitfields */
    bool flexible_array_member; /* -flexible-array-member: generated code keeps a[] (the target compiler accepts it) */

    /*
      -fdiagnostics-format=msvc
      -msvc-output
    */
    enum diagnostic_ouput_format diagnostic_ouput_format;

    /*
      -fdiagnostics-color=never
    */
    bool color_disabled;

    /*
      -dump-tokens
      print tokens before preprocessor
    */
    bool dump_tokens;

    /*
      -dump-pp-tokens
      (print tokens after preprocessor)
    */
    bool dump_pptokens;

    /*
      -autoconfig
    */
    bool auto_config;

    /*
      -no-includes
      cake.json's include directories are not used: every directory comes
      on the command line (-I)
    */
    bool no_includes;
  
    /*
      -o filename
      defines the ouputfile when 1 file is used
    */
    char output[200];
    char sarifpath[200];

    /* -output-root=dir: output goes to dir/<platform>/<path relative to dir> */
    char output_root[1024];

    /*
      -dont-generate-time-stamp
      When set, the generated file does not include the timestamp comment
      at the top (useful for reproducible builds / diffing).
    */
    bool dont_generate_time_stamp;

    /*
      -keep-inactive-tokens
      When set, tokens from inactive preprocessor blocks (e.g. #if 0 ... #endif)
      are kept in memory (needed for tools that recreate source code, like the IDE).
      By default they are discarded to reduce memory usage.
    */
    bool keep_inactive_tokens;

    bool use_cake_headers; /*-cake-headers: use cake own headers */

    /*
      What this compilation is asked for, besides compiling: these modes
      never run together.

      -find-definition line col, -find-declaration line col
      Parses until the declaration that contains line:col (1-based, main file)
      and reports where the identifier under it is defined (or declared).
      Diagnostics, flow analysis and output are disabled.

      -complete line col
      Parses until the expression at line:col and prints the names that can
      be written there, one per line: name<TAB>kind<TAB>type. After '.' or
      '->' the members of the struct, otherwise the names in scope.
    */
    enum request_action request;
    int find_definition_line;
    int find_definition_col;

    /*
      Set by compile(): the file the cursor line:col is in. It can be a
      header, reached through the #include of the file being compiled.
    */
    char find_definition_file[FS_MAX_PATH];

    /*
      Set by compile() for the files after the cursor file, when the cursor
      resolved only to a declaration: the name whose definition is searched
      at file scope (line is 0 then). static names are searched only in the
      cursor file.
    */
    char find_definition_name[200];

    /*
      Set by compile() for -find-definition: a declaration found at the
      cursor is not reported - only the definition is. When no definition
      is found, the declaration is reported at the end.
    */
    bool find_definition_hide_declaration;
    bool find_definition_name_static;
    bool find_definition_name_is_tag; /* find_definition_name is a struct, union or enum tag */

    /*
      -rename line col newname
      Phase 1 is -find-definition, but it resolves to the declaration. In
      phase 2 (find_definition_line is 0) every identifier that resolves to
      the declaration at rename_target_file:line:col is recorded in
      p_rename_list. The occurrences are replaced in the files.
    */
    char rename_new_name[200];
    char rename_old_name[200]; /* phase 2: files without it are not parsed */
    bool rename_macro;         /* phase 2: only the preprocessor runs */
    char rename_target_file[FS_MAX_PATH];
    int rename_target_line;
    int rename_target_col;
    struct rename_list* p_rename_list;

    /*
      -unused-extern-report
      Report mode: only the unused functions are reported (see
      options_diagnostic_is_muted), no flow analysis and no output.
    */
    struct global_unused_list* p_unused_functions;
};

/* -find-definition, -find-declaration, -rename: the cursor is resolved by the find code */
bool options_is_find_request(const struct options* options);

/* -find-declaration, -rename: the cursor resolves to the declaration, not the definition */
bool options_find_wants_declaration(const struct options* options);

/* number of values that follow the option arg (e.g. 3 for -rename: line, col and new name) */
int option_value_count(const char* arg);

int fill_options(struct options* options,
                 int argc,
                 const char** argv);

/* any request (find, rename, -unused-extern-report): no flow analysis, no output, only their own report */
bool options_is_report_mode(const struct options* options);

/* true when a report mode does not report w */
bool options_diagnostic_is_muted(const struct options* options, enum diagnostic_id w);

bool is_diagnostic_enabled(const struct options* options, enum diagnostic_id w);

void print_help();

void options_set_error(struct options* options, enum diagnostic_id w, bool value);
void options_set_warning(struct options* options, enum diagnostic_id w, bool value);
bool diagnostic_can_happen(const struct options* options, enum diagnostic_id w);

void options_set_note(struct options* options, enum diagnostic_id w, bool value);
void options_set_all_warnings(struct options* options);
void options_set_clear_all_warnings(struct options* options);

bool options_diagnostic_is_error(const struct options* options, enum diagnostic_id w);
bool options_diagnostic_is_warning(const struct options* options, enum diagnostic_id w);
bool options_diagnostic_is_note(const struct options* options, enum diagnostic_id w);
