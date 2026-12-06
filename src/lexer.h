#ifndef LEXER_H
#define LEXER_H

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>

#include "lib/arena.h"
#include "lib/dynamic_array.h"

#define MAX_DIGITS 32
#define IDENT_NAME_BUFFER_SIZE (size_t)1024

#define XXX assert(false && "Not implemented")

#define U8_MAX  255U
#define U16_MAX 65535U
#define U32_MAX 4294967295UL
#define U64_MAX 18446744073709551615ULL
#define S8_MAX  127
#define S16_MAX 32767
#define S32_MAX 2147483647
#define S64_MAX 9223372036854775807

#define COLOR_RESET   "\x1B[0m"
#define COLOR_RED     "\x1B[91m"
#define COLOR_GREEN   "\x1B[32m"
#define COLOR_MAGENTA "\x1B[95m"
#define COLOR_ICE     "\x1B[96m"
#define COLOR_WHITE   "\x1B[37m"
#define COLOR_WHITE_BOLD  "\x1B[1;37m"

extern const char *LABEL_HINT;
extern const char *LABEL_NOTE;
extern const char *LABEL_ERROR;
extern const char *LABEL_WARNING;

typedef struct AstIdentifier AstIdentifier;

typedef enum TokenType {
    TOKEN_NONE      = 0,

    // Mentally insert ASCII values here ...

    TOKEN_LITERAL_INTEGER    = 128,
    TOKEN_LITERAL_FLOAT      = 129,
    TOKEN_LITERAL_STRING     = 130,
    TOKEN_LITERAL_IDENTIFIER = 131,
    TOKEN_LITERAL_BOOLEAN    = 132,
    TOKEN_LITERAL_FALSE      = 133,
    TOKEN_LITERAL_TRUE       = 134,
    TOKEN_LITERAL_NULL       = 135,

    TOKEN_BITWISE_SHIFT_LEFT  = 138,
    TOKEN_BITWISE_SHIFT_RIGHT = 139,

    TOKEN_LOGICAL_OR    = 140,
    TOKEN_LOGICAL_AND   = 141,
    TOKEN_LESS_EQUAL    = 142,
    TOKEN_GREATER_EQUAL = 143,
    TOKEN_DOUBLE_EQUAL  = 144,
    TOKEN_NOT_EQUAL     = 145,

    TOKEN_PLUS_EQUAL   = 146,
    TOKEN_MINUS_EQUAL  = 147,
    TOKEN_TIMES_EQUAL  = 148,
    TOKEN_DIVIDE_EQUAL = 149,
    TOKEN_MODULO_EQUAL      = 136,
    TOKEN_XOR_EQUAL         = 137,
    TOKEN_OR_EQUAL          = 157,
    TOKEN_AND_EQUAL         = 158,
    TOKEN_SHIFT_LEFT_EQUAL  = 159,
    TOKEN_SHIFT_RIGHT_EQUAL = 177,
    TOKEN_SWITCH       = 178,
    TOKEN_CASE         = 179,
    TOKEN_UNION        = 250,
    TOKEN_FAT_ARROW    = 251, // => in a switch expression
    TOKEN_DOUBLE_QUESTION = 252, // ?? e.g name ?? "anonymous"
    TOKEN_QUESTION_DOT    = 253, // ?. e.g user?.address

    TOKEN_DOUBLE_COLON = 150,
    TOKEN_COLON_EQUAL  = 151,
    TOKEN_RIGHT_ARROW  = 152,
    TOKEN_DOUBLE_DOT   = 153,
    TOKEN_TRIPLE_DOT   = 154,
    TOKEN_IN           = 155,

    TOKEN_IF           = 162,
    TOKEN_ELSE         = 163,
    TOKEN_RETURN       = 164,
    TOKEN_BREAK        = 165,
    TOKEN_CONTINUE     = 166,
    TOKEN_FOR          = 167,
    TOKEN_WHILE        = 168,
    TOKEN_TYPEOF       = 169,
    TOKEN_SIZEOF       = 170,
    TOKEN_AS           = 171,
    TOKEN_NEW          = 172,
    TOKEN_IMPORT       = 173,
    TOKEN_EXTERN       = 174,
    TOKEN_USE          = 175,
    TOKEN_NAMESPACE    = 176,
    TOKEN_DEFER        = 160,
    TOKEN_TRY          = 240,
    TOKEN_CATCH        = 241,
    TOKEN_THROW        = 242,
    TOKEN_INTERFACE    = 243,
    TOKEN_NEWTYPE      = 244,
    TOKEN_ENUMFLAGS    = 245,
    TOKEN_DEFAULT      = 246,
    TOKEN_OPERATOR     = 247,
    TOKEN_EXTEND       = 248,
    TOKEN_EVAL         = 249,
    TOKEN_THEN         = 239, // if c then a else b
    TOKEN_INSERTCODE   = 238, // insertcode eval f();

    TOKEN_STRUCT  = 180,
    TOKEN_ENUM    = 181,
    TOKEN_ANY     = 182,
    TOKEN_STRING  = 183,
    TOKEN_METHOD  = 184,

    // Primitive kinds
    // @Important!!! - Order should follow PrimitiveKind order
    TOKEN_TYPE_UINT = 185,
    TOKEN_TYPE_U8,
    TOKEN_TYPE_U16,
    TOKEN_TYPE_U32,
    TOKEN_TYPE_U64,
    TOKEN_TYPE_INT,
    TOKEN_TYPE_I8,
    TOKEN_TYPE_I16,
    TOKEN_TYPE_I32,
    TOKEN_TYPE_I64,
    TOKEN_TYPE_FLOAT,
    TOKEN_TYPE_F32,
    TOKEN_TYPE_F64,
    TOKEN_TYPE_CHAR, 
    TOKEN_TYPE_BOOL, 
    TOKEN_TYPE_VOID, // @Important!!! - void must be the final type token
    
    TOKEN_END = 254
} TokenType;

typedef enum ValueFlags {
    VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER = 1 << 0,
    VALUE_IS_CHARACTER                         = 1 << 1, // An integer written as a character e.g 'a'. Without a wanted type it is a char
} ValueFlags;

typedef struct As_value {
    ValueFlags flags;
    union {
        bool               boolean;
        long long          integer;
        double             floating;
        struct { 
            char *data; 
            int length; 
        } string;
        struct { 
            char *name; 
            int length; 
            AstIdentifier *resolved_identifier;
        } identifier;
    } value;
} As_value;

typedef struct Line {
    char *str;
    int start_idx;
    int end_idx;
} Line;

typedef struct Pos {
    int input_idx;
    int line;
    int col;
} Pos;

typedef struct Token {
    TokenType type;

    As_value as_value;

    Pos start;
    Pos end;
} Token;

typedef struct Lexer {
    char *file_text;
    char *file_path;

    DynamicArray tokens; // of Token

    Arena identifier_names;

    int char_idx;
    int line_number;
    int col;

    bool had_errors; // Characters were skipped
} Lexer;

typedef struct KeywordMatch {
    int       length;
    TokenType token;
    bool      matched;
} KeywordMatch;


Lexer lexer_init();
bool lex_file(Lexer *lexer);
void eat_character(Lexer *lexer);
void eat_characters(Lexer *lexer, int chars_to_eat);
char peek_char(Lexer *lexer, int lookahead);
char peek_next_char(Lexer *lexer);
void push_token(Lexer *lexer, Token token);
Pos get_current_position(Lexer *lexer);
char *token_type_to_str(TokenType token_type);
void make_keyword(Lexer *lexer, TokenType kw_type, Pos start);
void make_literal_here(Lexer *lexer, TokenType token_type, Pos start);
void make_literal(Lexer *lexer, TokenType token_type, Pos pos_start, Pos pos_end);
void make_identifier(Lexer *lexer, Pos start);
void make_single_character_token(Lexer *lexer, TokenType token_type);
void make_token(Lexer *lexer, TokenType token_type, Pos start);
KeywordMatch match_keyword(Lexer *lexer);
bool ends_literal(char c);
bool starts_identifier(char c);
bool proceeds_identifier(char c);
bool is_single_character_token(char c);
TokenType is_double_character_token(Lexer *lexer);
TokenType is_triple_character_token(Lexer *lexer);
bool is_binary_operator(TokenType op);
bool is_unary_operator(TokenType op);
bool is_digit(char c);
char *text_bold(char *text);
void report_error_here(Lexer *lexer, const char *message, ...);
// Every error, warning, note and hint that is reported, in order. A note or a hint belongs to the error or warning before it.
// The compiler prints them as they are reported, and 'saad check --json' writes them as data, e.g for an editor
typedef struct Diagnostic {
    const char *label;     // LABEL_ERROR, LABEL_WARNING, LABEL_NOTE or LABEL_HINT
    char       *file_path;
    Pos         start;     // line and col count from 1. A line of -1 means there is no position
    Pos         end;
    char       *message;
} Diagnostic;

typedef struct Diagnostics {
    int  muted;  // While above 0, nothing is reported, e.g when a generic is parsed again, as it was reported the first time
    bool        print;     // Print them as they are reported (the default)
    Diagnostic *items;
    int         count;
    int         capacity;
} Diagnostics;

extern Diagnostics diagnostics;

// While a file is parsed on a thread of its own, its diagnostics are kept in a list of that thread instead of being
// reported. The main thread reports them afterwards, in the order of the files, so the output is the same as when the
// files are parsed one after the other (see parse_all_files in compiler.c)
typedef struct DeferredDiagnostic {
    char       *file_path;
    char       *file_text;
    const char *label;
    Pos         start;
    Pos         end;
    char       *message;
} DeferredDiagnostic;

typedef struct DeferredDiagnostics {
    DeferredDiagnostic *items;
    int                 count;
    int                 capacity;
} DeferredDiagnostics;

extern _Thread_local DeferredDiagnostics *deferred_diagnostics;   // NULL: report right away
void report_diagnostic(char *file_path, char *file_text, const char *label, Pos start, Pos end, const char *message);

void report_error_helper(char *file_path, char *file_text, const char* label, Pos start, Pos end, const char *template, va_list args);
Line get_line(char *input_str, int line_num);
void free_line(Line line);
const char *label_color(const char *label);

#endif
