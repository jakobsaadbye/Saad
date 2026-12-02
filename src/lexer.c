#include <ctype.h>
#include "lexer.h"

#define DYNAMIC_ARRAY_IMPLEMENTATION
#include "lib/dynamic_array.h"
#define ARENA_IMPLEMENTATION
#include "lib/arena.h"
#define FILE_IMPLEMENTATION
#include "lib/file.h"

#include <stdarg.h>

const char *LABEL_ERROR   = COLOR_RED     "error"   COLOR_RESET;
const char *LABEL_WARNING = COLOR_MAGENTA "warning" COLOR_RESET;
const char *LABEL_HINT    = COLOR_GREEN   "hint"    COLOR_RESET;
const char *LABEL_NOTE    = COLOR_ICE     "note"    COLOR_RESET;

Lexer lexer_init() {
    Lexer lexer = {0};

    // These two fields are set on a per file basis
    lexer.file_text = NULL;
    lexer.file_path = NULL;

    lexer.tokens = da_init(4096, sizeof(Token));
    lexer.identifier_names = arena_init(4096);

    lexer.char_idx    = 0;
    lexer.col         = 1;
    lexer.line_number = 1;

    return lexer;
}

char *token_type_to_str(TokenType token_type) {
    if (token_type >= 0 && token_type <= 127) {
        char *name_str = (char *)(malloc(8));
        sprintf(name_str, "%c", (char)(token_type));
        return name_str;
    }
    switch (token_type) {
        case TOKEN_NONE:                  return "NONE";
        case TOKEN_LITERAL_INTEGER:       return "INTEGER";
        case TOKEN_LITERAL_FLOAT:         return "FLOAT";
        case TOKEN_LITERAL_STRING:        return "STRING";
        case TOKEN_LITERAL_IDENTIFIER:    return "IDENTIFIER";
        case TOKEN_LITERAL_BOOLEAN:       return "BOOLEAN";
        case TOKEN_LITERAL_FALSE:         return "false";
        case TOKEN_LITERAL_TRUE:          return "true";
        case TOKEN_LITERAL_NULL:          return "NULL";
        case TOKEN_BITWISE_SHIFT_LEFT:    return "<<";
        case TOKEN_BITWISE_SHIFT_RIGHT:   return ">>";
        case TOKEN_DOUBLE_COLON:          return "::";
        case TOKEN_COLON_EQUAL:           return ":=";
        case TOKEN_RIGHT_ARROW:           return "->";
        case TOKEN_DOUBLE_DOT:            return "..";
        case TOKEN_DOUBLE_QUESTION:       return "??";
        case TOKEN_QUESTION_DOT:          return "?.";
        case TOKEN_TRIPLE_DOT:            return "...";
        case TOKEN_IN:                    return "in";
        case TOKEN_LOGICAL_OR:            return "||";
        case TOKEN_LOGICAL_AND:           return "&&";
        case TOKEN_LESS_EQUAL:            return "<=";
        case TOKEN_GREATER_EQUAL:         return ">=";
        case TOKEN_DOUBLE_EQUAL:          return "==";
        case TOKEN_NOT_EQUAL:             return "!=";
        case TOKEN_PLUS_EQUAL:            return "+=";
        case TOKEN_MINUS_EQUAL:           return "-=";
        case TOKEN_TIMES_EQUAL:           return "*=";
        case TOKEN_DIVIDE_EQUAL:          return "/=";
        case TOKEN_MODULO_EQUAL:          return "%=";
        case TOKEN_XOR_EQUAL:             return "^=";
        case TOKEN_OR_EQUAL:              return "|=";
        case TOKEN_AND_EQUAL:             return "&=";
        case TOKEN_SHIFT_LEFT_EQUAL:      return "<<=";
        case TOKEN_SHIFT_RIGHT_EQUAL:     return ">>=";
        case TOKEN_ASSERT:                return "assert";
        case TOKEN_TYPEOF:                return "typeof";
        case TOKEN_SIZEOF:                return "sizeof";
        case TOKEN_AS:                    return "as";
        case TOKEN_RETURN:                return "return";
        case TOKEN_BREAK:                 return "break";
        case TOKEN_CONTINUE:              return "continue";
        case TOKEN_FOR:                   return "for";
        case TOKEN_WHILE:                 return "while";
        case TOKEN_IF:                    return "if";
        case TOKEN_ELSE:                  return "else";
        case TOKEN_NEW:                   return "new";
        case TOKEN_DEFER:                 return "defer";
        case TOKEN_TRY:                   return "try";
        case TOKEN_CATCH:                 return "catch";
        case TOKEN_THROW:                 return "throw";
        case TOKEN_IMPORT:                return "import";
        case TOKEN_USE:                   return "use";
        case TOKEN_NAMESPACE:             return "namespace";
        case TOKEN_EXTERN:                return "extern";
        case TOKEN_TYPE_UINT:             return "TYPE_UINT";
        case TOKEN_TYPE_U8:               return "TYPE_U8";
        case TOKEN_TYPE_U16:              return "TYPE_U16";
        case TOKEN_TYPE_U32:              return "TYPE_U32";
        case TOKEN_TYPE_U64:              return "TYPE_U64";
        case TOKEN_TYPE_INT:              return "TYPE_INT";
        case TOKEN_TYPE_I8:               return "TYPE_I8";
        case TOKEN_TYPE_I16:              return "TYPE_I16";
        case TOKEN_TYPE_I32:              return "TYPE_I32";
        case TOKEN_TYPE_I64:              return "TYPE_I64";
        case TOKEN_TYPE_FLOAT:            return "TYPE_FLOAT";
        case TOKEN_TYPE_F32:              return "TYPE_F32";
        case TOKEN_TYPE_F64:              return "TYPE_F64";
        case TOKEN_TYPE_CHAR:             return "TYPE_CHAR";
        case TOKEN_TYPE_BOOL:             return "TYPE_BOOL";
        case TOKEN_ANY:                   return "TYPE_ANY";
        case TOKEN_STRING:                return "TYPE_STRING";
        case TOKEN_TYPE_VOID:             return "TYPE_VOID";
        case TOKEN_STRUCT:                return "TYPE_STRUCT";
        case TOKEN_ENUM:                  return "TYPE_ENUM";
        case TOKEN_METHOD:                return "method";
        case TOKEN_SWITCH:                return "switch";
        case TOKEN_CASE:                  return "case";
        case TOKEN_UNION:                 return "union";
        case TOKEN_INTERFACE:             return "interface";
        case TOKEN_NEWTYPE:               return "newtype";
        case TOKEN_ENUMFLAGS:             return "enumflags";
        case TOKEN_DEFAULT:               return "default";
        case TOKEN_OPERATOR:              return "operator";
        case TOKEN_FAT_ARROW:             return "=>";
        case TOKEN_END:                   return "END";
    }

    printf("%s:%d: compiler-error: Unknown token type '%d'\n", __FILE__, __LINE__, token_type);
    return NULL;
}

bool lex_file(Lexer *lexer) {
    lexer->char_idx    = 0;
    lexer->col         = 1;
    lexer->line_number = 1;
    lexer->had_errors  = false;

    while (peek_next_char(lexer) != '\0') {
        
        char c = peek_next_char(lexer);

        if (c == ' ' || c == '\t') {
            eat_character(lexer);
            continue;
        }

        if (c == '\n') {
            eat_character(lexer); // Counts the line
            continue;
        }

        if (c == '/') { // Single line comments
            char next = peek_char(lexer, 1);
            if (next == '/') {
                eat_character(lexer);
                eat_character(lexer);
                next = peek_next_char(lexer);
                while (true) {
                    if (next == '\n') break;
                    if (next == '\0') break;
                    eat_character(lexer);
                    next = peek_next_char(lexer);
                }
                continue;
            }
        }

        // 0xff, 0b1010 and 0o17, with '_' between digits, e.g 0xdead_beef
        if (c == '0' && strchr("xXbBoO", peek_char(lexer, 1)) && peek_char(lexer, 1) != '\0') {
            Pos pos_start = get_current_position(lexer);
            char prefix = (char)tolower((unsigned char)peek_char(lexer, 1));
            int  base   = prefix == 'x' ? 16 : prefix == 'b' ? 2 : 8;
            eat_characters(lexer, 2);
            unsigned long long value = 0;
            bool overflow = false, bad_digit = false;
            int  digits = 0;
            while (true) {
                char d = peek_next_char(lexer);
                if (d == '_') { eat_character(lexer); continue; }
                int digit = -1;
                if (isdigit((unsigned char)d)) digit = d - '0';
                else if (isalpha((unsigned char)d)) digit = tolower((unsigned char)d) - 'a' + 10;
                else break;
                if (digit >= base) bad_digit = true;
                if (value > (~0ULL - (unsigned long long)digit) / (unsigned long long)base) overflow = true;
                value = value * base + (digit >= 0 ? digit : 0);
                digits++;
                eat_character(lexer);
            }
            const char *name = base == 16 ? "hex" : base == 2 ? "binary" : "octal";
            if (digits == 0) {
                report_error_here(lexer, "Syntax Error: A %s number needs digits after 0%c, e.g %s", name, prefix, base == 16 ? "0xff" : base == 2 ? "0b1010" : "0o17");
                lexer->had_errors = true;
            } else if (bad_digit) {
                report_error_here(lexer, "Syntax Error: A %s number has only the digits %s", name, base == 16 ? "0-9 and a-f" : base == 2 ? "0 and 1" : "0-7");
                lexer->had_errors = true;
            } else if (overflow) {
                report_error_here(lexer, "Syntax Error: The number is bigger than 64 bits");
                lexer->had_errors = true;
            }

            Token token = {0};
            token.type  = TOKEN_LITERAL_INTEGER;
            token.start = pos_start;
            token.end   = get_current_position(lexer);
            token.as_value.value.integer = (long long)value;
            if (value > S64_MAX) token.as_value.flags |= VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER;
            push_token(lexer, token);
            continue;
        }

        if (is_digit(c)) {
            Pos pos_start = get_current_position(lexer);
            eat_character(lexer);
            char next = peek_next_char(lexer);
            while (is_digit(next) || (next == '_' && is_digit(peek_char(lexer, 1)))) {
                eat_character(lexer);
                next = peek_next_char(lexer);
            }

            if (next == '.' && peek_char(lexer, 1) == '.') {
                // Early stop as the next is a range expr
                make_literal_here(lexer, TOKEN_LITERAL_INTEGER, pos_start);
                continue;
            }

            if (next == '.') {
                eat_character(lexer);
                next = peek_next_char(lexer);

                while (is_digit(next) || (next == '_' && is_digit(peek_char(lexer, 1)))) {
                    eat_character(lexer);
                    next = peek_next_char(lexer);
                }

                make_literal_here(lexer, TOKEN_LITERAL_FLOAT, pos_start);
            } else {
                make_literal_here(lexer, TOKEN_LITERAL_INTEGER, pos_start);
            }

            continue;
        }

        // A character e.g 'a', '\n' or '\''. It is the number of the byte
        if (c == '\'') {
            Pos pos_start = get_current_position(lexer);
            eat_character(lexer);
            int value = -1;
            char ch = peek_next_char(lexer);
            if (ch == '\\') {
                eat_character(lexer);
                char escape = peek_next_char(lexer);
                switch (escape) {
                case 'n':  value = '\n'; break;
                case 't':  value = '\t'; break;
                case 'r':  value = '\r'; break;
                case '0':  value = 0;    break;
                case '\\': value = '\\'; break;
                case '\'': value = '\''; break;
                case '"':  value = '"';  break;
                case 'x': {
                    int digits = 0, number = 0;
                    while (digits < 2 && isxdigit((unsigned char)peek_char(lexer, 1 + digits))) {
                        char d = peek_char(lexer, 1 + digits);
                        number = number * 16 + (isdigit((unsigned char)d) ? d - '0' : (tolower((unsigned char)d) - 'a' + 10));
                        digits++;
                    }
                    if (digits == 2) {
                        eat_characters(lexer, 2);
                        value = number;
                    }
                    break;
                }
                default: break;
                }
                if (value < 0) {
                    report_error_here(lexer, "Syntax Error: Unknown escape in a character. The escapes are \\n \\t \\r \\0 \\\\ \\' \\\" and \\x with two hex digits");
                    lexer->had_errors = true;
                    value = 0;
                }
                if (peek_next_char(lexer) != '\0') eat_character(lexer);
            } else if (ch == '\'' || ch == '\n' || ch == '\0') {
                report_error_here(lexer, "Syntax Error: A character needs one character between its quotes, e.g 'a'");
                lexer->had_errors = true;
                value = 0;
            } else if ((unsigned char)ch >= 0x80) {
                report_error_here(lexer, "Syntax Error: A character is one byte, and this one takes more. Use a string, e.g \"ø\"");
                lexer->had_errors = true;
                value = 0;
                while ((unsigned char)peek_next_char(lexer) >= 0x80) eat_character(lexer);
            } else {
                value = (unsigned char) ch;
                eat_character(lexer);
            }
            if (peek_next_char(lexer) == '\'') {
                eat_character(lexer);
            } else {
                // More characters before a ' on the same line, e.g 'ab', are taken in, so the rest of the line is fine
                int ahead = 0;
                while (peek_char(lexer, ahead) != '\0' && peek_char(lexer, ahead) != '\n' && peek_char(lexer, ahead) != '\'') ahead++;
                if (peek_char(lexer, ahead) == '\'') {
                    report_error_here(lexer, "Syntax Error: A character is one character between quotes. Use a string for more, e.g \"ab\"");
                    eat_characters(lexer, ahead + 1);
                } else {
                    report_error_here(lexer, "Syntax Error: Expected a ' to end the character");
                }
                lexer->had_errors = true;
            }

            Pos pos_end = get_current_position(lexer);
            Token token = {0};
            token.type  = TOKEN_LITERAL_INTEGER;
            token.start = pos_start;
            token.end   = pos_end;
            token.as_value.value.integer = value;
            token.as_value.flags = VALUE_IS_CHARACTER;
            push_token(lexer, token);
            continue;
        }

        if (c == '"') {
            Pos pos_start = get_current_position(lexer);
            eat_character(lexer);
            char next = peek_next_char(lexer);

            while (next != '"' && next != '\0') {
                // An escape e.g \" or \\ doesn't end the string
                if (next == '\\' && peek_char(lexer, 1) != '\0') eat_character(lexer);
                eat_character(lexer);
                next = peek_next_char(lexer);
            }
            if (next == '\0') {
                // The file ended in the string. The string goes to the end, so nothing is read after the text
                report_error_here(lexer, "Syntax Error: This string has no '\"' at its end");
                lexer->had_errors = true;
            } else {
                eat_character(lexer);
            }

            make_literal_here(lexer, TOKEN_LITERAL_STRING, pos_start);
            continue;
        }

        {
            // Keywords
            Pos pos_start = get_current_position(lexer);
            KeywordMatch keyword = match_keyword(lexer);

            // A word right after a '.' is a name, also when it is a keyword e.g TypeKind.int or .struct. So is a word that
            // is declared, right before a '::', ':' or ':=', e.g the 'string :: struct' of c.string, a member 'method: string;'
            // of a struct, or 'Request{method: "GET"}'. Not true, false and null, which can be the keys of a map literal
            bool after_dot = lexer->tokens.count > 0 && ((Token *)lexer->tokens.items)[lexer->tokens.count - 1].type == '.';
            bool declared  = false;
            if (keyword.matched && keyword.token != TOKEN_LITERAL_TRUE && keyword.token != TOKEN_LITERAL_FALSE && keyword.token != TOKEN_LITERAL_NULL) {
                int ahead = keyword.length;
                while (peek_char(lexer, ahead) == ' ' || peek_char(lexer, ahead) == '\t') ahead++;
                declared = peek_char(lexer, ahead) == ':';
            }
            if (keyword.matched && !after_dot && !declared) {
                eat_characters(lexer, keyword.length);

                if (keyword.token == TOKEN_LITERAL_TRUE || keyword.token == TOKEN_LITERAL_FALSE) {
                    make_literal_here(lexer, keyword.token, pos_start);
                } else {
                    make_keyword(lexer, keyword.token, pos_start);
                }
                continue;
            }
        }

        if (starts_identifier(c)) {
            Pos pos_start = get_current_position(lexer);
            eat_character(lexer);

            char next = peek_next_char(lexer);
            while (proceeds_identifier(next)) {
                eat_character(lexer);
                next = peek_next_char(lexer);
            }

            make_identifier(lexer, pos_start);

            continue;
        }

        {
            // Triple character tokens
            TokenType token = is_triple_character_token(lexer);
            if (token) {
                Pos start = get_current_position(lexer);
                eat_characters(lexer, 3);
                make_token(lexer, token, start);
                continue;
            }
        }

        {
            // Double character tokens
            TokenType token = is_double_character_token(lexer);
            if (token) {
                Pos start = get_current_position(lexer);
                eat_characters(lexer, 2);
                make_token(lexer, token, start);
                continue;
            }
        }

        if (is_single_character_token(c)) {
            eat_character(lexer);
            make_single_character_token(lexer, (TokenType)(c));
            continue;
        }

        // The character is skipped, so the rest of the file is still read. A character of UTF-8 is all of its bytes
        int length = 1;
        unsigned char lead = (unsigned char) c;
        if      (lead >= 0xF0) length = 4;
        else if (lead >= 0xE0) length = 3;
        else if (lead >= 0xC0) length = 2;
        char text[8] = {0};
        for (int i = 0; i < length && peek_char(lexer, i) != '\0'; i++) text[i] = peek_char(lexer, i);
        if (lead >= 0x80) {
            report_error_here(lexer, "Syntax Error: Unknown character '%s'. Names can only have the letters a-z and A-Z, digits and '_'", text);
        } else {
            report_error_here(lexer, "Syntax Error: Unknown character '%s' (%d)", text, (int) c);
        }
        for (int i = 0; i < length && peek_next_char(lexer) != '\0'; i++) eat_character(lexer);
        lexer->had_errors = true;
    }

    Pos here = get_current_position(lexer);
    push_token(lexer, (Token){.type = TOKEN_END, .start = here, .end = here});
    return true;
}

Pos get_current_position(Lexer *lexer) {
    return (Pos) {
        .input_idx = lexer->char_idx,
        .line      = lexer->line_number,
        .col       = lexer->col
    };
}

void make_keyword(Lexer *lexer, TokenType kw_type, Pos start) {
    Token token = {0};
    token.type  = kw_type;
    token.start = start;
    token.end   = get_current_position(lexer);

    push_token(lexer, token);
}

KeywordMatch match_keyword(Lexer *lexer) {
    int i = 0;
    while (true) {
        // A keyword ends where an identifier would, e.g 'int>' in List<int> is the keyword 'int' followed by '>'
        char c = peek_char(lexer, i);
        if (!starts_identifier(c) && !is_digit(c)) break;

        i++;
    }
    
    int keyword_start = lexer->char_idx;
    int keyword_len   = i;

    // Compared in place, as most words are names: each length has its own keywords, so the first letter and then the
    // bytes decide it without a copy of the word
    char *src   = &lexer->file_text[keyword_start];

    TokenType token = TOKEN_NONE;
    if (keyword_len == 2) {
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "if", 2) == 0) token = TOKEN_IF;
        if (token == TOKEN_NONE && src[0] == 'a' && memcmp(src, "as", 2) == 0) token = TOKEN_AS;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "in", 2) == 0) token = TOKEN_IN;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "u8", 2) == 0) token = TOKEN_TYPE_U8;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "i8", 2) == 0) token = TOKEN_TYPE_I8;
    }
    if (keyword_len == 3) {
        if (token == TOKEN_NONE && src[0] == 't' && memcmp(src, "try", 3) == 0) token = TOKEN_TRY;
        if (token == TOKEN_NONE && src[0] == 'n' && memcmp(src, "new", 3) == 0) token = TOKEN_NEW;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "use", 3) == 0) token = TOKEN_USE;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "int", 3) == 0) token = TOKEN_TYPE_INT;
        if (token == TOKEN_NONE && src[0] == 'f' && memcmp(src, "for", 3) == 0) token = TOKEN_FOR;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "u16", 3) == 0) token = TOKEN_TYPE_U16;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "u32", 3) == 0) token = TOKEN_TYPE_U32;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "u64", 3) == 0) token = TOKEN_TYPE_U64;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "i16", 3) == 0) token = TOKEN_TYPE_I16;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "i32", 3) == 0) token = TOKEN_TYPE_I32;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "i64", 3) == 0) token = TOKEN_TYPE_I64;
        if (token == TOKEN_NONE && src[0] == 'f' && memcmp(src, "f32", 3) == 0) token = TOKEN_TYPE_F32;
        if (token == TOKEN_NONE && src[0] == 'f' && memcmp(src, "f64", 3) == 0) token = TOKEN_TYPE_F64;
        if (token == TOKEN_NONE && src[0] == 'a' && memcmp(src, "any", 3) == 0) token = TOKEN_ANY;
    }
    if (keyword_len == 4) {
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "uint", 4) == 0) token = TOKEN_TYPE_UINT;
        if (token == TOKEN_NONE && src[0] == 'n' && memcmp(src, "null", 4) == 0) token = TOKEN_LITERAL_NULL;
        if (token == TOKEN_NONE && src[0] == 'c' && memcmp(src, "char", 4) == 0) token = TOKEN_TYPE_CHAR;
        if (token == TOKEN_NONE && src[0] == 'b' && memcmp(src, "bool", 4) == 0) token = TOKEN_TYPE_BOOL;
        if (token == TOKEN_NONE && src[0] == 'v' && memcmp(src, "void", 4) == 0) token = TOKEN_TYPE_VOID;
        if (token == TOKEN_NONE && src[0] == 't' && memcmp(src, "true", 4) == 0) token = TOKEN_LITERAL_TRUE;
        if (token == TOKEN_NONE && src[0] == 'c' && memcmp(src, "case", 4) == 0) token = TOKEN_CASE;
        if (token == TOKEN_NONE && src[0] == 'e' && memcmp(src, "else", 4) == 0) token = TOKEN_ELSE;
        if (token == TOKEN_NONE && src[0] == 'e' && memcmp(src, "enum", 4) == 0) token = TOKEN_ENUM;
    }
    if (keyword_len == 5) {
        if (token == TOKEN_NONE && src[0] == 'c' && memcmp(src, "catch", 5) == 0) token = TOKEN_CATCH;
        if (token == TOKEN_NONE && src[0] == 't' && memcmp(src, "throw", 5) == 0) token = TOKEN_THROW;
        if (token == TOKEN_NONE && src[0] == 'd' && memcmp(src, "defer", 5) == 0) token = TOKEN_DEFER;
        if (token == TOKEN_NONE && src[0] == 'f' && memcmp(src, "float", 5) == 0) token = TOKEN_TYPE_FLOAT;
        if (token == TOKEN_NONE && src[0] == 'f' && memcmp(src, "false", 5) == 0) token = TOKEN_LITERAL_FALSE;
        if (token == TOKEN_NONE && src[0] == 'b' && memcmp(src, "break", 5) == 0) token = TOKEN_BREAK;
        if (token == TOKEN_NONE && src[0] == 'w' && memcmp(src, "while", 5) == 0) token = TOKEN_WHILE;
        if (token == TOKEN_NONE && src[0] == 'u' && memcmp(src, "union", 5) == 0) token = TOKEN_UNION;
    }
    if (keyword_len == 6) {
        if (token == TOKEN_NONE && src[0] == 's' && memcmp(src, "struct", 6) == 0) token = TOKEN_STRUCT;
        if (token == TOKEN_NONE && src[0] == 'm' && memcmp(src, "method", 6) == 0) token = TOKEN_METHOD;
        if (token == TOKEN_NONE && src[0] == 's' && memcmp(src, "switch", 6) == 0) token = TOKEN_SWITCH;
        if (token == TOKEN_NONE && src[0] == 's' && memcmp(src, "string", 6) == 0) token = TOKEN_STRING;
        if (token == TOKEN_NONE && src[0] == 'r' && memcmp(src, "return", 6) == 0) token = TOKEN_RETURN;
        if (token == TOKEN_NONE && src[0] == 'a' && memcmp(src, "assert", 6) == 0) token = TOKEN_ASSERT;
        if (token == TOKEN_NONE && src[0] == 't' && memcmp(src, "typeof", 6) == 0) token = TOKEN_TYPEOF;
        if (token == TOKEN_NONE && src[0] == 's' && memcmp(src, "sizeof", 6) == 0) token = TOKEN_SIZEOF;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "import", 6) == 0) token = TOKEN_IMPORT;
        if (token == TOKEN_NONE && src[0] == 'e' && memcmp(src, "extern", 6) == 0) token = TOKEN_EXTERN;
    }
    if (keyword_len == 7) {
        if (token == TOKEN_NONE && src[0] == 'n' && memcmp(src, "newtype", 7) == 0) token = TOKEN_NEWTYPE;
        if (token == TOKEN_NONE && src[0] == 'd' && memcmp(src, "default", 7) == 0) token = TOKEN_DEFAULT;
    }
    if (keyword_len == 8) {
        if (token == TOKEN_NONE && src[0] == 'c' && memcmp(src, "continue", 8) == 0) token = TOKEN_CONTINUE;
        if (token == TOKEN_NONE && src[0] == 'o' && memcmp(src, "operator", 8) == 0) token = TOKEN_OPERATOR;
    }
    if (keyword_len == 9) {
        if (token == TOKEN_NONE && src[0] == 'n' && memcmp(src, "namespace", 9) == 0) token = TOKEN_NAMESPACE;
        if (token == TOKEN_NONE && src[0] == 'i' && memcmp(src, "interface", 9) == 0) token = TOKEN_INTERFACE;
        if (token == TOKEN_NONE && src[0] == 'e' && memcmp(src, "enumflags", 9) == 0) token = TOKEN_ENUMFLAGS;
    }

    if (token == TOKEN_NONE) {
        return (KeywordMatch){.matched = false};
    } else {
        return (KeywordMatch){.token = token, .length = keyword_len, .matched = true};
    }
}

void make_identifier(Lexer *lexer, Pos pos_start) {
    Pos pos_end = get_current_position(lexer);

    // The name, zero terminated, in the arena of the names
    int   ident_length = pos_end.input_idx - pos_start.input_idx;
    char *ident_name   = (char *)(arena_allocate(&lexer->identifier_names, ident_length + 1));
    memcpy(ident_name, &lexer->file_text[pos_start.input_idx], ident_length);
    ident_name[ident_length] = '\0';

    Token token = {0};
    token.type  = TOKEN_LITERAL_IDENTIFIER;
    token.as_value = (As_value) {
        .flags = 0,
        .value = {
            .identifier = { .name = ident_name, .length = ident_length }
        }
    };
    token.start = pos_start;
    token.end = pos_end;

    push_token(lexer, token);
}

void make_token(Lexer *lexer, TokenType token_type, Pos pos_start) {
    Token token = {0};
    token.type  = token_type;
    token.start = pos_start;
    token.end   = get_current_position(lexer);

    push_token(lexer, token);
}

void make_single_character_token(Lexer *lexer, TokenType token_type) {
    
    Pos start        = get_current_position(lexer);
    start.col       -= 1;
    start.input_idx -= 1;

    make_token(lexer, token_type, start);
}

void push_token(Lexer *lexer, Token token) {
    da_append(&lexer->tokens, token);
}

void make_literal_here(Lexer *lexer, TokenType token_type, Pos pos_start) {
    Pos pos_end = get_current_position(lexer);
    make_literal(lexer, token_type, pos_start, pos_end);
}

void make_literal(Lexer *lexer, TokenType token_type, Pos pos_start, Pos pos_end) {
    Token result = {0};
    result.start = pos_start;
    result.end   = pos_end;

    switch(token_type) {
    case TOKEN_LITERAL_INTEGER: {
        const char *src = &lexer->file_text[pos_start.input_idx];
        int len = pos_end.input_idx - pos_start.input_idx;
        char *val_str = calloc(len + 1, 1); // Literals can be longer than any fixed buffer
        int kept = 0;
        for (int i = 0; i < len; i++) if (src[i] != '_') val_str[kept++] = src[i]; // 1_000_000
        unsigned long long val = strtoull(val_str, NULL, 10); // 010 is ten, not an octal 8 like in C
        free(val_str);

        result.type = token_type;
        if (val > S64_MAX) {
            result.as_value.flags |= VALUE_IS_BIGGER_THAN_SIGNED_64_BIT_INTEGER;
        }

        result.as_value.value.integer = (long long)(val);
        
        break;
    }
    case TOKEN_LITERAL_FLOAT : {
        const char *src = &lexer->file_text[pos_start.input_idx];
        int len = pos_end.input_idx - pos_start.input_idx;
        char *val_str = calloc(len + 1, 1); // Literals can be longer than any fixed buffer
        int kept = 0;
        for (int i = 0; i < len; i++) if (src[i] != '_') val_str[kept++] = src[i];
        double val = atof(val_str);
        free(val_str);

        result.type = token_type;
        result.as_value.value.floating = val;

        break;
    }
    case TOKEN_LITERAL_STRING: {
        // For the token start and end position we save it including the quotes,
        // but don't include them for the value of the string.
        const char *src = &lexer->file_text[pos_start.input_idx + 1];
        int str_len = pos_end.input_idx - pos_start.input_idx - 2;
        bool closed = pos_end.input_idx - pos_start.input_idx >= 2 && lexer->file_text[pos_end.input_idx - 1] == '"';
        if (!closed) str_len = pos_end.input_idx - pos_start.input_idx - 1; // A string that the file ended in has no closing quote
        if (str_len < 0) str_len = 0;
        char *buffer = (char *)(malloc(str_len + 1));
        memset(buffer, '\0', str_len + 1);
        memcpy(buffer, src, str_len);

        result.type = token_type;
        result.as_value = (As_value) {
            .flags = 0,
            .value = {
                .string = {.data = buffer, .length = str_len}  
            }
        };

        break;
    }
    case TOKEN_LITERAL_TRUE:
    case TOKEN_LITERAL_FALSE: {
        result.type = TOKEN_LITERAL_BOOLEAN;
        result.as_value.value.boolean = token_type == TOKEN_LITERAL_TRUE ? true : false;

        break;
    }
    default:
        printf("Error: Invalid token type with id '%d' \n", token_type);
        exit(1);
    }

    push_token(lexer, result);
}

void eat_characters(Lexer *lexer, int chars_to_eat) {
    for (int i = 0; i < chars_to_eat; i++) {
        eat_character(lexer);
    }
}

void eat_character(Lexer *lexer) {
    // A line break can also be inside a string or a comment
    if (lexer->file_text[lexer->char_idx] == '\n') {
        lexer->line_number += 1;
        lexer->col          = 1;
    } else {
        lexer->col++;
    }
    lexer->char_idx++;
}

char peek_char(Lexer *lexer, int lookahead) {
    // Never read past the terminating NUL (e.g looking 2 characters ahead from the last character of a file)
    for (int i = 0; i < lookahead; i++) {
        if (lexer->file_text[lexer->char_idx + i] == '\0') return '\0';
    }
    return lexer->file_text[lexer->char_idx + lookahead];
}

char peek_next_char(Lexer *lexer) {
    return peek_char(lexer, 0);
}

bool ends_literal(char c) {
    if (c == ',')  return true;
    if (c == ' ')  return true;
    if (c == ';')  return true;
    if (c == ')')  return true;
    if (c == ',')  return true;
    if (c == '-')  return true;
    if (c == '}')  return true;
    if (c == '\n')  return true;
    return false;
}

bool starts_identifier(char c) {
    if (c == '_') return true;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    return false;
}

bool proceeds_identifier(char c) {
    if (c == '_')             return true;
    if (c >= '0' && c <= '9') return true;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return true;
    return false;
}

bool is_unary_operator(TokenType op) {
    if (op == '!') return true;
    if (op == '-') return true;
    if (op == '&') return true;
    if (op == '*') return true;
    if (op == '~') return true;
    if (op == TOKEN_TRIPLE_DOT) return true;
    return false;
}

bool is_binary_operator(TokenType op) {
    if (op == '+') return true;
    if (op == '-') return true;
    if (op == '*') return true;
    if (op == '/') return true;
    if (op == '%') return true;
    
    if (op == '&') return true;
    if (op == '|') return true;
    if (op == '^') return true;
    if (op == TOKEN_BITWISE_SHIFT_LEFT)  return true;
    if (op == TOKEN_BITWISE_SHIFT_RIGHT) return true;

    if (op == '<')                 return true;
    if (op == '>')                 return true;
    if (op == TOKEN_LOGICAL_OR)    return true;
    if (op == TOKEN_LOGICAL_AND)   return true;
    if (op == TOKEN_LESS_EQUAL)    return true;
    if (op == TOKEN_GREATER_EQUAL) return true;
    if (op == TOKEN_DOUBLE_EQUAL)  return true;
    if (op == TOKEN_NOT_EQUAL)     return true;

    if (op == TOKEN_DOUBLE_QUESTION) return true;
    if (op == TOKEN_QUESTION_DOT)    return true;

    if (op == '.') return true;
    if (op == '[') return true;
    if (op == '(') return true;

    return false;
}

TokenType is_triple_character_token(Lexer *lexer) {
    char c1 = peek_next_char(lexer);
    char c2 = peek_char(lexer, 1);
    char c3 = peek_char(lexer, 2);
    if (c1 == '.' && c2 == '.' && c3 == '.') return TOKEN_TRIPLE_DOT;
    if (c1 == '<' && c2 == '<' && c3 == '=') return TOKEN_SHIFT_LEFT_EQUAL;
    if (c1 == '>' && c2 == '>' && c3 == '=') return TOKEN_SHIFT_RIGHT_EQUAL;

    return (TokenType)(0);
}

TokenType is_double_character_token(Lexer *lexer) {
    char c    = peek_next_char(lexer);
    char next = peek_char(lexer, 1);
    if (c == '<' && next == '<') return TOKEN_BITWISE_SHIFT_LEFT;
    if (c == '>' && next == '>') return TOKEN_BITWISE_SHIFT_RIGHT;
    if (c == '&' && next == '&') return TOKEN_LOGICAL_AND;
    if (c == '&' && next == '&') return TOKEN_LOGICAL_AND;
    if (c == '|' && next == '|') return TOKEN_LOGICAL_OR;
    if (c == '<' && next == '=') return TOKEN_LESS_EQUAL;
    if (c == '>' && next == '=') return TOKEN_GREATER_EQUAL;
    if (c == '=' && next == '=') return TOKEN_DOUBLE_EQUAL;
    if (c == '!' && next == '=') return TOKEN_NOT_EQUAL;
    if (c == ':' && next == '=') return TOKEN_COLON_EQUAL;
    if (c == ':' && next == ':') return TOKEN_DOUBLE_COLON;
    if (c == '-' && next == '>') return TOKEN_RIGHT_ARROW;
    if (c == '=' && next == '>') return TOKEN_FAT_ARROW;
    if (c == '.' && next == '.') return TOKEN_DOUBLE_DOT;
    if (c == '?' && next == '?') return TOKEN_DOUBLE_QUESTION;
    if (c == '?' && next == '.') return TOKEN_QUESTION_DOT;
    if (c == '+' && next == '=') return TOKEN_PLUS_EQUAL;
    if (c == '-' && next == '=') return TOKEN_MINUS_EQUAL;
    if (c == '*' && next == '=') return TOKEN_TIMES_EQUAL;
    if (c == '/' && next == '=') return TOKEN_DIVIDE_EQUAL;
    if (c == '%' && next == '=') return TOKEN_MODULO_EQUAL;
    if (c == '^' && next == '=') return TOKEN_XOR_EQUAL;
    if (c == '|' && next == '=') return TOKEN_OR_EQUAL;
    if (c == '&' && next == '=') return TOKEN_AND_EQUAL;

    return (TokenType)(0);
}

bool is_single_character_token(char c) {
    if (c == '+') return true;
    if (c == '-') return true;
    if (c == '*') return true;
    if (c == '/') return true;
    if (c == '%') return true;
    if (c == '^') return true;
    if (c == '<') return true;
    if (c == '>') return true;
    if (c == '!') return true;
    if (c == '~') return true;
    if (c == '=') return true;
    if (c == ';') return true;
    if (c == '{') return true;
    if (c == '}') return true;
    if (c == '[') return true;
    if (c == ']') return true;
    if (c == '(') return true;
    if (c == ')') return true;
    if (c == '&') return true;
    if (c == '|') return true;
    if (c == ',') return true;
    if (c == ':') return true;
    if (c == '.') return true;
    if (c == '#') return true;
    if (c == '@') return true;
    if (c == '?') return true; // ?T
    return false;
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

char *text_bold(char *text) {
    int text_len = strlen(text);
    char *result = malloc(text_len + 16);
    assert(result);

    sprintf(result, COLOR_WHITE_BOLD"%s"COLOR_RESET, text);
    return result;
}

void report_error_here(Lexer *lexer, const char *message, ...) {
    va_list args;
    va_start(args, message);

    Pos here = get_current_position(lexer);
    report_error_helper(lexer->file_path, lexer->file_text, LABEL_ERROR, here, here, message, args);

    va_end(args);
}

Diagnostics diagnostics = { .print = true };

static void add_diagnostic(char *file_path, const char *label, Pos start, Pos end, const char *message) {
    if (diagnostics.count == diagnostics.capacity) {
        diagnostics.capacity = diagnostics.capacity == 0 ? 16 : diagnostics.capacity * 2;
        diagnostics.items    = realloc(diagnostics.items, diagnostics.capacity * sizeof(Diagnostic));
    }
    Diagnostic d = { label, file_path ? strdup(file_path) : NULL, start, end, strdup(message) };
    diagnostics.items[diagnostics.count++] = d;
}

#define MAX_ERROR_LEN 512
void report_error_helper(char *file_path, char *file_text, const char* label, Pos start, Pos end, const char *template, va_list args) {
    if (diagnostics.muted > 0) return;

    char message[MAX_ERROR_LEN];
    vsnprintf(message, MAX_ERROR_LEN, template, args);

    add_diagnostic(file_path, label, start, end, message);
    if (!diagnostics.print) return;
    
    if (start.line == -1) {
        // Skip reporting code line of location
        printf("\n" "%s " "%s" ": %s\n", file_path, label, message);
        return;
    }

    // Header
    printf("\n" "%s:%d:%d " "%s" ": %s\n", file_path, start.line, start.col, label, message);

    //
    // Code lines
    //
    int num_lines = (end.line - start.line) + 1;
    bool singleline = num_lines == 1;
    if (singleline) {
        Line line = get_line(file_text, start.line);
        // Clamp the segments to the line, e.g for a position at the end of the file
        int line_len  = line.end_idx - line.start_idx;
        int start_off = start.input_idx - line.start_idx;
        if (start_off < 0)        start_off = 0;
        if (start_off > line_len) start_off = line_len;
        int end_off = end.input_idx - line.start_idx;
        if (end_off < start_off) end_off = start_off;
        if (end_off > line_len)  end_off = line_len;

        char *start_segment = calloc(start_off + 1, 1);
        memcpy(start_segment, line.str, start_off);

        //  Highlight part
        int highlight_len = end_off - start_off;
        char *highlight_segment = calloc(highlight_len + 1, 1);
        memcpy(highlight_segment, &line.str[start_off], highlight_len);

        int end_segment_len = line_len - end_off;
        char *end_segment = calloc(end_segment_len + 1, 1);
        memcpy(end_segment, &line.str[end_off], end_segment_len);

        char line_num[10];
        sprintf(line_num, "  %d", start.line);
        printf("%s | %s" "%s" "%s" COLOR_RESET "%s \n", line_num, start_segment, label_color(label), highlight_segment, end_segment);

        // Underline
        for (size_t i = 0; i < strlen(line_num) + 1; i++) printf(" ");
        printf("| ");
        for (int i = 0; i < start.col - 1; i++) printf(" ");
        printf("%s^", label_color(label));
        for (int i = start.col; i < end.col - 1; i++) printf("~");
        printf(COLOR_RESET);
        printf("\n");

        free(start_segment);
        free(highlight_segment);
        free(end_segment);
        free_line(line);
    } else {
        for (int i = 0; i < num_lines; i++) {
            int line_num = start.line + i;
            Line line = get_line(file_text, line_num);
            int line_len = line.end_idx - line.start_idx;
            if (i == 0) {
                int off = start.col - 1;
                if (off < 0)        off = 0;
                if (off > line_len) off = line_len;
                char *start_segment = calloc(off + 1, 1);
                memcpy(start_segment, line.str, off);

                char *rest = &line.str[off];
                printf("  %d | %s" "%s" "%s" COLOR_RESET "\n", line_num, start_segment, label_color(label), rest);

                free(start_segment);
                free_line(line);
                continue;
            }
            if (i == num_lines - 1) {
                int off = end.col - 1;
                if (off < 0)        off = 0;
                if (off > line_len) off = line_len;
                char *end_segment = calloc(off + 1, 1);
                memcpy(end_segment, line.str, off);

                char *rest = &line.str[off];
                printf("  %d | " "%s" "%s" COLOR_RESET "%s" "\n", line_num, label_color(label), end_segment, rest);

                free(end_segment);
                free_line(line);
                continue;
            }

            printf("  %d | " "%s" "%s" COLOR_RESET "\n", line_num, label_color(label), line.str);

            free_line(line);
        }
    }
}

Line get_line(char *input_str, int line_num) {
    // Seek to the start of the line
    int start_idx = 0;
    int current_line = 1;
    char *c = input_str;
    while (current_line != line_num) {
        if (*c == '\n') current_line++;
        if (*c == '\0') break;
        c++;
        start_idx++;
    }

    // Seek for the end of the line
    int end_idx = start_idx;
    c = &input_str[start_idx];
    while ((*c != '\n') && (*c != '\0')) {
        c++;
        end_idx++;
    }

    int line_len = end_idx - start_idx;
    char *line   = (char *)(malloc(line_len + 1));
    memset(line, '\0', line_len + 1);
    memcpy(line, &input_str[start_idx], line_len);

    return (Line) {
        .str       = line,
        .start_idx = start_idx,
        .end_idx   = end_idx
    };
}

void free_line(Line line) {
    free(line.str);
}

const char *label_color(const char *label) {
    if (label == LABEL_NOTE)    return COLOR_ICE;
    if (label == LABEL_WARNING) return COLOR_MAGENTA;
    if (label == LABEL_ERROR)   return COLOR_RED;

    return COLOR_WHITE;
}
