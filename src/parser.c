#include <ctype.h>
#include "scope.h"

#include <stdarg.h>
extern bool memory_checks; // saad build --check-memory, in ir_lower.c

#define MAX_PRECEDENCE 99
#define MIN_PRECEDENCE -99

Parser           parser_init(Lexer *lexer);
AstFile         *parse_file(Parser *parser, char *file_path);
Ast             *parse_statement(Parser *parser);
AstBlock        *parse_block(Parser *parser, AstBlock *inject_into_scope);
AstDeclaration  *parse_declaration(Parser *parser);
AstAssignment   *parse_assignment(Parser *parser, AstExpr *lhs, Token op_token);
AstFunctionDefn *parse_function_defn(Parser *parser);
AstFunctionCall *parse_function_call(Parser *parser, AstExpr *lhs);
AstStruct       *parse_struct_defn(Parser *parser);
AstEnum         *parse_enum_defn(Parser *parser);
AstIf           *parse_if(Parser *parser);
AstFor          *parse_for(Parser *parser);
AstWhile        *parse_while(Parser *parser);
AstExpr         *parse_new(Parser *parser);
AstTypeof       *parse_typeof(Parser *parser);
AstReturn       *parse_return(Parser *parser);
Type            *parse_type(Parser *parser);
AstExpr         *parse_expression(Parser *parser, int min_prec);
AstExpr         *parse_range_or_normal_expression(Parser *parser);
AstExpr         *parse_leaf(Parser *parser);

AstDeclaration *make_declaration(Parser *parser, Token ident_token, AstExpr *expr, Type *type, DeclarationFlags flags);
AstExpr        *make_member_access(Parser *parser, Token token, AstExpr *lhs, AstExpr *rhs);
AstExpr        *make_binary_node(Parser *parser, Token token, AstExpr *lhs, AstExpr *rhs);
AstExpr        *make_unary_node(Parser *parser, Token token, AstExpr *expr, OperatorType op_type);
AstExpr        *make_literal_node(Parser *parser, Token token);
AstIdentifier  *make_identifier_from_token(Parser *parser, Token ident_token, Type *type);
AstIdentifier  *make_identifier_from_string(Parser *parser, const char *name, Type *type);

AstIdentifier  *generate_identifier(Parser *parser, char *ident_name, Type *type, IdentifierFlags flags);
TypeStruct     *generate_struct_for_slice(Parser *parser, Type *type_data);
TypeStruct     *generate_struct_type_with_data_and_count(Parser *parser, Type *type_data, char *struct_name);
bool            generate_and_add_import(Parser *parser, char *name, char *resolved_path);
AstStructLiteral *parse_struct_literal_body(Parser *parser, Type *explicit_type, Token start_token, TokenType open, TokenType close);
AstSwitch *parse_switch(Parser *parser, bool is_expression);
bool make_union_kind(Parser *parser, AstStruct *union_defn, AstBlock *members, Token union_token);
TypeEnum *make_enum_type(Parser *parser, AstEnum *ast_enum, AstIdentifier *ident);
AstDeclaration *add_union_member(Parser *parser, AstIdentifier *ident, Type *type);
AstExpr *parse_range_or_normal_expression(Parser *parser);

bool starts_array_literal(Parser *parser);
char *parse_dotted_name(Parser *parser);
char *qualified_name(Parser *parser, const char *name);
bool is_collections_file(Parser *parser, const char *file_path);
void add_referenced_root(Parser *parser, char *name);
bool starts_struct_literal(Parser *parser);
int  scan_type_arguments(Parser *parser, int lookahead);
bool starts_type_alias(Parser *parser, int lookahead);
bool starts_function_defn_at(Parser *parser, int cursor);
bool parse_type_parameters(Parser *parser, DynamicArray *type_params);
bool add_implicit_self(Parser *parser, AstFunctionDefn *method, AstStruct *self_struct);
static bool add_self_parameter(Parser *parser, AstFunctionDefn *method, const char *type_name, DynamicArray *type_params, AstExtend *extend);
static bool add_self_declaration(Parser *parser, AstFunctionDefn *method, Type *self_type, Token at);
bool parse_enumerators(Parser *parser, AstEnum *ast_enum);
bool parse_expression_list(Parser *parser, DynamicArray *exprs);
TypeEnum *make_enum_type(Parser *parser, AstEnum *ast_enum, AstIdentifier *ident);
TypeStruct *parse_anonymous_struct_type(Parser *parser);
TypeEnum *parse_anonymous_enum_type(Parser *parser);
bool parse_type_arguments(Parser *parser, DynamicArray *type_args, DynamicArray *written);
Type *parse_written_type(Parser *parser, Span *written);

void *ast_allocate(Parser *parser, size_t size);
void expect(Parser *parser, Token given, TokenType expected_type);
void stop_parsing(Parser *parser);
void eat_token(Parser *parser);
void vomit_token(Parser *parser);
Token peek_token(Parser *parser, int lookahead);
Token peek_next_token(Parser *parser);
const char *label_color(const char *label);
bool is_literal(Token token);
bool is_type_specifier(Token token);
bool is_primitive_type_token(Token token);
bool is_assignment_operator(Token token);
int get_operator_precedence(OperatorType op);
int align_value(int value, int alignment);

void report_error_range(Parser *parser, Pos start, Pos end, const char *message, ...);
void report_error_ast(Parser *parser, const char* label, Ast *failing_ast, const char *message, ...);
void report_error_token(Parser *parser, const char* label, Token failing_token, const char *message, ...);
static void report_missing_semicolon(Parser *parser);
static bool recovers_missing_semicolon(Parser *parser);
AstBlock *parse_multi_assignment(Parser *parser, AstExpr *first);


extern Ast parsed_extend_marker;

Parser parser_init(Lexer *lexer) {
    Parser parser = {0};
    parser.lexer         = lexer;
    parser.ast_nodes     = arena_init(4096);
    parser.type_table    = type_table_init();
    parser.enclosing_function = NULL;
    parser.current_scope = NULL;
    parser.current_file  = NULL;
    parser.inside_statement_header = false;
    parser.inside_parameter_list   = false;
    parser.namespaces    = da_init(16, sizeof(Namespace *));
    parser.thread_locals = da_init(4, sizeof(AstIdentifier *));
    parser.attributed_functions = da_init(4, sizeof(AstIdentifier *));
    parser.implementing_extends = da_init(2, sizeof(AstExtend *));
    parser.inserts              = da_init(4, sizeof(AstInsert *));
    parser.operators            = da_init(4, sizeof(AstFunctionDefn *));
    parser.token_index_fields   = da_init(16, sizeof(int *));

    return parser;
}

// An extend block at the top of a file, e.g 'extend raylib.Vector2 { length :: () -> f32 {...} }'. Its methods are added to the
// statements of the file as methods declared outside of the type, with 'self' of the type
static AstExtend *parse_extend(Parser *parser, AstFile *file) {
    if (file->generated_for) file = file->generated_for;   // Of an insertcode at the top of a file: the methods are that file's
    Token extend_token = peek_next_token(parser);
    eat_token(parser);

    AstExtend *extend = ast_allocate(parser, sizeof(AstExtend));
    memset(extend, 0, sizeof(AstExtend));
    extend->extend_token     = extend_token;
    extend->file             = file;
    extend->head.kind        = AST_EXTEND;
    extend->head.file        = file;
    extend->head.start       = extend_token.start;
    extend->type_params      = da_init(1, sizeof(AstIdentifier *));
    extend->type_token_index = parser->current_token_index;
    { int *field = &extend->type_token_index; da_append(&parser->token_index_fields, field); }

    Token first = peek_next_token(parser);
    if (first.type == '[' && peek_token(parser, 1).type == ']' && peek_token(parser, 2).type == TOKEN_LITERAL_IDENTIFIER) {
        // Methods of slices, e.g extend []T { ... }: T is a type parameter, the type of the elements
        Token param_token = peek_token(parser, 2);
        eat_token(parser); eat_token(parser); eat_token(parser);
        AstIdentifier *param = make_identifier_from_token(parser, param_token, NULL);
        da_append(&extend->type_params, param);
        extend->is_slice  = true;
        extend->type_name = "[]";
    }
    else if (first.type == TOKEN_ENUMFLAGS && peek_token(parser, 1).type == TOKEN_LITERAL_IDENTIFIER) {
        // Methods of every enum flags, e.g extend enumflags F { ... }: F is a type parameter, the type of the enum
        Token param_token = peek_token(parser, 1);
        eat_token(parser);
        extend->type_token_index = parser->current_token_index;   // self is an F
        eat_token(parser);
        AstIdentifier *param = make_identifier_from_token(parser, param_token, NULL);
        da_append(&extend->type_params, param);
        extend->is_flags  = true;
        extend->type_name = "enumflags";
    }
    else if (first.type == TOKEN_ENUM && peek_token(parser, 1).type == TOKEN_LITERAL_IDENTIFIER) {
        // @static functions of every enum, e.g extend enum E { @static names :: () -> []string {...} }: E is a type parameter
        Token param_token = peek_token(parser, 1);
        eat_token(parser);
        extend->type_token_index = parser->current_token_index;
        eat_token(parser);
        AstIdentifier *param = make_identifier_from_token(parser, param_token, NULL);
        da_append(&extend->type_params, param);
        extend->is_enum   = true;
        extend->type_name = "enum";
    }
    else if (first.type == TOKEN_LITERAL_IDENTIFIER) {
        // A name, maybe dotted and maybe generic, e.g Grid<T: Printable>. The angle brackets name type parameters
        char *name = first.as_value.value.identifier.name;
        if (peek_token(parser, 1).type == '.') {
            name = parse_dotted_name(parser);
            if (!name) return NULL;
        } else {
            eat_token(parser);
        }
        extend->type_name = name;
        if (peek_next_token(parser).type == '<') {
            if (!parse_type_parameters(parser, &extend->type_params)) return NULL;
        }
    } else {
        // A type that isn't a name, e.g int or string
        Type *type = parse_type(parser);
        if (!type) return NULL;
        extend->type_name = (char *)type_to_str(type);
    }

    Token open = peek_next_token(parser);
    if (open.type != '{') {
        report_error_token(parser, LABEL_ERROR, open, "Expected a '{' after the type of the extend block, e.g extend Vector2 { ... }");
        return NULL;
    }
    eat_token(parser);

    parser->current_extend = extend;
    while (true) {
        Token next = peek_next_token(parser);
        if (next.type == '}') { eat_token(parser); extend->head.end = next.end; break; }
        if (next.type == TOKEN_END) {
            report_error_token(parser, LABEL_ERROR, open, "The extend block isn't closed with a '}'");
            parser->current_extend = NULL;
            return NULL;
        }

        Ast *stmt = parse_statement(parser);
        if (!stmt) { parser->current_extend = NULL; return NULL; }

        bool is_method = false;
        if (stmt->kind == AST_DECLARATION) {
            AstDeclaration *decl = (AstDeclaration *)stmt;
            if ((decl->flags & DECLARATION_CONSTANT) && decl->values.count == 1) {
                AstExpr *value = ((AstExpr **)decl->values.items)[0];
                is_method = value->head.kind == AST_FUNCTION_DEFN && (((AstFunctionDefn *)value)->extend_of == extend || ((AstFunctionDefn *)value)->static_of == extend);
            }
        }
        if (is_method && extend->is_enum && ((AstFunctionDefn *)((AstExpr **)((AstDeclaration *)stmt)->values.items)[0])->static_of != extend) {
            report_error_ast(parser, LABEL_ERROR, stmt, "An extend enum block has constants and @static functions, e.g count :: E.type.values.count; or @static from :: (n: i64) -> ?E { ... }");
            parser->current_extend = NULL;
            return NULL;
        }
        if (!is_method) {
            report_error_ast(parser, LABEL_ERROR, stmt, "An extend block has only methods, e.g length :: () -> f64 { ... }");
            report_error_ast(parser, LABEL_HINT, NULL, "Members and constants are declared in the type itself");
            parser->current_extend = NULL;
            return NULL;
        }
        da_append(&file->statements, stmt);
    }
    parser->current_extend = NULL;
    return extend;
}

// The name of a declaration with the namespace of the current file e.g "raylib.Color", or NULL if the file has no namespace
char *qualified_name(Parser *parser, const char *name) {
    if (parser->current_file == NULL || parser->current_file->ns == NULL) return NULL;
    // The collections of the prelude are seen everywhere, and are written without their namespace, e.g List<int>
    if (parser->collections_path && is_collections_file(parser, parser->current_file->absolute_path)) return NULL;

    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s.%s", parser->current_file->ns->name, name);
    return sb_to_string(&sb);
}

// A struct or an enum declared in a function is a type of its own, also when another one has its name, e.g a P in two
// functions, or the W of a generic function, whose body is parsed again for each instance. Its name stays the name that is
// shown, e.g in typeof and errors, and this is what tells it apart, e.g "P#3"
char *local_identity_of(Parser *parser, const char *name) {
    if (parser->enclosing_function == NULL) return NULL;
    // Counted per file, with the number of the file, so the names are the same however the files are parsed (on threads)
    AstFile *file = parser->current_file;
    file->local_type_count += 1;
    StringBuilder sb = sb_init(32);
    char *qualified = qualified_name(parser, name);
    sb_append(&sb, "%s#%d.%d", qualified ? qualified : name, file->number, file->local_type_count);
    return sb_to_string(&sb);
}

Namespace *find_namespace(Parser *parser, const char *name) {
    for (int i = 0; i < parser->namespaces.count; i++) {
        Namespace *ns = ((Namespace **)parser->namespaces.items)[i];
        if (strcmp(ns->name, name) == 0) return ns;
    }
    return NULL;
}

Namespace *add_namespace(Parser *parser, const char *name) {
    Namespace *ns = find_namespace(parser, name);
    if (ns) return ns;

    ns = calloc(1, sizeof(Namespace));
    ns->name  = strdup(name);
    ns->paths = da_init(2, sizeof(char *));
    ns->files = da_init(2, sizeof(AstFile *));
    da_append(&parser->namespaces, ns);
    return ns;
}

// Parses a dotted name e.g game.physics, into a new string
char *parse_dotted_name(Parser *parser) {
    Token first = peek_next_token(parser);
    if (first.type != TOKEN_LITERAL_IDENTIFIER) {
        report_error_token(parser, LABEL_ERROR, first, "Expected the name of a namespace");
        return NULL;
    }
    eat_token(parser);

    StringBuilder sb = sb_init(32);
    sb_append(&sb, "%s", first.as_value.value.identifier.name);
    while (peek_next_token(parser).type == '.' && peek_token(parser, 1).type == TOKEN_LITERAL_IDENTIFIER) {
        eat_token(parser);
        sb_append(&sb, ".%s", peek_next_token(parser).as_value.value.identifier.name);
        eat_token(parser);
    }
    return sb_to_string(&sb);
}

// Remembers the first name of a qualified name e.g the 'math' in math.sin(x), so that the namespace is loaded even without an import
// A file of the namespace ast, e.g std/prelude/ast.sd, which sees ast without an import
static bool is_ast_namespace_file(Parser *parser) {
    AstFile *file = parser->current_file;
    return file && file->ns && file->ns->name && strcmp(file->ns->name, "ast") == 0;
}

// The name the file imports ast as, e.g ast of 'import ast;' or a of 'import ast as a;', or NULL when it doesn't
static char *ast_import_name(Parser *parser) {
    if (!parser->current_file) return NULL;
    for (int i = 0; i < parser->current_file->imports.count; i++) {
        AstImport *import = ((AstImport **)parser->current_file->imports.items)[i];
        if (import->kind == IMPORT_NAMESPACE && import->path && strcmp(import->path, "ast") == 0) return import->alias ? import->alias : "ast";
    }
    if (is_ast_namespace_file(parser)) return "ast";
    return NULL;
}

void add_referenced_root(Parser *parser, char *name) {
    if (parser->current_file == NULL) return;
    DynamicArray *roots = &parser->current_file->referenced_roots;
    for (int i = 0; i < roots->count; i++) {
        if (strcmp(((char **)roots->items)[i], name) == 0) return;
    }
    da_append(roots, name);
}

void dump_file_declarations(AstFile *file) {
    printf("--------- Dump of %s ----------\n", file->absolute_path);
    for (int i = 0; i < file->scope->identifiers.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)file->scope->identifiers.items)[i];
        printf("%s:%d   %s: %s\n", file->absolute_path, ident->head.start.line, ident->name, type_to_str(ident->type));
    }
    printf("\n");
}

// The files that std/prelude/collections is built on (the runtime and the C bindings in std/c) don't
// import it, so that there are no circular imports
// A file of std/prelude/collections, the namespace collections
bool is_collections_file(Parser *parser, const char *file_path) {
    size_t length = strlen(parser->collections_path);
    return strncmp(file_path, parser->collections_path, length) == 0 && (file_path[length] == '/' || file_path[length] == '\\');
}

// 'use name;' of a namespace of the prelude, which every file has without writing it, e.g 'use collections;'. A file's
// own declarations and its uses win over the names it gives
void generate_prelude_use(Parser *parser, char *name) {
    AstImport *use = ast_allocate(parser, sizeof(AstImport));
    use->head.kind  = AST_IMPORT;
    use->head.file  = parser->current_file;
    use->head.flags = AST_FLAG_COMPILER_GENERATED;
    use->string     = name;
    use->path       = name;
    use->kind       = IMPORT_USE;
    use->is_prelude = true;
    da_insert(&parser->current_file->statements, use, 0);
    da_append(&parser->current_file->imports, use);
}

bool is_file_below_collections(Parser *parser, char *file_path) {
    if (parser->runtime_file_path && strcmp(file_path, parser->runtime_file_path) == 0) return true;
    if (parser->allocator_file_path && strcmp(file_path, parser->allocator_file_path) == 0) return true;
    if (parser->thread_blocks_file_path && strcmp(file_path, parser->thread_blocks_file_path) == 0) return true;
    if (parser->slices_file_path && strcmp(file_path, parser->slices_file_path) == 0) return true;
    if (parser->c_bindings_path == NULL) return false;

    char *absolute = get_absolute_path(file_path);
    if (absolute == NULL) return false;

    size_t dir_len = strlen(parser->c_bindings_path);
    bool is_below  = strncmp(absolute, parser->c_bindings_path, dir_len) == 0 && (absolute[dir_len] == '/' || absolute[dir_len] == '\\');
    if (is_below) {
        // Only the files directly in std/c
        char *name = absolute + dir_len + 1;
        is_below = strchr(name, '/') == NULL && strchr(name, '\\') == NULL;
    }
    free(absolute);
    return is_below;
}

//
// Recovering from syntax errors. A statement with a syntax error is skipped, and parsing goes on with the next one, so
// one mistake doesn't hide the rest of the file from the typer and an editor. The names the statement declared are
// poisoned: using them fails without another error
//

typedef struct ParserState {
    int              token_index;
    AstBlock        *scope;
    int              scope_identifiers; // The number of names in the scope
    AstFunctionDefn *enclosing_function;
    bool             inside_statement_header;
    bool             inside_parameter_list;
    bool             inside_argument_list;
    bool             inside_extern_block;
    AstStruct       *reparse_self_struct;
} ParserState;

static ParserState save_parser_state(Parser *parser) {
    return (ParserState){
        .token_index             = parser->current_token_index,
        .scope                   = parser->current_scope,
        .scope_identifiers       = parser->current_scope->identifiers.count,
        .enclosing_function      = parser->enclosing_function,
        .inside_statement_header = parser->inside_statement_header,
        .inside_parameter_list   = parser->inside_parameter_list,
        .inside_argument_list    = parser->inside_argument_list,
        .inside_extern_block     = parser->inside_extern_block,
        .reparse_self_struct     = parser->reparse_self_struct,
    };
}

// A declaration at the start of a line e.g 'main :: () {', 'Point :: struct {', 'count := 0;' or '@private'. By the style
// of Saad, only the declarations at the top of a file start there
static bool starts_top_level_declaration(Parser *parser, int lookahead) {
    Token token = peek_token(parser, lookahead);
    if (token.start.col != 1) return false;
    if (token.type == TOKEN_IMPORT || token.type == TOKEN_USE || token.type == TOKEN_EXTERN || token.type == '@' || token.type == TOKEN_OPERATOR) return true;
    if (token.type != TOKEN_LITERAL_IDENTIFIER) return false;
    Token after = peek_token(parser, lookahead + 1);
    return after.type == TOKEN_DOUBLE_COLON || after.type == ':' || after.type == TOKEN_COLON_EQUAL;
}

// Goes back to the state before the statement, and skips the rest of it: to after its ';', or after the '}' of its block,
// or to the '}' of the block it is in. At the top of a file, also to the next declaration at the start of a line
static void skip_failed_statement(Parser *parser, ParserState *state, bool top_level) {
    int failed_at = parser->current_token_index;
    parser->skipped_statements += 1;

    // The names it declared are taken out, as their declarations are not whole. Using them gives no error
    for (int i = state->scope_identifiers; i < state->scope->identifiers.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)state->scope->identifiers.items)[i];
        if (parser->poisoned_names.capacity == 0) parser->poisoned_names = da_init(16, sizeof(char *));
        da_append(&parser->poisoned_names, ident->name);
    }
    if (state->scope->identifiers.count > state->scope_identifiers) {
        state->scope->identifiers.count = state->scope_identifiers;
        scope_identifiers_changed(state->scope);
    }

    // And the names the statement starts with, e.g 'Limit' of 'Limit :: ;', which isn't in the scope before it is whole
    for (int i = state->token_index; ; i += 2) {
        Token *tokens = (Token *)parser->lexer->tokens.items;
        if (i + 1 >= parser->lexer->tokens.count || tokens[i].type != TOKEN_LITERAL_IDENTIFIER) break;
        TokenType after = tokens[i + 1].type;
        if (after != ',' && after != ':' && after != TOKEN_DOUBLE_COLON && after != TOKEN_COLON_EQUAL) break;
        if (parser->poisoned_names.capacity == 0) parser->poisoned_names = da_init(16, sizeof(char *));
        da_append(&parser->poisoned_names, tokens[i].as_value.value.identifier.name);
        if (after != ',') break;
    }

    parser->current_scope           = state->scope;
    parser->enclosing_function      = state->enclosing_function;
    parser->inside_statement_header = state->inside_statement_header;
    parser->inside_parameter_list   = state->inside_parameter_list;
    parser->inside_argument_list    = state->inside_argument_list;
    parser->inside_extern_block     = state->inside_extern_block;
    parser->reparse_self_struct     = state->reparse_self_struct;
    parser->split_shift_right_token = 0;

    // The error is on a later line, which starts like a statement of its own: the statement before it isn't whole, e.g
    // 'x := size(.' on the line above 'p := Pair{...};'. It ends at the end of its line, so the next one is still parsed
    Token *all = (Token *)parser->lexer->tokens.items;
    if (!top_level && failed_at < parser->lexer->tokens.count && all[failed_at].start.line > all[state->token_index].start.line) {
        int first = failed_at;
        while (first > state->token_index && all[first - 1].start.line == all[failed_at].start.line) first--;

        int braces = 0; // A line inside a block of the statement is part of it
        for (int i = state->token_index; i < first; i++) {
            if (all[i].type == '{') braces++;
            if (all[i].type == '}') braces--;
        }
        Token head = all[first];
        Token after = first + 1 < parser->lexer->tokens.count ? all[first + 1] : (Token){0};
        bool starts_statement = head.type == TOKEN_IF || head.type == TOKEN_FOR || head.type == TOKEN_WHILE || head.type == TOKEN_RETURN || head.type == TOKEN_DEFER || head.type == TOKEN_TRY || head.type == TOKEN_THROW ||
                                head.type == TOKEN_SWITCH || head.type == TOKEN_BREAK || head.type == TOKEN_CONTINUE ||
                                (head.type == TOKEN_LITERAL_IDENTIFIER && (after.type == TOKEN_COLON_EQUAL || after.type == ':' ||
                                 after.type == TOKEN_DOUBLE_COLON || after.type == '(' || is_assignment_operator(after)));
        if (first > state->token_index && braces == 0 && starts_statement) {
            parser->current_token_index = first;
            return;
        }
    }

    // Only braces count: a statement can't end inside a '(' or '[', but one that is missing a ')' ends at its ';'
    parser->current_token_index = state->token_index;
    int depth = 0;
    while (true) {
        Token token = peek_next_token(parser);
        if (token.type == TOKEN_END) break;

        // A statement that was parsed to its end, and then found to be wrong, e.g 'struct' in a struct
        if (parser->current_token_index == failed_at && failed_at > state->token_index && depth == 0) {
            Token previous = peek_token(parser, -1);
            if (previous.type == ';' || previous.type == '}') break;
        }

        bool past_error = parser->current_token_index > failed_at;
        if (top_level && past_error && depth > 0 && starts_top_level_declaration(parser, 0)) break; // e.g a '}' is missing

        if (token.type == '{') depth += 1;
        if (token.type == '}') {
            if (depth == 0 && top_level) { eat_token(parser); break; } // A '}' too many
            if (depth == 0) break; // The end of the block the statement is in
            depth -= 1;
            if (depth == 0 && past_error) {
                eat_token(parser);
                // e.g 'if x { ... }' ends here, but 'a := Point{ ... };' goes on to its ';'
                if (peek_next_token(parser).type == ';') eat_token(parser);
                break;
            }
        }
        if (token.type == ';' && depth == 0 && parser->current_token_index >= failed_at) {
            eat_token(parser);
            break;
        }
        eat_token(parser);
    }

    // Always move on. In a block, its '}' ends it
    Token at = peek_next_token(parser);
    if (parser->current_token_index <= state->token_index && at.type != TOKEN_END && (top_level || at.type != '}')) {
        parser->current_token_index = state->token_index + 1;
    }
}

// A name that was declared by a statement with a syntax error. An error about it not being declared is not reported
bool is_poisoned_name(Parser *parser, const char *name) {
    if (name == NULL) return false;
    for (int i = 0; i < parser->poisoned_names.count; i++) {
        if (strcmp(((char **)parser->poisoned_names.items)[i], name) == 0) return true;
    }
    return false;
}

// 'a := ;' has no value
static bool has_values(Parser *parser, AstDeclaration *decl) {
    for (int i = 0; i < decl->values.count; i++) {
        AstExpr *value = ((AstExpr **)decl->values.items)[i];
        if (value->head.kind == AST_SEMICOLON_EXPR) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)value, "Syntax Error: Expected a value before the ';'");
            return false;
        }
    }
    return true;
}

// e.g 'for', 'return' or 'x = 1;', which can only be inside a function
static bool is_statement_of_a_function(Ast *stmt) {
    switch (stmt->kind) {
    case AST_RETURN: case AST_DEFER: case AST_TRY: case AST_THROW: case AST_IF: case AST_SWITCH: case AST_FOR: case AST_WHILE: case AST_BREAK_OR_CONTINUE:
    case AST_BLOCK: case AST_ASSIGNMENT:
        return true;
    case AST_EXPR_STMT: {
        AstExpr *expr = ((AstExprStmt *)stmt)->expr;
        return expr && expr->head.kind != AST_SEMICOLON_EXPR; // A ';' on its own is fine, e.g after 'Kind :: enum { ... };'
    }
    default:
        return false;
    }
}

//
// #if: code that is only compiled for a target, e.g
//
//   #if OS == .windows {
//       extern "ws2_32.dll" { ... }
//   } else #if OS == .linux {
//       extern "C" { ... }
//   } else {
//       ...
//   }
//
// It works on the tokens of a file before it is parsed: the tokens of a branch that holds are kept, without the braces
// of the #if, and the others are left out. So a branch can have declarations at the top of a file and statements in a
// block, and what it declares is in the scope around the #if. A branch that is left out isn't checked, but its braces
// must match. A condition is made of 'OS' and 'ARCH' compared with a name, e.g 'OS != .linux', 'true', 'false', '!',
// '&&', '||' and parentheses
//

const char *target_os   = "windows";
const char *target_arch = "x64";

typedef struct IfPass {
    Parser *parser;
    Token  *in;
    int     end;     // Of the tokens of the file
    Token  *out;
    int     count;
    bool    failed;  // An error was reported
    bool    bad;     // The condition that is being read has an error. It is false then
} IfPass;

static void if_error(IfPass *pass, Token at, const char *message) {
    if (!pass->bad) report_error_token(pass->parser, LABEL_ERROR, at, "%s", message);
    pass->failed = true;
    pass->bad    = true;
}

static bool if_condition_or(IfPass *pass, int *i);

static bool if_condition_primary(IfPass *pass, int *i) {
    Token token = pass->in[*i];
    if (token.type == '!') {
        *i += 1;
        return !if_condition_primary(pass, i);
    }
    if (token.type == '(') {
        *i += 1;
        bool value = if_condition_or(pass, i);
        if (pass->in[*i].type != ')') { if_error(pass, pass->in[*i], "Syntax Error: Expected a ')' in the condition of #if"); return false; }
        *i += 1;
        return value;
    }
    if (token.type == TOKEN_LITERAL_BOOLEAN) {
        *i += 1;
        return token.as_value.value.boolean;
    }
    if (token.type == TOKEN_LITERAL_IDENTIFIER && strcmp(token.as_value.value.identifier.name, "CHECK_MEMORY") == 0) {
        *i += 1;
        return memory_checks; // saad build --check-memory
    }
    if (token.type == TOKEN_LITERAL_IDENTIFIER) {
        char *name = token.as_value.value.identifier.name;
        const char *actual = strcmp(name, "OS") == 0 ? target_os : strcmp(name, "ARCH") == 0 ? target_arch : NULL;
        if (actual == NULL) {
            if (!pass->bad) report_error_token(pass->parser, LABEL_ERROR, token, "'%s' isn't known to #if, which knows OS, ARCH and CHECK_MEMORY", name);
            pass->failed = pass->bad = true;
            return false;
        }
        Token op = pass->in[*i + 1], dot = pass->in[*i + 2], value = pass->in[*i + 3];
        if ((op.type != TOKEN_DOUBLE_EQUAL && op.type != TOKEN_NOT_EQUAL) || dot.type != '.' || value.type != TOKEN_LITERAL_IDENTIFIER) {
            if_error(pass, op, "Syntax Error: #if compares OS or ARCH with a name, e.g OS == .windows");
            return false;
        }
        char *wanted = value.as_value.value.identifier.name;
        const char *known = strcmp(name, "OS") == 0 ? "|windows|linux|" : "|x64|";
        char key[64];
        snprintf(key, sizeof(key), "|%s|", wanted);
        if (!strstr(known, key)) {
            if (!pass->bad) report_error_token(pass->parser, LABEL_ERROR, value, "'%s' isn't a value of %s, which is one of %s", wanted, name,
                strcmp(name, "OS") == 0 ? ".windows and .linux" : ".x64");
            pass->failed = pass->bad = true;
            return false;
        }
        *i += 4;
        bool same = strcmp(actual, wanted) == 0;
        return op.type == TOKEN_DOUBLE_EQUAL ? same : !same;
    }
    if_error(pass, token, "Syntax Error: Expected a condition after #if, e.g OS == .windows");
    return false;
}

static bool if_condition_and(IfPass *pass, int *i) {
    bool value = if_condition_primary(pass, i);
    while (!pass->bad && pass->in[*i].type == TOKEN_LOGICAL_AND) {
        *i += 1;
        bool right = if_condition_primary(pass, i);
        value = value && right;
    }
    return value;
}

static bool if_condition_or(IfPass *pass, int *i) {
    bool value = if_condition_and(pass, i);
    while (!pass->bad && pass->in[*i].type == TOKEN_LOGICAL_OR) {
        *i += 1;
        bool right = if_condition_and(pass, i);
        value = value || right;
    }
    return value;
}

// The index of the '}' that closes the '{' at i, or -1
static int if_matching_brace(IfPass *pass, int i) {
    int depth = 0;
    for (int k = i; k < pass->end; k++) {
        if (pass->in[k].type == '{') depth++;
        if (pass->in[k].type == '}' && --depth == 0) return k;
    }
    return -1;
}

static int if_tokens(IfPass *pass, int i, int end, bool keep);

// The #if at i, with its else branches. Returns the index after it
static int if_directive(IfPass *pass, int i, bool keep) {
    Token hash = pass->in[i];
    i += 2; // # if
    pass->bad = false;
    bool holds = if_condition_or(pass, &i);
    if (pass->bad) {
        // A condition with an error is false. Its branch starts at the next '{'
        holds = false;
        while (i < pass->end && pass->in[i].type != '{' && pass->in[i].type != ';' && pass->in[i].type != '}') i++;
    }
    if (pass->in[i].type != '{') {
        if_error(pass, pass->in[i], "Syntax Error: Expected a '{' after the condition of #if");
        return i; // The tokens after it are kept
    }
    int close = if_matching_brace(pass, i);
    if (close < 0) { if_error(pass, hash, "Syntax Error: The '{' of this #if isn't closed"); return pass->end; }
    if_tokens(pass, i + 1, close, keep && holds);
    i = close + 1;

    if (i < pass->end && pass->in[i].type == TOKEN_ELSE) {
        Token after = pass->in[i + 1];
        if (after.type == '#' && pass->in[i + 2].type == TOKEN_IF) {
            return if_directive(pass, i + 1, keep && !holds);
        }
        if (after.type != '{') {
            pass->bad = false;
            if_error(pass, after, "Syntax Error: The else of an #if is followed by '{' or '#if'");
            return i + 1; // Without the else
        }
        int else_close = if_matching_brace(pass, i + 1);
        if (else_close < 0) { if_error(pass, after, "Syntax Error: The '{' of this else isn't closed"); return pass->end; }
        if_tokens(pass, i + 2, else_close, keep && !holds);
        i = else_close + 1;
    }
    return i;
}

// Copies the tokens from i to end, without the #if branches that don't hold
static int if_tokens(IfPass *pass, int i, int end, bool keep) {
    while (i < end) {
        if (pass->in[i].type == '#' && i + 1 < end && pass->in[i + 1].type == TOKEN_IF) {
            i = if_directive(pass, i, keep);
            continue;
        }
        if (keep) pass->out[pass->count++] = pass->in[i];
        i++;
    }
    return i;
}

static bool apply_compile_time_ifs(Parser *parser, int first) {
    DynamicArray *tokens = &parser->lexer->tokens;
    Token *all = (Token *)tokens->items;
    bool has_if = false;
    for (int i = first; i + 1 < tokens->count; i++) {
        if (all[i].type == '#' && all[i + 1].type == TOKEN_IF) { has_if = true; break; }
    }
    if (!has_if) return true;

    IfPass pass = { parser, all, tokens->count, NULL, 0, false, false };
    pass.in  = malloc(sizeof(Token) * tokens->count);
    memcpy(pass.in, all, sizeof(Token) * tokens->count);
    pass.out = all;
    pass.count = first;
    if_tokens(&pass, first, tokens->count, true);
    if (pass.count == first || ((Token *)tokens->items)[pass.count - 1].type != TOKEN_END) {
        all[pass.count++] = pass.in[tokens->count - 1]; // The end of the file, e.g after an #if that isn't closed
    }
    tokens->count = pass.count;
    free(pass.in);
    return !pass.failed;
}

AstFile *parse_file(Parser *parser, char *file_path) {

    // printf("Parsing '%s' ...\n", file_path);

    // Read in the file text
    char *file_text = parser->read_source ? parser->read_source(file_path) : read_entire_file(file_path);
    if (file_text == NULL) {
        return NULL;
    }

    // Its lines, for the report: a last line without a newline counts too
    long long lines = 0;
    const char *c = file_text;
    for (; *c; c++) if (*c == '\n') lines++;
    if (c > file_text && c[-1] != '\n') lines++;
    parser->lines_parsed += lines;
    parser->files_parsed += 1;
    size_t stdlib_length = parser->stdlib_path ? strlen(parser->stdlib_path) : 0;
    if (stdlib_length && strncmp(file_path, parser->stdlib_path, stdlib_length) == 0) parser->stdlib_lines_parsed += lines;

    // Tokenize the file text
    parser->lexer->file_path = file_path;
    parser->lexer->file_text = file_text;

    int first_token = parser->lexer->tokens.count;
    bool ok = lex_file(parser->lexer);
    if (!ok) {
        return NULL;
    }

    // Parse the tokens
    AstFile *file       = (AstFile *)(ast_allocate(parser, sizeof(AstFile)));
    file->head.kind     = AST_FILE;
    file->text          = file_text;
    file->absolute_path = file_path;
    file->statements    = da_init(64, sizeof(Ast *));
    file->imports       = da_init(8,  sizeof(AstImport *));
    file->flattened_function_defns = da_init(16, sizeof(AstFunctionDefn *));
    file->referenced_roots = da_init(4, sizeof(char *));
    file->blocks        = da_init(64, sizeof(AstBlock *));
    file->scope         = new_block(parser, BLOCK_IMPERATIVE);
    file->is_parsed     = false;
    file->number        = parser->file_number++;

    parser->current_file  = file;
    parser->current_scope = file->scope;

    // #if: only the tokens of the branches that hold are parsed
    if (!apply_compile_time_ifs(parser, first_token)) file->has_syntax_errors = true;

    // Add import to the runtime library
    if (parser->runtime_file_path == NULL || strcmp(parser->current_file->absolute_path, parser->runtime_file_path) != 0) {
        ok = generate_and_add_import(parser, "runtime", parser->runtime_file_path);
        if (!ok) return NULL;
    }

    // The lowest layer of the prelude: the allocators and the blocks of the @threadLocal globals, which only use std/c.
    // Every file above it imports them
    if (parser->allocator_file_path && strcmp(file_path, parser->allocator_file_path) == 0) parser->allocator_file = file;
    if (parser->thread_blocks_file_path && strcmp(file_path, parser->thread_blocks_file_path) == 0) parser->thread_blocks_file = file;
    bool is_lowest_layer = (parser->runtime_file_path && strcmp(file_path, parser->runtime_file_path) == 0) ||
                           (parser->allocator_file_path && strcmp(file_path, parser->allocator_file_path) == 0) ||
                           (parser->thread_blocks_file_path && strcmp(file_path, parser->thread_blocks_file_path) == 0);
    if (!is_lowest_layer && is_file_below_collections(parser, file_path)) {
        // std/c is below the allocators too
        char *absolute = get_absolute_path(file_path);
        is_lowest_layer = absolute && parser->c_bindings_path && strncmp(absolute, parser->c_bindings_path, strlen(parser->c_bindings_path)) == 0;
        free(absolute);
    }
    if (!is_lowest_layer) {
        if (parser->allocator_file_path) {
            ok = generate_and_add_import(parser, "allocator", parser->allocator_file_path);
            if (!ok) return NULL;
            ((AstImport **)file->imports.items)[file->imports.count - 1]->is_prelude = true;
        }
        if (parser->thread_blocks_file_path) {
            ok = generate_and_add_import(parser, "thread_blocks", parser->thread_blocks_file_path);
            if (!ok) return NULL;
            ((AstImport **)file->imports.items)[file->imports.count - 1]->is_prelude = true;
        }
    }

    // Every file uses the standard collections (List, Map, Optional), except the files they are built on, and their own
    // files, which see each other as the files of a namespace do
    if (parser->any_file_path && strcmp(file_path, parser->any_file_path) == 0) parser->any_file = file;
    if (parser->collections_path && !is_collections_file(parser, file_path) && !is_file_below_collections(parser, file_path)) {
        generate_prelude_use(parser, "collections");

        ok = generate_and_add_import(parser, "slices", parser->slices_file_path);
        if (!ok) return NULL;
        AstImport *prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
        if (!ok) return NULL;
        prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
        prelude->is_prelude = true;

        if (parser->any_file_path && strcmp(file_path, parser->any_file_path) != 0) {
            ok = generate_and_add_import(parser, "any", parser->any_file_path);
            if (!ok) return NULL;
            prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
            prelude->is_prelude = true;
        }

        // ast isn't in every file: a file that takes code imports it, e.g 'import ast;'
        if (parser->ast_file_path && strcmp(file_path, parser->ast_file_path) == 0) {
            parser->ast_file = file;
        }

        if (parser->assert_file_path && strcmp(file_path, parser->assert_file_path) == 0) {
            parser->assert_file = file;
        }
        else if (parser->assert_file_path && !(parser->errors_file_path && strcmp(file_path, parser->errors_file_path) == 0) &&
                 !(parser->any_file_path && strcmp(file_path, parser->any_file_path) == 0)) {
            // assert.sd is above errors.sd and any.sd, which it uses
            ok = generate_and_add_import(parser, "assert", parser->assert_file_path);
            if (!ok) return NULL;
            prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
            prelude->is_prelude = true;
        }

        if (parser->compiler_file_path && strcmp(file_path, parser->compiler_file_path) == 0) {
            parser->compiler_file = file;
        }
        else if (parser->compiler_file_path) {
            ok = generate_and_add_import(parser, "compiler", parser->compiler_file_path);
            if (!ok) return NULL;
            prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
            prelude->is_prelude = true;
        }

        if (parser->errors_file_path && strcmp(file_path, parser->errors_file_path) == 0) {
            parser->errors_file = file;
        }
        else if (parser->errors_file_path) {
            ok = generate_and_add_import(parser, "errors", parser->errors_file_path);
            if (!ok) return NULL;
            prelude = ((AstImport **)file->imports.items)[file->imports.count - 1];
            prelude->is_prelude = true;
        }
    }

    // namespace game.physics;
    Token next = peek_next_token(parser);
    if (next.type == TOKEN_NAMESPACE) {
        eat_token(parser);
        file->ns_name_start = peek_next_token(parser).start;
        char *name = parse_dotted_name(parser);
        if (!name) return NULL;
        file->ns_name_end = peek_token(parser, -1).end;

        Token semicolon = peek_next_token(parser);
        if (semicolon.type != ';') {
            report_error_token(parser, LABEL_ERROR, semicolon, "Expected a ';' after the name of the namespace");
            return NULL;
        }
        eat_token(parser);

        file->ns = add_namespace(parser, name);
        da_append(&file->ns->files, file);
    }

    // A syntax error that can't be returned from (see stop_parsing) jumps back here, and the statement is skipped
    jmp_buf  on_syntax_error;
    jmp_buf *outer_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;

    while (true) {
        if (peek_next_token(parser).type == TOKEN_END) break;

        ParserState state = save_parser_state(parser);
        if (setjmp(on_syntax_error)) {
            parser->syntax_error = &on_syntax_error;
            skip_failed_statement(parser, &state, true);
            file->has_syntax_errors = true;
            continue;
        }

        if (peek_next_token(parser).type == TOKEN_EXTEND) {
            if (!parse_extend(parser, file)) {
                parser->current_extend = NULL;
                skip_failed_statement(parser, &state, true);
                file->has_syntax_errors = true;
            }
            continue;
        }

        Ast *stmt = parse_statement(parser);
        if (stmt == &parsed_extend_marker) continue;
        if (stmt && is_statement_of_a_function(stmt)) {
            report_error_ast(parser, LABEL_ERROR, stmt, "Syntax Error: Only declarations can be at the top of a file, e.g 'main :: () { ... }'. This must be inside a function");
            stmt = NULL;
        }
        if (!stmt) {
            skip_failed_statement(parser, &state, true);
            file->has_syntax_errors = true;
            continue;
        }

        da_append(&file->statements, stmt);
    }
    parser->syntax_error = outer_syntax_error;
    if (parser->lexer->had_errors) file->has_syntax_errors = true;

    // Eat the end token
    eat_token(parser);

    file->is_parsed = true;

    return file;
}

char *resolve_import_path(Parser *parser, char *path_string) {
    (void) parser;
    return path_string;
}

// Imports a file of the prelude. The path is already resolved, so the compiler doesn't search for it
bool generate_and_add_import(Parser *parser, char *name, char *resolved_path) {

    // Check if we already have the import
    for (int i = 0; i < parser->current_file->imports.count; i++) {
        AstImport *existing = ((AstImport **)parser->current_file->imports.items)[i];
        if (strcmp(existing->string, name) == 0) {
            // Import already exists
            return true;
        }
    }

    if (resolved_path == NULL) {
        report_error_ast(parser, LABEL_ERROR, NULL, "Compiler Error: Failed to resolve import '%s'", name);
        return false;
    }

    AstImport *ast_import  = ast_allocate(parser, sizeof(AstImport));
    ast_import->head.kind  = AST_IMPORT;
    ast_import->head.file  = parser->current_file;
    ast_import->head.start = (Pos){0, 0, 0};
    ast_import->head.end   = (Pos){0, 0, 0};
    ast_import->head.flags = AST_FLAG_COMPILER_GENERATED;
    ast_import->path_token = (Token){0};
    ast_import->string     = name;
    ast_import->resolved_path = resolved_path;

    // Insert the import at the top of the file
    da_insert(&parser->current_file->statements, ast_import, 0);

    da_append(&parser->current_file->imports, ast_import);

    return true;
}

AstImport *parse_import(Parser *parser) {
    Token import_token = peek_next_token(parser);
    bool  is_use       = import_token.type == TOKEN_USE;
    eat_token(parser);

    Token path_token = peek_next_token(parser);

    // import math; import math as m; import math.sin; use os;
    if (path_token.type == TOKEN_LITERAL_IDENTIFIER) {
        char *path = parse_dotted_name(parser);
        if (!path) return NULL;
        Pos path_end = peek_token(parser, -1).end;

        char *alias = NULL;
        if (peek_next_token(parser).type == TOKEN_AS) {
            Token as_token = peek_next_token(parser);
            if (is_use) {
                report_error_token(parser, LABEL_ERROR, as_token, "'use' brings the names of a namespace into scope, so it cannot be renamed");
                report_error_ast(parser, LABEL_HINT, NULL, "Rename it with import instead e.g import %s as name;", path);
                return NULL;
            }
            eat_token(parser);

            Token alias_token = peek_next_token(parser);
            if (alias_token.type != TOKEN_LITERAL_IDENTIFIER) {
                report_error_token(parser, LABEL_ERROR, alias_token, "Expected a name after 'as'");
                return NULL;
            }
            eat_token(parser);
            alias = alias_token.as_value.value.identifier.name;
        }

        AstImport *ast_import  = ast_allocate(parser, sizeof(AstImport));
        ast_import->head.kind  = AST_IMPORT;
        ast_import->head.file  = parser->current_file;
        ast_import->head.start = import_token.start;
        ast_import->head.end   = peek_token(parser, -1).end;
        ast_import->kind       = is_use ? IMPORT_USE : IMPORT_NAMESPACE;
        ast_import->path       = path;
        ast_import->path_start = path_token.start;
        ast_import->path_end   = path_end;
        ast_import->alias      = alias;
        ast_import->string     = path;

        da_append(&parser->current_file->imports, ast_import);
        return ast_import;
    }

    if (is_use || path_token.type != TOKEN_LITERAL_STRING) {
        report_error_token(parser, LABEL_ERROR, path_token, "Expected the name of a namespace e.g %s math;", is_use ? "use" : "import");
        return NULL;
    }
    eat_token(parser);

    AstImport *ast_import  = ast_allocate(parser, sizeof(AstImport));
    ast_import->head.kind  = AST_IMPORT;
    ast_import->head.file  = parser->current_file;
    ast_import->head.start = import_token.start;
    ast_import->head.end   = path_token.end;
    ast_import->path_token = path_token;
    ast_import->string     = resolve_import_path(parser, ast_import->path_token.as_value.value.string.data);
    if (ast_import->string == NULL) {
        return NULL;
    }

    // Create a file object for the imported file
    // AstFile *imported_file = ast_allocate(parser, sizeof(AstFile));
    // imported_file->head.kind = AST_FILE;
    // imported_file. = AST_FILE;

    da_append(&parser->current_file->imports, ast_import);

    return ast_import;
}

// The file of a library written as a path. On Linux and macOS a .dll of Windows is first looked for by the names of
// those, e.g lib/raylib.dll as lib/libraylib.so, lib/raylib.so or lib/libraylib.dylib. NULL when none is there
char *existing_library_file(const char *path) {
    char folder[1024], base[256];
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
    snprintf(folder, sizeof(folder), "%.*s", slash ? (int)(slash - path) : 1, slash ? path : ".");
    snprintf(base, sizeof(base), "%s", slash ? slash + 1 : path);
    size_t length = strlen(base);
    if (length > 4 && strcmp(base + length - 4, ".dll") == 0) base[length - 4] = 0;

    char names[4][1400];
#ifdef _WIN32
    int tries = 1;
    snprintf(names[0], sizeof(names[0]), "%s", path);
#else
    int tries = 4;
    snprintf(names[0], sizeof(names[0]), "%s/lib%s.so", folder, base);
    snprintf(names[1], sizeof(names[1]), "%s/%s.so", folder, base);
    snprintf(names[2], sizeof(names[2]), "%s/lib%s.dylib", folder, base);
    snprintf(names[3], sizeof(names[3]), "%s", path);
#endif
    for (int i = 0; i < tries; i++) {
        FILE *file = fopen(names[i], "rb");
        if (file) { fclose(file); return strdup(names[i]); }
    }
    return NULL;
}

AstExtern *parse_extern(Parser *parser) {
    Token extern_token = peek_next_token(parser);
    expect(parser, extern_token, TOKEN_EXTERN);
    eat_token(parser);
    
    Token extern_string_token = peek_next_token(parser);
    if (extern_string_token.type != TOKEN_LITERAL_STRING) {
        report_error_token(parser, LABEL_ERROR, extern_string_token, "Expected an extern string");
        report_error_ast(parser, LABEL_HINT, NULL, "If you want to bind to external C functions, write extern \"C\" {<Function signatures>} with all the C function signatures inside the block");
        return NULL;
    }
    
    char *extern_string = extern_string_token.as_value.value.string.data;
    
    // The library of the functions:
    //
    //     extern "C" { ... }                   the C runtime (msvcrt.dll)
    //     extern "sys:kernel32.dll" { ... }    a library of the system, which it finds by its name
    //     extern "lib/raylib.dll" { ... }      a file, from the folder of this file. A program is given a copy of it
    //
    char *library = NULL, *library_path = NULL;
    if (strcmp(extern_string, "C") != 0) {
        bool is_system = strncmp(extern_string, "sys:", 4) == 0;
        if (is_system) {
            library = extern_string + 4;
            if (library[0] == 0 || strchr(library, '/') || strchr(library, '\\')) {
                report_error_token(parser, LABEL_ERROR, extern_string_token, "A library of the system is its name, e.g extern \"sys:kernel32.dll\"");
                return NULL;
            }
        } else {
            char *folder = strdup(parser->current_file && parser->current_file->absolute_path ? parser->current_file->absolute_path : ".");
            char *slash = strrchr(folder, '/');
            char *backslash = strrchr(folder, '\\');
            if (backslash && (!slash || backslash > slash)) slash = backslash;
            if (slash) *slash = 0; else strcpy(folder, ".");
            char *written = extern_string[0] == '/' || (extern_string[0] && extern_string[1] == ':') ? strdup(extern_string) : join_path(folder, extern_string);
            char *found = existing_library_file(written);
            library_path = written;    // As written: the file a program of Windows is given a copy of
            if (found == NULL) {
                report_error_token(parser, LABEL_ERROR, extern_string_token, "Can't find the library '%s', as %s", extern_string, written);
                if (!strchr(extern_string, '/') && !strchr(extern_string, '\\')) {
                    report_error_ast(parser, LABEL_HINT, NULL, "A library is a path from the folder of this file. One of the system is written with sys:, e.g extern \"sys:%s\"", extern_string);
                } else {
                    report_error_ast(parser, LABEL_HINT, NULL, "A library is a path from the folder of this file, e.g extern \"lib/raylib.dll\"");
                }
                return NULL;
            }
            const char *name = strrchr(extern_string, '/');
            const char *name_backslash = strrchr(extern_string, '\\');
            if (name_backslash && (!name || name_backslash > name)) name = name_backslash;
            library = (char *)(name ? name + 1 : extern_string);   // e.g raylib.dll, which the program imports
            free(found);
            free(folder);
        }
    }
    eat_token(parser);

    // Let all function definitions inside the extern block be visible in the outer scope
    parser->inside_extern_block = true;
    parser->extern_library = library;
    parser->extern_library_path = library_path;
    AstBlock *block = parse_block(parser, parser->current_scope);
    parser->inside_extern_block = false;
    parser->extern_library = NULL;
    parser->extern_library_path = NULL;
    if (block == NULL) return NULL;

    AstExtern *ast_extern     = ast_allocate(parser, sizeof(AstExtern));
    ast_extern->head.kind     = AST_EXTERN;
    ast_extern->head.file     = parser->current_file;
    ast_extern->head.start    = extern_token.start;
    ast_extern->head.end      = block->head.end;
    ast_extern->extern_token  = extern_token;
    ast_extern->extern_string = extern_string;
    ast_extern->block         = block;

    return ast_extern;
}


// The tag of a union is its 'kind': an anonymous enum with a value for each variant, e.g enum { circle, rect, empty }
bool make_union_kind(Parser *parser, AstStruct *union_defn, AstBlock *members, Token union_token) {
    AstEnum *kinds     = ast_allocate(parser, sizeof(AstEnum));
    kinds->enumerators = da_init(members->identifiers.count, sizeof(AstEnumerator *));

    for (int i = 1; i < members->identifiers.count; i++) {
        AstIdentifier *variant = ((AstIdentifier **)members->identifiers.items)[i];
        if (strcmp(variant->name, "kind") == 0) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)variant, "A variant can't be named 'kind', as shape.kind is which variant a union holds");
            return false;
        }

        AstEnumerator *etor = ast_allocate(parser, sizeof(AstEnumerator));
        etor->head.kind  = AST_ENUMERATOR;
        etor->head.file  = parser->current_file;
        etor->head.start = variant->head.start;
        etor->head.end   = variant->head.end;
        etor->parent     = kinds;
        etor->name       = variant->name;
        etor->index      = i - 1;
        da_append(&kinds->enumerators, etor);
    }

    AstIdentifier *ident = make_identifier_from_string(parser, "enum {...}", NULL);
    ident->head.start = union_token.start;
    ident->head.end   = union_token.end;
    ident->flags     |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_RESOLVED;

    kinds->head.kind    = AST_ENUM;
    kinds->head.file    = parser->current_file;
    kinds->head.start   = union_token.start;
    kinds->head.end     = union_token.end;
    kinds->identifier   = ident;
    kinds->is_anonymous = true;

    TypeEnum *type = make_enum_type(parser, kinds, ident);
    ident->type = (Type *)type;

    AstIdentifier *tag = ((AstIdentifier **)members->identifiers.items)[0];
    tag->type       = (Type *)type;
    tag->decl->type = (Type *)type;
    (void)union_defn;
    return true;
}

// Declares a member of the union being parsed, for the members that are not written as a declaration: the tag and the variants without a value
AstDeclaration *add_union_member(Parser *parser, AstIdentifier *ident, Type *type) {
    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = parser->current_file;
    decl->head.start = ident->head.start;
    decl->head.end   = ident->head.end;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->type       = type;
    decl->flags      = DECLARATION_TYPED_NO_EXPR | DECLARATION_IS_STRUCT_MEMBER;
    da_append(&decl->idents, ident);
    ident->decl = decl;

    if (add_declaration_to_scope(parser, parser->current_scope, decl) != NULL) return NULL;
    return decl;
}

static Ast *block_statement(Parser *parser, AstBlock *block);
static bool is_insert_start(Parser *parser, int lookahead);
static bool is_old_type_directive(Parser *parser, int lookahead);
static AstInsert *parse_insert(Parser *parser, bool is_statement);
static AstExpr *parse_run(Parser *parser);

AstBlock *parse_block(Parser *parser, AstBlock *inject_into_scope) {
    AstBlock *block;
    if (inject_into_scope) {
        block = inject_into_scope;
    } else {
        block = new_block(parser, BLOCK_IMPERATIVE);
    }

    Token start_token = peek_next_token(parser);
    expect(parser, start_token, '{');
    eat_token(parser);

    // Until its '}' is found, a block goes to the end of the file, so the scope at a position is known also when the
    // '}' is missing (see 'saad complete')
    Token *tokens = (Token *)parser->lexer->tokens.items;
    block->head.file  = parser->current_file;
    block->head.start = start_token.start;
    block->head.end   = tokens[parser->lexer->tokens.count - 1].end;

    // A statement with a syntax error is skipped, see skip_failed_statement()
    jmp_buf  on_syntax_error;
    jmp_buf *outer_syntax_error = parser->syntax_error;
    bool     recovers = outer_syntax_error != NULL;
    if (recovers) parser->syntax_error = &on_syntax_error;
    bool     missing_close = false;

    Token next;
    while (true) {
        next = peek_next_token(parser);
        if (next.type == '}') break;

        // The file ended, so the '}' is missing. The block ends there, and the blocks it is in too, with one error
        if (next.type == TOKEN_END) {
            if (!recovers) break;
            if (!parser->current_file->reported_missing_close) {
                report_error_token(parser, LABEL_ERROR, start_token, "Syntax Error: This '{' has no '}'");
                parser->current_file->reported_missing_close = true;
            }
            parser->current_file->has_syntax_errors = true;
            missing_close = true;
            break;
        }

        // A declaration at the start of a line is at the top of the file, so the '}' of this block is missing
        if (recovers && !parser->inside_extern_block && starts_top_level_declaration(parser, 0)) {
            report_error_token(parser, LABEL_ERROR, start_token, "Syntax Error: This '{' has no '}'");
            report_error_token(parser, LABEL_NOTE, next, "The block should end before this declaration");
            parser->current_file->has_syntax_errors = true;
            missing_close = true;
            break;
        }

        ParserState state = save_parser_state(parser);
        if (recovers && setjmp(on_syntax_error)) {
            parser->syntax_error = &on_syntax_error;
            skip_failed_statement(parser, &state, false);
            parser->current_file->has_syntax_errors = true;
            continue;
        }
        Ast *stmt = block_statement(parser, block);
        if (!stmt) {
            if (!recovers) return NULL;
            skip_failed_statement(parser, &state, false);
            parser->current_file->has_syntax_errors = true;
            continue;
        }
        da_append(&block->statements, stmt);
    }
    parser->syntax_error = outer_syntax_error;

    if (!missing_close) {
        expect(parser, next, '}');
        eat_token(parser);
    } else {
        next = peek_token(parser, -1);
    }

    block->head.kind  = AST_BLOCK;  
    block->head.file  = parser->current_file;
    block->head.start = start_token.start;
    block->head.end   = next.end;

    if (inject_into_scope) {
        // Closing the scope is done by the caller of parse_block
    } else {
        close_block(parser);
    }

    return block;
}

// A statement of a block, or NULL after a syntax error
static Ast *block_statement(Parser *parser, AstBlock *block) {
    Token next = peek_next_token(parser);
    {
        // A variant of a union without a value e.g 'empty;'
        AstStruct *owner = block->belongs_to_struct;
        if (owner && owner->is_union && next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == ';') {
            eat_token(parser);
            eat_token(parser);
            AstIdentifier *variant = make_identifier_from_token(parser, next, NULL);
            AstDeclaration *decl = add_union_member(parser, variant, primitive_type(PRIMITIVE_VOID));
            return (Ast *)decl;
        }
    }
    Ast *stmt = parse_statement(parser);
    if (stmt && stmt->kind == AST_IMPORT) {
        report_error_ast(parser, LABEL_ERROR, stmt, "Syntax Error: 'import' and 'use' can only be at the top of a file");
        return NULL;
    }
    {
        if (!stmt) return NULL;

        if (block->kind == BLOCK_DECLARATIVE) {

            bool valid_stmt = false;
            if      (stmt->kind == AST_DECLARATION)   valid_stmt = true;
            else if (stmt->kind == AST_STRUCT) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)stmt, "Inner struct definitions are not yet supported");
                return NULL;
            }
            else if (stmt->kind == AST_ENUM) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)stmt, "Inner enum definitions are not yet supported");
                return NULL;
            }
            else if (stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN) valid_stmt = true;
            else if (stmt->kind == AST_EXPR_STMT)     valid_stmt = true;

            if (!valid_stmt) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)stmt, "Invalid statement. Only declarations are allowed inside a struct or enum definition");
                return NULL;
            }
        }

        if (parser->inside_extern_block) {
            if (!(stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN) && stmt->kind != AST_EXPR_STMT) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)stmt, "Invalid statement. Only function definitions are allowed inside an extern block");
                return NULL;
            }
        }
    }
    return stmt;
}

bool starts_declaration(Parser *parser, Token token, int start_lookahead) {
    Token next = token;
    int cursor = start_lookahead;

    while (true) {
        if (next.type == TOKEN_LITERAL_IDENTIFIER) {
            cursor += 1;
            next = peek_token(parser, cursor);

            if (next.type == ',') {
                cursor += 1;
                next = peek_token(parser, cursor);
                continue;
            }

            if (next.type == ':')                return true;
            if (next.type == TOKEN_COLON_EQUAL)  return true;
            if (next.type == TOKEN_DOUBLE_COLON) return true;

            // Check for multi declaration
            break;
        }

        break;
    }

    return false;
}

// zoo :: method (a: int) -> void {}
// foo :: (a: int) -> void {}
// bar :: () {}
bool starts_function_defn(Parser *parser) {
    return starts_function_defn_at(parser, 0);
}

bool starts_function_defn_at(Parser *parser, int cursor) {
    bool is_method = peek_token(parser, cursor).type == TOKEN_METHOD;
    if (is_method) {
        cursor += 1;
        if (peek_token(parser, cursor).type == '*') cursor += 1; // method *
    }
    else if (peek_token(parser, cursor).type == '*' && parser->implicit_method &&
             (peek_token(parser, cursor + 1).type == '(' || peek_token(parser, cursor + 1).type == '<')) {
        cursor += 1;   // * (...) in a type: a method that changes self
    }

    if (peek_token(parser, cursor).type == '<') {
        // Type parameters of a generic function e.g max :: <T>(...)
        // Names, and constraints of them, e.g <S: Shape> and <C: Iterable<T>, T>
        cursor += 1;
        int depth = 1;
        while (depth > 0) {
            TokenType t = peek_token(parser, cursor).type;
            if      (t == TOKEN_LITERAL_IDENTIFIER || t == ',' || t == ':' || t == '.' || t == '*' || t == '?' || t == '[' || t == ']' ||
                     t == TOKEN_DOUBLE_DOT || t == TOKEN_STRING || t == TOKEN_ANY || is_primitive_type_token(peek_token(parser, cursor))) { }
            else if (t == '<') depth += 1;
            else if (t == '>') depth -= 1;
            else if (t == TOKEN_BITWISE_SHIFT_RIGHT && depth >= 2) depth -= 2;   // the >> of <C: Iterable<T>>
            else return false;
            cursor += 1;
        }

        return peek_token(parser, cursor).type == '(';
    }

    if (peek_token(parser, cursor).type == '(') {
        cursor += 1;

        // Check for empty zero parameter functions that otherwise could look like a normal paranthesis expression
        if (peek_token(parser, cursor).type == ')') {
            cursor += 1;

            if (peek_token(parser, cursor).type == TOKEN_RIGHT_ARROW || peek_token(parser, cursor).type == '{') {
                return true;
            }
            // A method of an interface without a result, e.g close :: ();
            if (parser->implicit_method && peek_token(parser, cursor).type == ';') return true;

            // A method of an interface without parameters or a result, e.g 'close :: method ();'. After 'method', the ()
            // can't be an expression in parentheses
            if (is_method && peek_token(parser, cursor).type == ';') return true;

            return false;
        }

        if (starts_declaration(parser, peek_token(parser, cursor), cursor)) {
            return true;
        }
    }

    return false;
}

// The attributes of the language e.g @private and @deprecated("use add instead"). Any other attribute is the value of a struct
// marked with @attribute e.g @json.Field(name: "id")
// What parse_attributed_declaration gives for an extend block, whose methods are added to the file already
Ast parsed_extend_marker;

static const char *known_attributes[] = { "private", "deprecated", "attribute", "embed", "threadLocal", "noOverflowCheck", "static", "implements" };

// Parses the attributes in front of a declaration and the declaration, and gives the attributes to the declared identifier
Ast *parse_attributed_declaration(Parser *parser) {
    Token first = peek_next_token(parser);

    bool  is_private = false;
    bool  is_deprecated = false;
    bool  is_attribute = false;
    bool  is_embed = false;
    bool  is_thread_local = false;
    bool  no_overflow_check = false;
    bool  is_static = false;
    int   implements_index = 0;
    Token implements_at = {0};
    char *deprecated_message = NULL;
    Token first_builtin = {0};
    DynamicArray custom = da_init(1, sizeof(AstStructLiteral *));

    while (peek_next_token(parser).type == '@') {
        Token at = peek_next_token(parser);
        eat_token(parser);

        Token name_token = peek_next_token(parser);
        if (name_token.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_token(parser, LABEL_ERROR, name_token, "Expected the name of an attribute after '@'");
            return NULL;
        }
        char *name = name_token.as_value.value.identifier.name;

        bool known = false;
        for (int i = 0; i < (int)(sizeof(known_attributes) / sizeof(known_attributes[0])); i++) {
            if (strcmp(name, known_attributes[i]) == 0) known = true;
        }
        if (peek_token(parser, 1).type == '.') known = false;

        if (!known) {
            // The value of an attribute struct e.g @json.Field(name: "id") or @Skip. The arguments are like a struct literal
            Type *type = parse_type(parser);
            if (!type) return NULL;

            AstStructLiteral *value = NULL;
            if (peek_next_token(parser).type == '(') {
                value = parse_struct_literal_body(parser, type, at, '(', ')');
                if (!value) return NULL;
            } else {
                value = ast_allocate(parser, sizeof(AstStructLiteral));
                value->initializers    = da_init(1, sizeof(AstStructInitializer *));
                value->head.head.kind  = AST_STRUCT_LITERAL;
                value->head.head.file  = parser->current_file;
                value->head.head.start = at.start;
                value->head.head.end   = type->head.end;
                value->explicit_type   = type;
            }
            da_append(&custom, value);
            continue;
        }
        eat_token(parser);
        if (first_builtin.type == 0) first_builtin = at;

        if ((strcmp(name, "private") == 0 && is_private) || (strcmp(name, "deprecated") == 0 && is_deprecated) || (strcmp(name, "attribute") == 0 && is_attribute) || (strcmp(name, "embed") == 0 && is_embed)) {
            report_error_range(parser, at.start, name_token.end, "The attribute '@%s' is given more than once", name);
            return NULL;
        }

        if (strcmp(name, "attribute") == 0) {
            is_attribute = true;
        }
        if (strcmp(name, "static") == 0) {
            if (is_static) {
                report_error_range(parser, at.start, name_token.end, "The attribute '@static' is given more than once");
                return NULL;
            }
            is_static = true;
        }
        if (strcmp(name, "embed") == 0) {
            is_embed = true;
        }
        if (strcmp(name, "implements") == 0) {
            // The interfaces that the declaration implements, e.g @implements(Iterable<T>, Printable). Parsed again where
            // the type parameters of the declaration are known
            if (implements_index) {
                report_error_range(parser, at.start, name_token.end, "The attribute '@implements' is given more than once");
                report_error_ast(parser, LABEL_HINT, NULL, "Name all the interfaces in one, e.g @implements(A, B)");
                return NULL;
            }
            implements_at = at;
            Token open = peek_next_token(parser);
            if (open.type != '(') {
                report_error_token(parser, LABEL_ERROR, open, "@implements takes the interfaces, e.g @implements(Iterable<T>)");
                return NULL;
            }
            eat_token(parser);
            implements_index = parser->current_token_index;
            while (true) {
                if (!parse_type(parser)) return NULL;
                Token next = peek_next_token(parser);
                if (next.type == ',') { eat_token(parser); continue; }
                if (next.type != ')') {
                    report_error_token(parser, LABEL_ERROR, next, "Expected a ',' or ')' after an interface of @implements");
                    return NULL;
                }
                eat_token(parser);
                break;
            }
            continue;
        }
        if (strcmp(name, "noOverflowCheck") == 0) {
            if (no_overflow_check) {
                report_error_range(parser, at.start, name_token.end, "The attribute '@noOverflowCheck' is given more than once");
                return NULL;
            }
            no_overflow_check = true;
        }
        if (strcmp(name, "threadLocal") == 0) {
            if (is_thread_local) {
                report_error_range(parser, at.start, name_token.end, "The attribute '@threadLocal' is given more than once");
                return NULL;
            }
            is_thread_local = true;
        }
        if (strcmp(name, "private") == 0) {
            is_private = true;
        }
        if (strcmp(name, "deprecated") == 0) {
            is_deprecated = true;
            if (peek_next_token(parser).type == '(') {
                eat_token(parser);
                Token message = peek_next_token(parser);
                if (message.type != TOKEN_LITERAL_STRING) {
                    report_error_token(parser, LABEL_ERROR, message, "@deprecated takes a message as a string e.g @deprecated(\"use add instead\")");
                    return NULL;
                }
                eat_token(parser);
                deprecated_message = message.as_value.value.string.data;

                Token close = peek_next_token(parser);
                if (close.type != ')') {
                    report_error_token(parser, LABEL_ERROR, close, "Expected a ')' after the message of @deprecated");
                    return NULL;
                }
                eat_token(parser);
            }
        }
        else if (peek_next_token(parser).type == '(') {
            report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "The attribute '@%s' takes no arguments", name);
            return NULL;
        }
    }

    if (parser->enclosing_function) {
        report_error_token(parser, LABEL_ERROR, first, "Attributes can only be given to declarations at the top of a file or methods in a struct, not inside a function");
        return NULL;
    }

    // @static: a function inside a type that belongs to the type instead of being a method. parse_function_defn takes it
    bool in_type = parser->current_scope && parser->current_scope->belongs_to_struct && parser->current_scope->kind == BLOCK_DECLARATIVE;
    if (is_static && parser->current_extend && (parser->current_extend->is_slice || parser->current_extend->is_flags)) {
        report_error_token(parser, LABEL_ERROR, first, "Slices and enum flags have no @static functions, as they have no name to call them with");
        report_error_ast(parser, LABEL_HINT, NULL, "Declare it as a function of the file");
        return NULL;
    }
    if (is_static && !in_type && !parser->current_extend) {
        report_error_token(parser, LABEL_ERROR, first, "@static is for functions inside a struct, which are methods without it");
        return NULL;
    }
    // @implements(...) extend Type { ... }: the methods of the block go to the statements of the file
    if (peek_next_token(parser).type == TOKEN_EXTEND) {
        if (is_static || is_private || is_deprecated || is_attribute || is_embed || is_thread_local || no_overflow_check || custom.count > 0) {
            report_error_token(parser, LABEL_ERROR, first, "An extend block takes only @implements(...)");
            return NULL;
        }
        if (parser->current_scope != parser->current_file->scope) {
            report_error_token(parser, LABEL_ERROR, first, "An extend block is at the top of a file");
            return NULL;
        }
        AstExtend *extend = parse_extend(parser, parser->current_file);
        if (!extend) return NULL;
        extend->implements_token_index = implements_index;
        { int *field = &extend->implements_token_index; da_append(&parser->token_index_fields, field); }
        extend->implements_at          = implements_at;
        if (implements_index) da_append(&parser->implementing_extends, extend);
        return &parsed_extend_marker;
    }

    parser->next_is_static = is_static;
    Ast *stmt = parse_statement(parser);
    bool static_unused = parser->next_is_static;
    parser->next_is_static = false;
    if (!stmt) return NULL;
    if (is_static && static_unused) {
        report_error_token(parser, LABEL_ERROR, first, "@static is for functions, e.g @static zero :: () -> Vector2 { ... }");
        return NULL;
    }
    if (is_static && stmt->kind == AST_DECLARATION) ((AstDeclaration *)stmt)->is_static = true;   // For an instance of a generic struct

    if (implements_index) {
        if (stmt->kind != AST_STRUCT || ((AstStruct *)stmt)->is_union) {
            report_error_token(parser, LABEL_ERROR, implements_at, "@implements is for a struct, an interface or an extend block");
            return NULL;
        }
        ((AstStruct *)stmt)->implements_token_index = implements_index;
        { int *field = &((AstStruct *)stmt)->implements_token_index; da_append(&parser->token_index_fields, field); }
        ((AstStruct *)stmt)->implements_at          = implements_at;
    }

    // The identifiers that get the attributes
    AstIdentifier *idents[16];
    int count = 0;
    if (stmt->kind == AST_STRUCT) {
        idents[count++] = ((AstStruct *)stmt)->identifier;
    }
    else if (stmt->kind == AST_ENUM) {
        idents[count++] = ((AstEnum *)stmt)->identifier;
    }
    else if (stmt->kind == AST_DECLARATION && (((AstDeclaration *)stmt)->flags & DECLARATION_CONSTANT)) {
        AstDeclaration *decl = (AstDeclaration *)stmt;
        for (int i = 0; i < decl->idents.count && count < 16; i++) idents[count++] = ((AstIdentifier **)decl->idents.items)[i];
    }
    else if (stmt->kind == AST_DECLARATION && !(((AstDeclaration *)stmt)->flags & DECLARATION_IS_STRUCT_MEMBER) && first_builtin.type != 0 && custom.count == 0 && !is_attribute) {
        // A global variable e.g @private count := 0;
        AstDeclaration *decl = (AstDeclaration *)stmt;
        for (int i = 0; i < decl->idents.count && count < 16; i++) idents[count++] = ((AstIdentifier **)decl->idents.items)[i];
    }
    else if (stmt->kind == AST_DECLARATION && (((AstDeclaration *)stmt)->flags & DECLARATION_IS_STRUCT_MEMBER)) {
        // A struct member takes @embed and the values of attribute structs
        if (is_private || is_deprecated || is_attribute || is_thread_local) {
            report_error_token(parser, LABEL_ERROR, first_builtin, "Struct members take @embed and the values of attribute structs, not @private, @deprecated, @attribute or @threadLocal");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g @embed table: dbms.Table<User>; or @json.Field(name: \"id\")");
            return NULL;
        }
        AstDeclaration *decl = (AstDeclaration *)stmt;
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *member = ((AstIdentifier **)decl->idents.items)[i];
            member->attributes = custom;
            if (is_embed) member->flags |= IDENTIFIER_IS_EMBEDDED;
        }
        return stmt;
    }
    else {
        report_error_token(parser, LABEL_ERROR, first, "An attribute must be followed by the declaration of a function, method, struct, enum, constant, type alias or global variable");
        return NULL;
    }

    if (is_embed) {
        report_error_token(parser, LABEL_ERROR, first, "@embed is for struct members, e.g @embed table: dbms.Table<User>;");
        return NULL;
    }
    // The integer arithmetic of the function wraps around instead of throwing a Panic on overflow, e.g of a hash
    if (no_overflow_check) {
        bool is_function = stmt->kind == AST_DECLARATION && (stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN) && count == 1;
        AstDeclaration *decl = is_function ? (AstDeclaration *)stmt : NULL;
        AstExpr *value = decl && decl->values.count == 1 ? ((AstExpr **)decl->values.items)[0] : NULL;
        if (!value || value->head.kind != AST_FUNCTION_DEFN) {
            report_error_token(parser, LABEL_ERROR, first, "@noOverflowCheck is for functions and methods, whose integer arithmetic then wraps around");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g @noOverflowCheck hash :: (value: u64) -> u64 { ... }");
            return NULL;
        }
        ((AstFunctionDefn *)value)->no_overflow_check = true;
    }
    if (is_thread_local) {
        bool is_global = stmt->kind == AST_DECLARATION && !(((AstDeclaration *)stmt)->flags & DECLARATION_CONSTANT);
        if (!is_global) {
            report_error_token(parser, LABEL_ERROR, first, "@threadLocal is for global variables, e.g @threadLocal count := 0;");
            return NULL;
        }
        for (int i = 0; i < count; i++) {
            idents[i]->flags |= IDENTIFIER_IS_THREAD_LOCAL;
            da_append(&parser->thread_locals, idents[i]);
        }
    }
    // A function or a method takes the values of attribute structs, e.g @Route("/posts"). attributedFunctions() lists them
    if (custom.count > 0 && stmt->kind == AST_DECLARATION && (stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN) && count == 1) {
        idents[0]->attributes = custom;
        da_append(&parser->attributed_functions, idents[0]);
        custom.count = 0;
    }
    // A struct takes the values of attribute structs too, e.g @os.CliOptions(about: "..."). They are in TypeStruct.attributes
    if (custom.count > 0 && stmt->kind == AST_STRUCT && count == 1) {
        idents[0]->attributes = custom;
        custom.count = 0;
    }
    if (custom.count > 0) {
        AstStructLiteral *value = ((AstStructLiteral **)custom.items)[0];
        report_error_ast(parser, LABEL_ERROR, (Ast *)value, "Unknown attribute '@%s'", type_to_str(value->explicit_type));
        report_error_ast(parser, LABEL_HINT, NULL, "The attributes of the language are @private, @deprecated(\"message\"), @attribute, @embed, @threadLocal and @noOverflowCheck");
        report_error_ast(parser, LABEL_NOTE, NULL, "The values of structs marked with @attribute can only be given to structs, struct members, functions and methods");
        return NULL;
    }
    if (is_attribute) {
        if (stmt->kind != AST_STRUCT) {
            report_error_token(parser, LABEL_ERROR, first, "@attribute can only be given to a struct");
            return NULL;
        }
        ((AstStruct *)stmt)->is_attribute = true;
    }

    for (int i = 0; i < count; i++) {
        if (is_private) idents[i]->flags |= IDENTIFIER_IS_PRIVATE;
        if (is_deprecated) {
            idents[i]->flags |= IDENTIFIER_IS_DEPRECATED;
            idents[i]->deprecated_message = deprecated_message;
        }
    }
    return stmt;
}

Ast *parse_statement(Parser *parser) {
    Ast *stmt = NULL;
    bool statement_ends_with_semicolon = false;
    bool matched_a_statement = false;
    
    Token token = peek_next_token(parser);

    if (token.type == '@') {
        return parse_attributed_declaration(parser);
    }

    if (token.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == TOKEN_DOUBLE_COLON && (peek_token(parser, 2).type == TOKEN_STRUCT || peek_token(parser, 2).type == TOKEN_UNION || peek_token(parser, 2).type == TOKEN_INTERFACE)) {
        stmt = (Ast *)(parse_struct_defn(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == TOKEN_DOUBLE_COLON && (peek_token(parser, 2).type == TOKEN_ENUM || peek_token(parser, 2).type == TOKEN_ENUMFLAGS)) {
        stmt = (Ast *)(parse_enum_defn(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_OPERATOR) {
        stmt = (Ast *)(parse_declaration(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (starts_declaration(parser, token, 0)) {
        stmt = (Ast *)(parse_declaration(parser));
        statement_ends_with_semicolon = true;
        matched_a_statement = true;

        if (stmt && stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN) {
            statement_ends_with_semicolon = false;
        }
    }

    else if (token.type == TOKEN_IMPORT || token.type == TOKEN_USE) {
        stmt = (Ast *)(parse_import(parser));
        statement_ends_with_semicolon = true;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_NAMESPACE) {
        report_error_token(parser, LABEL_ERROR, token, "The namespace of a file must be declared first in the file");
        return NULL;
    }

    else if (token.type == TOKEN_EVAL) {
        // eval ... at the top of a file runs when the file is checked, for what it does. eval { ... } needs no ';'
        AstRun *run = (AstRun *)(parse_run(parser));
        stmt = (Ast *) run;
        statement_ends_with_semicolon = !(run && !run->thunk->infer_return_type);
        matched_a_statement = true;
    }

    else if ((token.type == TOKEN_INSERTCODE || token.type == '#') && is_insert_start(parser, 0)) {
        stmt = (Ast *) parse_insert(parser, true);
        statement_ends_with_semicolon = true;
        matched_a_statement = true;
    }

    else if (token.type == '#') {
        report_error_token(parser, LABEL_ERROR, token, "'#' is for compile-time features, e.g #if OS == .windows { ... }");
        report_error_ast(parser, LABEL_HINT, NULL, "#import is replaced by 'import name;', and #extern by an 'extern \"C\" { ... }' block");
        return NULL;
    }

    else if (token.type == TOKEN_EXTERN) {
        stmt = (Ast *)(parse_extern(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_RETURN) {
        stmt = (Ast *)(parse_return(parser));
        statement_ends_with_semicolon = true;
        matched_a_statement = true;
    }

    // try { ... } catch (err) { ... }
    else if (token.type == TOKEN_TRY) {
        eat_token(parser);
        if (parser->enclosing_function == NULL) {
            report_error_token(parser, LABEL_ERROR, token, "Syntax Error: 'try' is only in a function");
            return NULL;
        }
        AstBlock *body = parse_block(parser, NULL);
        if (!body) return NULL;

        Token catch_token = peek_next_token(parser);
        if (catch_token.type != TOKEN_CATCH) {
            report_error_token(parser, LABEL_ERROR, catch_token, "Syntax Error: A try block is followed by 'catch (err) { ... }'");
            return NULL;
        }
        eat_token(parser);
        Token open = peek_next_token(parser);
        Token name = peek_token(parser, 1);
        Token close = peek_token(parser, 2);
        if (open.type != '(' || name.type != TOKEN_LITERAL_IDENTIFIER || close.type != ')') {
            report_error_token(parser, LABEL_ERROR, open, "Syntax Error: catch names the error, e.g catch (err) { ... }");
            return NULL;
        }
        eat_token(parser); eat_token(parser); eat_token(parser);

        AstIdentifier *error = make_identifier_from_token(parser, name, NULL); // The type is given by the typer
        AstBlock *handler = new_block(parser, BLOCK_IMPERATIVE);
        add_identifier_to_scope(parser, handler, error);
        handler = parse_block(parser, handler);
        if (!handler) return NULL;
        close_block(parser);

        AstTry *ast_try = ast_allocate(parser, sizeof(AstTry));
        ast_try->head.kind  = AST_TRY;
        ast_try->head.file  = parser->current_file;
        ast_try->head.start = token.start;
        ast_try->head.end   = handler->head.end;
        ast_try->body       = body;
        ast_try->error      = error;
        ast_try->handler    = handler;
        return (Ast *)ast_try;
    }

    // throw err;
    else if (token.type == TOKEN_THROW) {
        eat_token(parser);
        AstExpr *value = parse_expression(parser, MIN_PRECEDENCE);
        if (!value) return NULL;
        AstThrow *ast_throw = ast_allocate(parser, sizeof(AstThrow));
        ast_throw->head.kind  = AST_THROW;
        ast_throw->head.file  = parser->current_file;
        ast_throw->head.start = token.start;
        ast_throw->head.end   = value->head.end;
        ast_throw->value      = value;
        stmt = (Ast *)ast_throw;
        statement_ends_with_semicolon = true;
        matched_a_statement = true;
    }

    // defer free(p); or defer { ... }
    else if (token.type == TOKEN_DEFER) {
        eat_token(parser);
        if (parser->enclosing_function == NULL) {
            report_error_token(parser, LABEL_ERROR, token, "Syntax Error: 'defer' is only in a function");
            return NULL;
        }
        Ast *deferred = parse_statement(parser);
        if (!deferred) return NULL;
        AstDefer *defer = ast_allocate(parser, sizeof(AstDefer));
        defer->head.kind  = AST_DEFER;
        defer->head.file  = parser->current_file;
        defer->head.start = token.start;
        defer->head.end   = deferred->end;
        defer->statement  = deferred;
        return (Ast *)defer; // The statement has its own ';'
    }

    else if (token.type == TOKEN_BREAK || token.type == TOKEN_CONTINUE) {
        eat_token(parser);

        AstBreakOrContinue *boc = ast_allocate(parser, sizeof(AstBreakOrContinue));
        boc->head.kind          = AST_BREAK_OR_CONTINUE;
        boc->head.file          = parser->current_file;
        boc->head.start         = token.start;
        boc->head.end           = token.end;
        boc->token              = token;

        stmt = (Ast *)boc;
        statement_ends_with_semicolon = true;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_IF) {
        stmt = (Ast *)(parse_if(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_SWITCH) {
        stmt = (Ast *)(parse_switch(parser, false));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_FOR) {
        stmt = (Ast *)(parse_for(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == TOKEN_WHILE) {
        stmt = (Ast *)(parse_while(parser));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    }

    else if (token.type == '{') {
        stmt = (Ast *)(parse_block(parser, NULL));
        statement_ends_with_semicolon = false;
        matched_a_statement = true;
    } 

    else {
        AstExpr *lhs = parse_expression(parser, MIN_PRECEDENCE);
        if (!lhs) {
            if (!parser->reported_error) {
                report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "Invalid expression");
            }
            return NULL;
        }

        Token next = peek_next_token(parser);
        if (next.type == ',') {
            // a, b = f(); or a, b = b, a;
            stmt = (Ast *)parse_multi_assignment(parser, lhs);
            statement_ends_with_semicolon = true;
            matched_a_statement = true; // An error is reported
        }
        else if (is_assignment_operator(next)) {
            eat_token(parser);
            stmt = (Ast *)(parse_assignment(parser, lhs, next));
            if (stmt) {
                statement_ends_with_semicolon = true;
                matched_a_statement = true;
            }
        }
        else if (next.type == ';') {
            // Some expression that ends with a semi-colon.
            // The main reason why we have the AstExprStmt ast node is to allow method calls
            // to be called as an expression.
            //
            // e.g `1: foo.bar();`
            //
            // This unfortunately also opens up for other silly statements like this
            //
            // e.g `1: 5 + 3 + 2;`
            // 
            // The thing is, that there might be a sneaky function call in there
            // that have important side-effects that needs to be run.

            AstExprStmt *expr_stmt = ast_allocate(parser, sizeof(AstExprStmt));
            expr_stmt->head.head.kind  = AST_EXPR_STMT;
            expr_stmt->head.head.file  = parser->current_file;
            expr_stmt->head.head.start = lhs->head.start;
            expr_stmt->head.head.end   = next.end;
            expr_stmt->expr            = lhs;


            stmt = (Ast*) expr_stmt;
            matched_a_statement = true;
            statement_ends_with_semicolon = true;
        }
        else {
            // e.g 'print(y)' on the line above the next statement
            if (!recovers_missing_semicolon(parser)) {
                report_missing_semicolon(parser);
                return NULL;
            }
            AstExprStmt *expr_stmt = ast_allocate(parser, sizeof(AstExprStmt));
            expr_stmt->head.head.kind  = AST_EXPR_STMT;
            expr_stmt->head.head.file  = parser->current_file;
            expr_stmt->head.head.start = lhs->head.start;
            expr_stmt->head.head.end   = lhs->head.end;
            expr_stmt->expr            = lhs;
            return (Ast *)expr_stmt;
        }
    }

    if (!matched_a_statement) {
        report_error_token(parser, LABEL_ERROR, token, "Invalid start of statement");
        return NULL;
    }
    if (!stmt && matched_a_statement) {
        // Error is already reported in the matched statement
        return NULL;
    }

    if (statement_ends_with_semicolon) {
        Token next = peek_next_token(parser);
        if (next.type != ';') {
            if (recovers_missing_semicolon(parser)) return stmt;
            report_missing_semicolon(parser);
            return NULL;
        }
        eat_token(parser);
    }

    return stmt;
}

AstLiteral *int_literal_from_value(Parser *parser, int value) {
    AstLiteral *lit     = (AstLiteral *)(ast_allocate(parser, sizeof(AstLiteral)));
    lit->head.head.kind = AST_LITERAL;
    lit->head.head.file = parser->current_file;
    lit->kind           = (LiteralKind)(TOKEN_LITERAL_INTEGER);
    lit->as.value.integer = value;
    lit->as.flags         = 0;
    return lit;
}

bool compare_enumerator(const void *key, const void *item) {
    AstEnumerator *etor = (AstEnumerator *)(item);
    return strcmp(key, etor->name) == 0;
}

AstBlock *make_empty_struct_scope(Parser *parser, AstStruct *struct_defn) {
    AstBlock *scope          = ast_allocate(parser, sizeof(AstBlock));
    scope->belongs_to_struct = struct_defn;
    scope->kind              = BLOCK_DECLARATIVE;
    scope->identifiers       = da_init(2, sizeof(AstIdentifier *));

    return scope;
}

TypeStruct *generate_empty_struct_type(Parser *parser, char *name) {
    AstStruct *struct_node       = ast_allocate(parser, sizeof(AstStruct));
    struct_node->head.kind       = AST_STRUCT;
    struct_node->head.file       = parser->current_file;
    struct_node->head.flags      = AST_FLAG_COMPILER_GENERATED;
    struct_node->members         = make_empty_struct_scope(parser, struct_node);
    struct_node->static_members  = make_empty_struct_scope(parser, struct_node);
    struct_node->methods         = make_empty_struct_scope(parser, struct_node);

    TypeStruct *struct_defn      = ast_allocate(parser, sizeof(TypeStruct));
    struct_defn->head.head.kind  = AST_TYPE;
    struct_defn->head.head.file  = parser->current_file;
    struct_defn->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    struct_defn->head.head.start = (Pos){0, 0, 0};
    struct_defn->head.head.end   = (Pos){0, 0, 0};
    struct_defn->head.kind       = TYPE_STRUCT;
    struct_defn->head.flags      = TYPE_IS_FULLY_SIZED;
    struct_defn->head.name       = name;
    struct_defn->head.size       = 0; // This will be calculated when adding new members
    struct_defn->alignment       = 0; // This will be calculated when adding new members
    struct_defn->node            = struct_node;

    struct_node->identifier      = generate_identifier(parser, name, (Type *)struct_defn, IDENTIFIER_IS_NAME_OF_STRUCT);
    struct_defn->identifier      = struct_node->identifier;

    return struct_defn;
}

void add_struct_member(Parser *parser, TypeStruct *struct_defn, char *name, Type *type) {
    AstIdentifier *member = generate_identifier(parser, name, type, IDENTIFIER_IS_STRUCT_MEMBER);

    DynamicArray members = struct_defn->node->members->identifiers;

    if (members.count == 0) {
        member->member_index  = 0;
        member->member_offset = 0;
    } else {
        AstIdentifier *prev_member = ((AstIdentifier **)members.items)[members.count - 1];
        member->member_index  = prev_member->member_index + 1;
        member->member_offset = prev_member->member_offset + member->type->size;
    }

    add_identifier_to_scope(parser, struct_defn->node->members, member);

    // Alignment + C-style sizing
    struct_defn->head.size += member->type->size;
    if (member->type->size >= 8) {
        struct_defn->alignment = 8;
    } else {
        if (member->type->size > (int)struct_defn->alignment) {
            struct_defn->alignment = member->type->size;
        }
    }
    struct_defn->head.size = align_value(struct_defn->head.size, struct_defn->alignment);

}

// A parameter of a function type that is only its type e.g the T of (T) -> U. It gets a name that can't be written, $0, $1, ...
static AstDeclaration *parse_unnamed_parameter(Parser *parser, int index) {
    Span written = {0};
    Type *type = parse_written_type(parser, &written);
    if (!type) return NULL;

    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = parser->current_file;
    decl->head.start = type->head.start;
    decl->head.end   = type->head.end;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->type       = type;
    decl->written_type = written;
    decl->flags     |= DECLARATION_TYPED_NO_EXPR;

    char *name = malloc(16);
    snprintf(name, 16, "$%d", index);
    AstIdentifier *ident = make_identifier_from_string(parser, name, type);
    ident->head.start = type->head.start;
    ident->head.end   = type->head.end;
    ident->decl       = decl;
    da_append(&decl->idents, ident);

    if (add_declaration_to_scope(parser, parser->current_scope, decl) != NULL) return NULL;
    return decl;
}

bool parse_parameter_list(Parser *parser, AstFunctionDefn *func_defn) {
    // Only this list has parameters without names, not the function types inside it
    bool unnamed = parser->unnamed_parameters;
    parser->unnamed_parameters = false;

    Token next = peek_next_token(parser);
    expect(parser, next, '(');
    func_defn->paren_start_token = next;
    eat_token(parser);

    func_defn->default_parameter_index = -1;
    func_defn->has_default_parameters  = false;

    parser->inside_parameter_list = true;
    func_defn->parser_is_inside_parameter_list = true;
    func_defn->body = new_block(parser, BLOCK_IMPERATIVE); // Open a scope, so that the parameters can be pushed down into the scope of the body

    bool first_parameter_seen = false;
    while (true) {
        if (!first_parameter_seen) {
            next = peek_next_token(parser);
            if (next.type == ')') {
                eat_token(parser); 
                break;
            }
        }

        parser->parsing_parameter_type = true;   // ast.Code or e.g ast.Expr<T> takes code only as the type of a parameter
        AstDeclaration *decl = unnamed ? parse_unnamed_parameter(parser, func_defn->parameters.count) : parse_declaration(parser);
        parser->parsing_parameter_type = false;
        if (!decl) {
            return false;
        }

        if (decl->flags & (DECLARATION_INFER | DECLARATION_TYPED)) {
            if (!func_defn->has_default_parameters) {
                func_defn->default_parameter_index = func_defn->parameters.count;
                func_defn->has_default_parameters = true;
            }
        }
        else {
            if (func_defn->has_default_parameters) {
                AstIdentifier *ident0 = ((AstIdentifier **)decl->idents.items)[0];
                AstIdentifier *defaultParam = ((AstIdentifier **)func_defn->parameters.items)[func_defn->default_parameter_index];
                if (ident0->type && ident0->type->kind == TYPE_VARIADIC) {
                    report_error_ast(parser, LABEL_ERROR, (Ast *) ident0->decl, "Variadic parameters must appear before default parameters");
                } else {
                    report_error_ast(parser, LABEL_ERROR, (Ast *) ident0->decl, "Normal parameters must appear before default parameters");
                }
                report_error_ast(parser, LABEL_HINT, (Ast *) defaultParam->decl, "Put it before this default parameter");
                return false;
            }
        }

        if (decl->flags & DECLARATION_CONSTANT) {
            report_error_ast(parser, LABEL_ERROR, (Ast *) decl, "Constants are not allowed as function arguments");
            return false;
        }

        first_parameter_seen = true;

        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *param = ((AstIdentifier **)decl->idents.items)[i];
            da_append(&func_defn->parameters, param);
        }

        next = peek_next_token(parser);
        if (next.type == ')') {
            eat_token(parser); 
            break;
        }

        if (next.type != ',') {
            report_error_token(parser, LABEL_ERROR, next, "Expected a ',' between parameters");
            return false;
        }

        eat_token(parser);
    }
    func_defn->parser_is_inside_parameter_list = false;
    parser->inside_parameter_list = func_defn->parent_function && func_defn->parent_function->parser_is_inside_parameter_list;

    return true;
}

bool parse_function_return_types(Parser *parser, AstFunctionDefn *func_defn) {
    // TODO(jsd): Handle case where the return type is a function
    Token next = peek_next_token(parser);
    
    bool return_types_wrapped_in_parenthesis = false;

    if (next.type == TOKEN_RIGHT_ARROW) {
        eat_token(parser);

        while (true) {
            next = peek_next_token(parser);

            if (next.type == '(' && !return_types_wrapped_in_parenthesis) {
                eat_token(parser);
                // next = peek_next_token(parser);
                return_types_wrapped_in_parenthesis = true;
            }

            Span written = {0};
            Type *return_type = parse_written_type(parser, &written);
            if (!return_type) {
                return false;
            }
            da_append(&func_defn->return_types, return_type);
            da_append(&func_defn->written_returns, written);

            next = peek_next_token(parser);

            if (next.type == ',') {

                if (parser->inside_parameter_list && !return_types_wrapped_in_parenthesis) {
                    // Stop parsing return types as the next thing will be a parameter rather than a return type.
                    // This is needed to prevent this ambigious case:
                    //
                    // foo :: (fn1: () -> void, fn2: () -> void)
                    //                          ^~~~
                    // Here 'fn2' would look like a return type while its actually the next parameter in the list.
                    // So we require a set of parenthesis around return types
                    break;
                }

                eat_token(parser);
                continue;
            }
            else if (return_types_wrapped_in_parenthesis && next.type == ')') {
                eat_token(parser);
                break;
            }
            else {
                break;
            }
        }
    } else {
        // Make void the return type
        Type *void_type = primitive_type(PRIMITIVE_VOID);
        da_append(&func_defn->return_types, void_type);
    }

    return true;
}

AstFunctionDefn *new_function_defn(Parser *parser) {
    AstFunctionDefn *func_defn = ast_allocate(parser, sizeof(AstFunctionDefn));
    func_defn->parameters   = da_init(2, sizeof(AstIdentifier *));
    func_defn->return_types = da_init(2, sizeof(Type *));
    func_defn->written_returns = da_init(2, sizeof(Span));
    func_defn->parent_function = parser->enclosing_function;
    func_defn->is_lambda = true;

    return func_defn;
}

TypeFunction *parse_function_signature(Parser *parser) {
    AstFunctionDefn *func_defn = new_function_defn(parser); 

    bool ok = parse_parameter_list(parser, func_defn);
    if (!ok) return NULL;

    ok = parse_function_return_types(parser, func_defn);
    if (!ok) return NULL;

    Token signature_end_token = peek_next_token(parser);

    close_block(parser);

    func_defn->head.head.kind   = AST_FUNCTION_DEFN;
    func_defn->head.head.file   = parser->current_file;
    func_defn->head.head.start  = func_defn->paren_start_token.start;
    func_defn->head.head.end    = signature_end_token.end;
    func_defn->is_extern   = false;
    func_defn->is_method   = false;
    func_defn->is_lambda   = true;
    func_defn->num_bytes_locals       = 0;
    func_defn->num_bytes_temporaries  = 0;
    func_defn->base_ptr               = 0;
    func_defn->temp_ptr               = 0;

    TypeFunction *func_type    = ast_allocate(parser, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.file  = parser->current_file;
    func_type->head.head.start = func_defn->head.head.start;
    func_type->head.head.end   = func_defn->head.head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;

    AstIdentifier *ident = generate_identifier(parser, "lambda", (Type *) func_type, IDENTIFIER_IS_NAME_OF_FUNCTION);
    func_defn->identifier = ident;

    return func_type;
}

// parse_type(), and where the type is written
Type *parse_written_type(Parser *parser, Span *written) {
    Token first = peek_next_token(parser);
    Type *type = parse_type(parser);
    if (!type) return NULL;
    written->start = first.start;
    written->end   = peek_token(parser, -1).end;
    // The type ends with the first > of a >> that closes it and a list around it, e.g List<int> of f<List<int>>(x)
    if (parser->split_shift_right_token == parser->current_token_index + 1) {
        written->end = peek_next_token(parser).start;
        written->end.input_idx++;
        written->end.col++;
    }
    return type;
}

Type *parse_type(Parser *parser) {
    Token next = peek_next_token(parser);
    bool parameter_type = parser->parsing_parameter_type;
    parser->parsing_parameter_type = false;

    if (is_old_type_directive(parser, 0)) {
        report_error_token(parser, LABEL_ERROR, next, "#type(...) is written eval now, e.g buffer: eval pickType(); or Buffer :: eval pickType();");
        return NULL;
    }

    // eval expr: a *Type known while compiling, as a type. typeof(expr): the type of the expression
    if (next.type == TOKEN_EVAL || next.type == TOKEN_TYPEOF) {
        AstExpr *run = NULL;
        AstTypeof *of = NULL;
        if (next.type == TOKEN_EVAL) run = parse_run(parser);
        else                         of  = parse_typeof(parser);
        if (!run && !of) return NULL;
        TypeFromValue *type = ast_allocate(parser, sizeof(TypeFromValue));
        type->head.head.kind  = AST_TYPE;
        type->head.head.file  = parser->current_file;
        type->head.head.start = next.start;
        type->head.head.end   = run ? run->head.end : of->head.head.end;
        type->head.kind       = TYPE_FROM_VALUE;
        type->run             = (AstRun *)run;
        type->of              = of ? of->expr : NULL;
        return (Type *)type;
    }

    // null as a type, the type of the literal null, e.g operator == :: <T>(a: ?T, b: null) -> bool
    if (next.type == TOKEN_LITERAL_NULL) {
        eat_token(parser);
        return (Type *)type_defn_null_ptr;
    }

    if (is_primitive_type_token(next)) {
        eat_token(parser);
        TypePrimitive *ti = type_alloc(&parser->type_table, sizeof(TypePrimitive));
        TypePrimitive *primitive = &primitive_types[(next.type - TOKEN_TYPE_UINT) + 1]; // +1 to skip over invalid kind
        memcpy(ti, primitive, sizeof(TypePrimitive));
        ti->head.head.kind  = AST_TYPE;
        ti->head.head.file  = parser->current_file;
        ti->head.head.start = next.start;
        ti->head.head.end   = next.end;
        return (Type *)(ti);
    }

    if (next.type == TOKEN_STRING) {
        eat_token(parser);
        TypeString *type_string = ast_allocate(parser, sizeof(TypeString));

        type_string->head.head.kind  = AST_TYPE;
        type_string->head.head.file  = parser->current_file;
        type_string->head.head.start = next.start;
        type_string->head.head.end   = next.end;
        type_string->head.kind       = TYPE_STRING;
        type_string->head.size       = 16;
        type_string->struct_defn     = NULL; // Is added in typechecking

        return (Type *) type_string;
    }

    if (next.type == TOKEN_ANY) {
        eat_token(parser);
        Token any_token = next;

        TypeAny *any = ast_allocate(parser, sizeof(TypeAny));
        any->head.head.kind  = AST_TYPE;
        any->head.head.file  = parser->current_file;
        any->head.head.start = any_token.start;
        any->head.head.end   = any_token.end;
        any->head.kind       = TYPE_ANY;
        any->head.size       = 16;
        any->struct_defn     = NULL; // Is added in typechecking

        return (Type *)(any);
    }

    // ast.Code: a parameter that takes the code of its argument, see TypeCode. ast.Expr<T> or another node
    // of an expression, e.g ast.FunctionCall, takes code that must be that node. Which nodes are code is known when it is
    // resolved. Code is taken by a file that imports ast, e.g 'import ast;' or 'import ast as a;' for a.Code
    char *ast_name = parameter_type ? ast_import_name(parser) : NULL;
    bool  is_qualified = parameter_type && next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '.' &&
                         peek_token(parser, 2).type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 3).type != '.';
    bool  is_node = is_qualified && ast_name && strcmp(next.as_value.value.identifier.name, ast_name) == 0;
    if (is_qualified && !is_node && strcmp(next.as_value.value.identifier.name, "ast") == 0 && !is_ast_namespace_file(parser)) {
        char *node_name = peek_token(parser, 2).as_value.value.identifier.name;
        report_error_token(parser, LABEL_ERROR, next, "A parameter of ast.%s takes code, which needs ast to be imported", node_name);
        if (ast_name) report_error_ast(parser, LABEL_HINT, NULL, "ast is imported as %s here, so write %s.%s", ast_name, ast_name, node_name);
        else          report_error_ast(parser, LABEL_HINT, NULL, "Write 'import ast;' at the top of the file");
        return NULL;
    }
    if (is_node) {
        add_referenced_root(parser, "ast");
        eat_token(parser);
        eat_token(parser);
        Token name_token = peek_next_token(parser);
        char *node_name = name_token.as_value.value.identifier.name;
        eat_token(parser);
        TypeCode *code = type_alloc(&parser->type_table, sizeof(TypeCode));
        code->node_name = node_name;
        code->name_end  = name_token.end;
        code->head.head.kind  = AST_TYPE;
        code->head.head.file  = parser->current_file;
        code->head.head.start = next.start;
        code->head.kind       = TYPE_CODE;
        code->head.size       = 0;
        if (peek_next_token(parser).type == '<' && strcmp(node_name, "Code") == 0) {   // new
            report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "ast.Code takes any code, so it has no type");
            report_error_ast(parser, LABEL_HINT, NULL, "An expression of a type is an ast.Expr<T>, e.g (c: ast.Expr<bool>)");
            return NULL;
        }
        if (peek_next_token(parser).type == '<') {
            eat_token(parser);
            code->of = parse_type(parser);
            if (!code->of) return NULL;
            Token close = peek_next_token(parser);
            if (close.type == TOKEN_BITWISE_SHIFT_RIGHT && parser->split_shift_right_token == parser->current_token_index + 1) {
                parser->split_shift_right_token = 0;   // The second > of ast.Expr<List<int>>
                eat_token(parser);
            } else {
                expect(parser, close, '>');
                eat_token(parser);
            }
        }
        code->head.head.end = peek_token(parser, -1).end;
        return (Type *)code;
    }

    if (next.type == TOKEN_STRUCT) return (Type *)parse_anonymous_struct_type(parser);
    if (next.type == TOKEN_ENUM)   return (Type *)parse_anonymous_enum_type(parser);

    // A qualified type name e.g math.Vec2 or game.physics.Body<int>
    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '.' && peek_token(parser, 2).type == TOKEN_LITERAL_IDENTIFIER) {
        add_referenced_root(parser, next.as_value.value.identifier.name);
        char *name = parse_dotted_name(parser);
        if (!name) return NULL;

        if (peek_next_token(parser).type == '<' && scan_type_arguments(parser, 0) != -1) {
            TypeGenericInstance *instance = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
            instance->type_args = da_init(1, sizeof(Type *));
            bool ok = parse_type_arguments(parser, &instance->type_args, NULL);
            if (!ok) return NULL;

            instance->head.head.kind  = AST_TYPE;
            instance->head.head.file  = parser->current_file;
            instance->head.head.start = next.start;
            instance->head.head.end   = peek_token(parser, -1).end;
            instance->head.kind       = TYPE_GENERIC_INSTANCE;
            instance->head.name       = name;
            return (Type *)(instance);
        }

        Type *ti = type_alloc(&parser->type_table, sizeof(Type));
        ti->head.kind  = AST_TYPE;
        ti->head.file  = parser->current_file;
        ti->head.start = next.start;
        ti->head.end   = peek_token(parser, -1).end;
        ti->kind       = TYPE_NAME;
        ti->name       = name;
        return ti;
    }

    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '<' && scan_type_arguments(parser, 1) != -1) {
        // Instance of a generic struct e.g List<int>
        eat_token(parser);

        TypeGenericInstance *instance = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
        instance->type_args = da_init(1, sizeof(Type *));

        bool ok = parse_type_arguments(parser, &instance->type_args, NULL);
        if (!ok) return NULL;

        instance->head.head.kind  = AST_TYPE;
        instance->head.head.file  = parser->current_file;
        instance->head.head.start = next.start;
        instance->head.head.end   = ((Token *)parser->lexer->tokens.items)[parser->current_token_index - 1].end;
        instance->head.kind       = TYPE_GENERIC_INSTANCE;
        instance->head.name       = next.as_value.value.identifier.name;
        return (Type *)(instance);
    }

    if (next.type == TOKEN_LITERAL_IDENTIFIER) {
        // Struct or enum
        eat_token(parser);

        Type *ti   = type_alloc(&parser->type_table, sizeof(Type));
        ti->head.kind  = AST_TYPE;
        ti->head.file  = parser->current_file;
        ti->head.start = next.start;
        ti->head.end   = next.end;
        ti->kind       = TYPE_NAME;
        ti->name       = next.as_value.value.identifier.name;
        return ti;
    }

    if (starts_function_defn(parser)) {
        // Function
        TypeFunction *func_type = parse_function_signature(parser);
        if (func_type == NULL) return NULL;

        return (Type *)func_type;
    }

    if (next.type == TOKEN_EXTERN && peek_token(parser, 1).type == '(') {
        // A function of C, e.g extern (ssl: *void) -> i32 for an address of GetProcAddress or dlsym: a call through
        // it is a call of C, like one of an extern function, and it can't be a closure (docs/closures.md)
        eat_token(parser);
        TypeFunction *func_type;
        if (starts_function_defn(parser)) {
            func_type = parse_function_signature(parser);
        } else {
            parser->unnamed_parameters = true;
            func_type = parse_function_signature(parser);
            parser->unnamed_parameters = false;
        }
        if (func_type == NULL) return NULL;
        func_type->node->calling_convention = CALLING_CONV_MSVC;
        func_type->head.head.start = next.start;
        return (Type *)func_type;
    }

    if (next.type == '(') {
        // A function type with only the types of its parameters e.g (T) -> U or (int, string) -> bool
        parser->unnamed_parameters = true;
        TypeFunction *func_type = parse_function_signature(parser);
        parser->unnamed_parameters = false;
        if (func_type == NULL) return NULL;

        return (Type *)func_type;
    }

    if (next.type == '?') {
        // An optional e.g ?int, which is Optional<int> of the standard collections
        eat_token(parser);
        Type *inner = parse_type(parser);
        if (!inner) return NULL;

        TypeGenericInstance *optional = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
        optional->head.head.kind  = AST_TYPE;
        optional->head.head.file  = parser->current_file;
        optional->head.head.start = next.start;
        optional->head.head.end   = inner->head.end;
        optional->head.kind       = TYPE_GENERIC_INSTANCE;
        optional->head.name       = "Optional";
        optional->is_standard     = true;
        optional->type_args       = da_init(1, sizeof(Type *));
        da_append(&optional->type_args, inner);
        return (Type *)optional;
    }

    if (next.type == TOKEN_TRIPLE_DOT) {
        // Variadic parameter
        eat_token(parser);
        Token dots = next;

        Type *type = parse_type(parser);
        if (!type) return NULL;

        TypeVariadic *variadic = type_alloc(&parser->type_table, sizeof(TypeVariadic));
        variadic->head.head.kind  = AST_TYPE;
        variadic->head.head.file  = parser->current_file;
        variadic->head.head.start = dots.start;
        variadic->head.head.end   = type->head.end;
        variadic->head.kind       = TYPE_VARIADIC;
        variadic->head.size       = 16;
        variadic->type            = type;
        variadic->slice           = generate_slice_of(parser, type);

        if (!parser->inside_parameter_list) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)variadic, "Variadic types are only allowed inside a functions parameter list");
            return NULL;
        }

        return (Type *)variadic;
    }

    if (next.type == '*') {
        // Pointer
        Token asterix = next;
        eat_token(parser);

        TypePointer *ptr = type_alloc(&parser->type_table, sizeof(TypePointer));
        
        Type *points_to = parse_type(parser);
        if (!points_to) return NULL;

        ptr->head.head.kind  = AST_TYPE;
        ptr->head.head.file  = parser->current_file;
        ptr->head.head.start = asterix.start;
        ptr->head.head.end   = points_to->head.end;
        ptr->head.kind       = TYPE_POINTER;
        ptr->head.size       = 8;
        ptr->pointer_to      = points_to;

        return (Type *)(ptr);
    }

    if (next.type == '[') {
        // Array
        eat_token(parser);

        Token open_bracket = next;

        AstExpr *capacity_expr = NULL;
        ArrayKind array_kind;

        next = peek_next_token(parser);
        if (next.type == TOKEN_DOUBLE_DOT) {
            eat_token(parser);
            array_kind = ARRAY_DYNAMIC;
            capacity_expr = NULL;
        } else if (next.type == ']') {
            array_kind = ARRAY_SLICE;
            capacity_expr = NULL;
        } else {
            array_kind = ARRAY_FIXED;
            capacity_expr = parse_expression(parser, MIN_PRECEDENCE);
            if (!capacity_expr) return NULL;
        }

        next = peek_next_token(parser);
        if (next.type != ']') {
            report_error_token(parser, LABEL_ERROR, open_bracket, "Expected a closing bracket to match this start bracket here");
            return NULL;
        }
        eat_token(parser);

        Type *elem_type = parse_type(parser);
        if (!elem_type) return NULL;

        // Generate a small struct definition for the array
        TypeStruct *struct_defn = NULL;

        if (array_kind == ARRAY_DYNAMIC) {
            // [..]T is List<T> from the standard collections
            TypeGenericInstance *list = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
            list->head.head.kind  = AST_TYPE;
            list->head.head.file  = parser->current_file;
            list->head.head.start = open_bracket.start;
            list->head.head.end   = elem_type->head.end;
            list->head.kind       = TYPE_GENERIC_INSTANCE;
            list->head.name       = "List";
            list->is_standard     = true;
            list->type_args       = da_init(1, sizeof(Type *));
            da_append(&list->type_args, elem_type);
            return (Type *)list;
        }

        struct_defn = generate_struct_for_slice(parser, elem_type);


        // The actual array type
        TypeArray *array       = ast_allocate(parser, sizeof(TypeArray));
        array->head.head.kind  = AST_TYPE;
        array->head.head.file  = parser->current_file;
        array->head.head.start = open_bracket.start;
        array->head.head.end   = elem_type->head.end;
        array->head.kind       = TYPE_ARRAY;
        array->head.size       = 0; // Size is set later in resolve_type()
        array->array_kind      = array_kind;
        array->elem_type       = elem_type;
        array->struct_defn     = struct_defn;
        array->capacity_expr   = capacity_expr;
        array->capacity        = 0; // Set in typer
        array->count           = 0; // Set in typer

        return (Type *)(array);
    }   

    report_error_token(parser, LABEL_ERROR, next, "Expected a type");
    return NULL;
}

// Returns true if the tokens from the lookahead can only be a type, making 'Name :: <tokens>' a type alias e.g Byte :: u8; IntPtr :: *int;
// Ints :: []int; IntList :: List<int>; Callback :: (x: int) -> int;
// A single name e.g 'Alias :: Point;' could also be a constant, so the typer decides what that is
// #type(...), which is written eval now
static bool is_old_type_directive(Parser *parser, int lookahead) {
    Token name = peek_token(parser, lookahead + 1);
    return peek_token(parser, lookahead).type == '#' && name.type == TOKEN_LITERAL_IDENTIFIER && strcmp(name.as_value.value.identifier.name, "type") == 0;
}

bool starts_type_alias(Parser *parser, int lookahead) {
    Token token = peek_token(parser, lookahead);

    // Inside a type, (...) and * (...) are a method, also without a body, e.g of an interface: area :: () -> f64;
    bool in_type = ((parser->current_scope && parser->current_scope->belongs_to_struct && parser->current_scope->kind == BLOCK_DECLARATIVE) ||
                    parser->current_extend) && !parser->inside_extern_block;
    if (in_type) {
        TokenType after = peek_token(parser, lookahead + 1).type;
        if (token.type == '(' || token.type == '<' || (token.type == '*' && (after == '(' || after == '<'))) return false;
    }

    if (is_primitive_type_token(token))                       return true;
    if (token.type == TOKEN_STRING || token.type == TOKEN_ANY) return true;
    if (is_old_type_directive(parser, lookahead))              return true;   // An error, see parse_type()
    if (token.type == TOKEN_TYPEOF)                           return true;   // e.g Copy :: typeof(original);
    if (token.type == '*')                                    return true; // Dereferencing is never constant, so this is a pointer type
    if (token.type == '?')                                    return true; // An optional e.g MaybeInt :: ?int;

    if (token.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, lookahead + 1).type == '<') {
        int end = scan_type_arguments(parser, lookahead + 1);
        return end != -1 && peek_token(parser, end).type == ';';
    }

    if (token.type == '[') {
        // []int and [..]int, or [4]int unlike the array literal [4]
        Token next = peek_token(parser, lookahead + 1);
        if (next.type == ']' || next.type == TOKEN_DOUBLE_DOT) return true;

        int depth = 0;
        for (int i = lookahead; ; i++) {
            Token t = peek_token(parser, i);
            if (t.type == TOKEN_END || t.type == ';') return false;
            if (t.type == '[') depth += 1;
            if (t.type == ']') {
                depth -= 1;
                if (depth == 0) {
                    Token after = peek_token(parser, i + 1);
                    return after.type == TOKEN_LITERAL_IDENTIFIER || after.type == '*' || after.type == '[' ||
                           after.type == TOKEN_STRING || after.type == TOKEN_ANY || is_primitive_type_token(after);
                }
            }
        }
    }

    if (token.type == '(' && !parser->inside_extern_block && starts_function_defn_at(parser, lookahead)) {
        // A function signature without a body e.g Callback :: (x: int) -> int; In an extern block, that is a declaration of a C function
        int depth = 0;
        for (int i = lookahead; ; i++) {
            Token t = peek_token(parser, i);
            if (t.type == TOKEN_END) return false;
            if (t.type == '(' || t.type == '[') depth += 1;
            if (t.type == ')' || t.type == ']') depth -= 1;
            if (depth == 0 && t.type == '{') return false; // The body of a function
            if (depth == 0 && t.type == ';') return true;
        }
    }

    return false;
}

// Looks ahead from the '<' at the given lookahead and returns the lookahead just after its matching '>',
// or -1 if the tokens cannot be a list of type arguments. Used to tell 'List<int>' apart from a less than comparison
int scan_type_arguments(Parser *parser, int lookahead) {
    assert(peek_token(parser, lookahead).type == '<');

    int depth = 0;
    while (true) {
        Token token = peek_token(parser, lookahead);
        switch ((int) token.type) {
        case '<':                       depth += 1; break;
        case '>':                       depth -= 1; break;
        case TOKEN_BITWISE_SHIFT_RIGHT: depth -= 2; break; // e.g List<List<int>>
        case '#': {   // #type(...), e.g typeInfo<#type(T)>(): anything inside its parentheses
            if (peek_token(parser, lookahead + 1).type != TOKEN_LITERAL_IDENTIFIER || peek_token(parser, lookahead + 2).type != '(') return -1;
            int parens = 0;
            lookahead += 2;
            do {
                TokenType t = peek_token(parser, lookahead).type;
                if (t == TOKEN_END) return -1;
                if (t == '(') parens += 1;
                if (t == ')') parens -= 1;
                lookahead += 1;
            } while (parens > 0);
            continue;
        }
        case TOKEN_LITERAL_IDENTIFIER:
        case TOKEN_LITERAL_INTEGER:
        case TOKEN_STRING:
        case TOKEN_ANY:
        case TOKEN_DOUBLE_DOT:
        case '.':  // A type of a namespace e.g Map<string, fmt.StringBuilder>
        case '*':
        case '?':  // An optional e.g Map<string, ?int>
        case '[':
        case ']':
        case ',':
        case '(':  // A function type e.g Expr<(User) -> bool>
        case ')':
        case TOKEN_RIGHT_ARROW:
            break;
        default:
            if (is_primitive_type_token(token)) break;
            return -1;
        }

        lookahead += 1;
        if (depth <= 0) return lookahead;
    }
}

// Parses the type parameters of a generic struct or function e.g the '<K, V>' in Map :: struct <K, V> {...}
bool parse_type_parameters(Parser *parser, DynamicArray *type_params) {
    Token open = peek_next_token(parser);
    expect(parser, open, '<');
    eat_token(parser);

    while (true) {
        Token param_token = peek_next_token(parser);
        if (param_token.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_token(parser, LABEL_ERROR, param_token, "Expected the name of a type parameter");
            return false;
        }
        eat_token(parser);

        AstIdentifier *param = make_identifier_from_token(parser, param_token, NULL);
        for (int i = 0; i < type_params->count; i++) {
            AstIdentifier *existing = ((AstIdentifier **)type_params->items)[i];
            if (strcmp(existing->name, param->name) == 0) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)param, "Redeclaration of type parameter '%s'", param->name);
                return false;
            }
        }
        da_append(type_params, param);

        Token next = peek_next_token(parser);
        // A constraint: an interface that the type must be, e.g <S: Shape>. See docs/interfaces.md
        if (next.type == ':') {
            eat_token(parser);
            param->constraint = parse_type(parser);
            if (!param->constraint) return false;
            next = peek_next_token(parser);
            // The second '>' of the '>>' of <C: Iterable<int>>, whose first one closed the type arguments of the constraint
            if (next.type == TOKEN_BITWISE_SHIFT_RIGHT && parser->split_shift_right_token == parser->current_token_index + 1) {
                parser->split_shift_right_token = 0;
                eat_token(parser);
                return true;
            }
        }
        if (next.type == ',') {
            eat_token(parser);
            continue;
        }
        if (next.type != '>') {
            report_error_token(parser, LABEL_ERROR, next, "Expected a ',' or '>' in the list of type parameters");
            return false;
        }
        eat_token(parser);
        return true;
    }
}

// Parses the type arguments of a generic struct e.g the '<int, *float>' in Pair<int, *float>. written, if not null,
// gets where each is written
bool parse_type_arguments(Parser *parser, DynamicArray *type_args, DynamicArray *written) {
    Token open = peek_next_token(parser);
    expect(parser, open, '<');
    eat_token(parser);

    while (true) {
        Span at = {0};
        Type *arg = parse_written_type(parser, &at);
        if (!arg) return false;
        da_append(type_args, arg);
        if (written) da_append(written, at);

        Token next = peek_next_token(parser);
        if (next.type == ',') {
            eat_token(parser);
            continue;
        }
        if (next.type == '>') {
            eat_token(parser);
            return true;
        }
        if (next.type == TOKEN_BITWISE_SHIFT_RIGHT) {
            // The '>>' closes both this and an outer list of type arguments e.g List<List<int>>.
            // The inner list eats the first '>' and the outer list eats the token. The token itself is left untouched, as generic functions are parsed more than once
            if (parser->split_shift_right_token == parser->current_token_index + 1) {
                parser->split_shift_right_token = 0;
                eat_token(parser);
            } else {
                parser->split_shift_right_token = parser->current_token_index + 1;
            }
            return true;
        }

        report_error_token(parser, LABEL_ERROR, next, "Expected a ',' or '>' in the list of type arguments");
        return false;
    }
}

AstIdentifier *add_member_to_struct_scope(Parser *parser, AstStruct *struct_defn, AstIdentifier *member) {
    return add_identifier_to_scope(parser, struct_defn->members, member);
}

TypePointer *generate_pointer_to_type(Parser *parser, Type *type) {
    TypePointer *ptr     = ast_allocate(parser, sizeof(TypePointer));
    ptr->head.head.kind  = AST_TYPE;
    ptr->head.head.start = type->head.start;
    ptr->head.head.end   = type->head.end;
    ptr->head.head.file  = parser->current_file;
    ptr->head.kind       = TYPE_POINTER;
    ptr->head.size       = 8;
    ptr->pointer_to      = type;    
    return ptr;
}

TypeArray *generate_slice_of(Parser *parser, Type *type) {
    TypeArray *slice       = ast_allocate(parser, sizeof(TypeArray));
    slice->head.head.kind  = AST_TYPE;
    slice->head.head.file  = type->head.file;
    slice->head.head.start = type->head.start;
    slice->head.head.end   = type->head.end;
    slice->head.head.flags = AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    slice->head.size       = 16;
    slice->head.kind       = TYPE_ARRAY;
    slice->array_kind      = ARRAY_SLICE;
    slice->elem_type       = type;
    slice->node            = NULL;
    slice->struct_defn     = generate_struct_for_slice(parser, type);

    return slice;
}

TypeStruct *generate_struct_for_slice(Parser *parser, Type *type_data) {
    TypeStruct *slice = generate_struct_type_with_data_and_count(parser, type_data, "slice");
    return slice;
}

TypeStruct *generate_struct_type_with_data_and_count(Parser *parser, Type *type_data, char *struct_name) {
    AstStruct *struct_node       = ast_allocate(parser, sizeof(AstStruct));
    struct_node->head.kind       = AST_STRUCT;
    struct_node->head.file       = parser->current_file;
    struct_node->head.flags      = AST_FLAG_COMPILER_GENERATED;
    struct_node->identifier      = NULL;

    struct_node->members        = make_empty_struct_scope(parser, struct_node);
    struct_node->static_members = make_empty_struct_scope(parser, struct_node);
    struct_node->methods        = make_empty_struct_scope(parser, struct_node);

    TypeStruct *struct_defn      = ast_allocate(parser, sizeof(TypeStruct));
    struct_defn->head.head.kind  = AST_TYPE;
    struct_defn->head.head.file  = parser->current_file;
    struct_defn->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    struct_defn->head.head.start = type_data->head.start;
    struct_defn->head.head.end   = type_data->head.end;
    struct_defn->head.kind       = TYPE_STRUCT;
    struct_defn->head.name       = struct_name;
    struct_defn->head.size       = 16;
    struct_defn->alignment       = 8;
    struct_defn->node            = struct_node;

    TypePointer *type_ptr_data     = ast_allocate(parser, sizeof(TypePointer));
    type_ptr_data->head.head.kind  = AST_TYPE;
    type_ptr_data->head.head.file  = parser->current_file;
    type_ptr_data->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    type_ptr_data->head.head.start = type_data->head.start;
    type_ptr_data->head.head.end   = type_data->head.end;
    type_ptr_data->head.kind       = TYPE_POINTER;
    type_ptr_data->head.size       = 8;
    type_ptr_data->pointer_to      = type_data;

    AstIdentifier *data  = generate_identifier(parser, "data", (Type *) type_ptr_data,         IDENTIFIER_IS_STRUCT_MEMBER);
    AstIdentifier *count = generate_identifier(parser, "count", primitive_type(PRIMITIVE_I64), IDENTIFIER_IS_STRUCT_MEMBER);

    data->member_index   = 0;
    data->member_offset  = 0;
    count->member_index  = 1;
    count->member_offset = 8;

    add_member_to_struct_scope(parser, struct_node, data);
    add_member_to_struct_scope(parser, struct_node, count);

    return struct_defn;
}

// The word of a keyword token e.g "int" for TOKEN_TYPE_INT, or NULL if the token is not a keyword
char *keyword_as_name(Parser *parser, Token token) {
    if (token.type == TOKEN_LITERAL_IDENTIFIER || parser->current_file == NULL || parser->current_file->text == NULL) return NULL;

    char *text = parser->current_file->text;
    int start  = token.start.input_idx;
    int end    = token.end.input_idx;
    if (end <= start || !(isalpha((unsigned char) text[start]) || text[start] == '_')) return NULL;
    for (int i = start; i < end; i++) {
        if (!(isalnum((unsigned char) text[i]) || text[i] == '_')) return NULL;
    }

    char *name = malloc(end - start + 1);
    memcpy(name, &text[start], end - start);
    name[end - start] = '\0';
    return name;
}

// Parses the enumerators of an enum, from the '{' to the '}' e.g { open, closed = 5 }
static Token enumerator_name_token(Parser *parser) {
    // A keyword can be the name of an enumerator e.g TypeKind :: enum { int, float, struct }
    Token next = peek_next_token(parser);
    char *keyword = keyword_as_name(parser, next);
    if (keyword) {
        next.type = TOKEN_LITERAL_IDENTIFIER;
        next.as_value.value.identifier.name   = keyword;
        next.as_value.value.identifier.length = (int) strlen(keyword);
    }
    return next;
}

// The values of an enum up to its '}', or of a group, 'expr: Expr { name: Name, binary: Binary }', up to the group's '}'.
// The values of a group are values of the enum, in the order they are written
static bool parse_enum_items(Parser *parser, AstEnum *ast_enum, AstEnumerator *group) {
    Token next = peek_next_token(parser);
    while (next.type != '}' && next.type != TOKEN_END) {
        next = enumerator_name_token(parser);
        if (next.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_token(parser, LABEL_ERROR, next, "Expected name of the enumerator");
            stop_parsing(parser);
            return false;
        }
        eat_token(parser);

        AstEnumerator *etor = (AstEnumerator *)(ast_allocate(parser, sizeof(AstEnumerator)));
        etor->head.kind  = AST_ENUMERATOR;
        etor->head.file  = parser->current_file;
        etor->head.start = next.start;
        etor->head.end   = next.end;
        etor->parent     = ast_enum;
        etor->name       = next.as_value.value.identifier.name; // @Robustness - Should probably do a copy here so that we are not tied to the token array
        etor->group      = group;
        etor->depth      = group ? group->depth + 1 : 0;

        // 'struct: TypeStruct': what a struct whose kind is the value is
        if (peek_next_token(parser).type == ':') {
            eat_token(parser);
            Type *type = parse_type(parser);
            if (!type) return false;
            etor->subtype = type;
            ast_enum->has_subtypes = true;
        }

        if (peek_next_token(parser).type == '{') {
            // 'expr: Expr { ... }': a group of values with a name
            Token open = peek_next_token(parser);
            eat_token(parser);
            etor->is_group = true;
            etor->index    = -1;
            if (!ast_enum->groups.items) ast_enum->groups = da_init(2, sizeof(AstEnumerator *));
            da_append(&ast_enum->groups, etor);
            int before = ast_enum->enumerators.count;
            if (!parse_enum_items(parser, ast_enum, etor)) return false;
            if (ast_enum->enumerators.count == before) {
                report_error_ast(parser, LABEL_ERROR, (Ast *)etor, "The group '%s' has no values", etor->name);
                stop_parsing(parser);
                return false;
            }
            next = peek_next_token(parser);
            if (next.type != '}') {
                report_error_token(parser, LABEL_ERROR, open, "The group '%s' has no '}'", etor->name);
                stop_parsing(parser);
                return false;
            }
            etor->head.end = next.end;
            eat_token(parser);
            if (peek_next_token(parser).type == '=') {
                report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "A group has no value of its own. Give the first value in it a number, e.g %s { a = 100, ... }", etor->name);
                stop_parsing(parser);
                return false;
            }
        } else {
            if (peek_next_token(parser).type == '=') {
                // Explicit value
                eat_token(parser);
                AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
                if (!expr) return false;
                etor->expr = expr;
            }
            etor->index = ast_enum->enumerators.count;
            da_append(&ast_enum->enumerators, etor);
        }

        next = peek_next_token(parser);
        if (next.type == ',' && peek_token(parser, 1).type == '}') {
            // Allow trailing comma
            eat_token(parser);
            next = peek_next_token(parser);
        } else if (next.type == '}') {
            break;
        } else if (next.type == ',') {
            // Fallthrough and parse the next
            eat_token(parser);
            next = peek_next_token(parser);
        } else {
            Token token_missing_comma = peek_token(parser, -1);
            report_error_range(parser, token_missing_comma.end, token_missing_comma.end, "Expected a comma");
            stop_parsing(parser);
            return false;
        }
    }
    return true;
}

bool parse_enumerators(Parser *parser, AstEnum *ast_enum) {
    Token next = peek_next_token(parser);
    expect(parser, next, '{');
    eat_token(parser);

    ast_enum->enumerators = da_init(2, sizeof(AstEnumerator *));
    ast_enum->scope       = parser->current_scope;

    if (!parse_enum_items(parser, ast_enum, NULL)) return false;
    next = peek_next_token(parser);
    expect(parser, next, '}');
    eat_token(parser);
    return true;
}

// Makes the type of an enum. What every enum has, e.g Color.names, is in 'extend enum E' of std/prelude/any.sd
TypeEnum *make_enum_type(Parser *parser, AstEnum *ast_enum, AstIdentifier *ident) {
    TypeEnum *type_enum        = type_alloc(&parser->type_table, sizeof(TypeEnum));
    type_enum->head.head.kind  = AST_TYPE;
    type_enum->head.head.file  = parser->current_file;
    type_enum->head.head.start = ast_enum->head.start;
    type_enum->head.head.end   = ast_enum->head.end;
    type_enum->head.kind       = TYPE_ENUM;
    type_enum->head.name       = ident->name;
    type_enum->node            = ast_enum; // @Improvement - Probably also need to copy over the hashtable of enumerators
    type_enum->identifier      = ast_enum->identifier;
    type_enum->backing_type    = primitive_type(PRIMITIVE_INT); // @Improvement - Support for having a backing integer type

    type_enum->qualified_name = ast_enum->is_anonymous ? NULL : qualified_name(parser, ident->name);
    type_enum->local_identity = ast_enum->is_anonymous ? NULL : local_identity_of(parser, ident->name);

    return type_enum;
}

// An anonymous struct type e.g 'struct { name: string; age: int; }'. Anonymous structs with the same members are the same type.
// The typer gives it its name e.g "struct { name: string; age: int; }" once the members are checked
TypeStruct *parse_anonymous_struct_type(Parser *parser) {
    Token struct_token = peek_next_token(parser);
    expect(parser, struct_token, TOKEN_STRUCT);
    eat_token(parser);

    if (peek_next_token(parser).type == '<') {
        report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "Anonymous structs cannot be generic");
        return NULL;
    }

    AstStruct *struct_defn = ast_allocate(parser, sizeof(AstStruct));
    struct_defn->static_members = make_empty_struct_scope(parser, struct_defn);
    struct_defn->static_members->parent = parser->current_scope;
    struct_defn->type_params    = da_init(1, sizeof(AstIdentifier *));
    struct_defn->instances      = da_init(1, sizeof(TypeStruct *));
    struct_defn->inside_methods = da_init(1, sizeof(AstDeclaration *));
    struct_defn->is_anonymous   = true;

    AstIdentifier *ident = make_identifier_from_string(parser, "struct {...}", NULL);
    ident->head.start = struct_token.start;
    ident->head.end   = struct_token.end;
    ident->flags     |= IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_CONSTANT;
    struct_defn->identifier = ident;

    AstBlock *scope = new_block(parser, BLOCK_DECLARATIVE);
    scope->belongs_to_struct = struct_defn;
    scope = parse_block(parser, scope);
    if (!scope) return NULL;
    close_block(parser);

    for (int i = 0; i < scope->statements.count; i++) {
        Ast *stmt = ((Ast **)scope->statements.items)[i];
        if (stmt->kind == AST_DECLARATION && (((AstDeclaration *)stmt)->flags & DECLARATION_CONSTANT)) {
            report_error_ast(parser, LABEL_ERROR, stmt, "Anonymous structs can only have members, not constants or methods");
            report_error_ast(parser, LABEL_HINT, NULL, "Give the struct a name to give it constants or methods e.g Person :: struct {...}");
            return NULL;
        }
    }

    struct_defn->head.kind  = AST_STRUCT;
    struct_defn->head.file  = parser->current_file;
    struct_defn->head.start = struct_token.start;
    struct_defn->head.end   = scope->head.end;
    struct_defn->members    = scope;
    struct_defn->methods    = make_empty_struct_scope(parser, struct_defn);

    TypeStruct *type_struct      = ast_allocate(parser, sizeof(TypeStruct));
    type_struct->head.head.kind  = AST_TYPE;
    type_struct->head.head.file  = parser->current_file;
    type_struct->head.head.start = struct_defn->head.start;
    type_struct->head.head.end   = struct_defn->head.end;
    type_struct->head.kind       = TYPE_STRUCT;
    type_struct->head.name       = ident->name;
    type_struct->identifier      = ident;
    type_struct->node            = struct_defn;
    ident->type = (Type *)type_struct;

    return type_struct;
}

// An anonymous enum type e.g 'enum { open, closed }'. Anonymous enums with the same enumerators are the same type
TypeEnum *parse_anonymous_enum_type(Parser *parser) {
    Token enum_token = peek_next_token(parser);
    expect(parser, enum_token, TOKEN_ENUM);
    eat_token(parser);

    AstEnum *ast_enum = ast_allocate(parser, sizeof(AstEnum));
    bool ok = parse_enumerators(parser, ast_enum);
    if (!ok) return NULL;

    AstIdentifier *ident = make_identifier_from_string(parser, "enum {...}", NULL);
    ident->head.start = enum_token.start;
    ident->head.end   = enum_token.end;
    ident->flags     |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_NAME_OF_ENUM | IDENTIFIER_IS_RESOLVED;

    ast_enum->head.kind    = AST_ENUM;
    ast_enum->head.file    = parser->current_file;
    ast_enum->head.start   = enum_token.start;
    ast_enum->head.end     = peek_token(parser, -1).end;
    ast_enum->identifier   = ident;
    ast_enum->is_anonymous = true;

    TypeEnum *type_enum = make_enum_type(parser, ast_enum, ident);
    ident->type = (Type *)type_enum;
    return type_enum;
}

// 'enumflags { ... }' declares an enum whose values are flags. 'enum flags { ... }' is the old way to write it, which still
// works, with a warning. The 'enum' or 'enumflags' token is eaten
static bool parse_enum_flags_marker(Parser *parser, Token enum_token, AstEnum *ast_enum) {
    if (enum_token.type == TOKEN_ENUMFLAGS) {
        ast_enum->is_flags = true;
        return true;
    }
    Token flags = peek_next_token(parser);
    if (flags.type == TOKEN_LITERAL_IDENTIFIER && strcmp(flags.as_value.value.identifier.name, "flags") == 0 && peek_token(parser, 1).type == '{') {
        eat_token(parser);
        ast_enum->is_flags = true;
        report_error_token(parser, LABEL_WARNING, enum_token, "'enum flags' is now written 'enumflags'");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g Options :: enumflags { verbose, quiet }");
    }
    return true;
}

AstEnum *parse_enum_defn(Parser *parser) {
    Token ident_token = peek_next_token(parser);
    expect(parser, ident_token, TOKEN_LITERAL_IDENTIFIER);
    eat_token(parser);
    AstIdentifier *ident = make_identifier_from_token(parser, ident_token, NULL); // Type of ident is set later down to refer to the enum it self
    ident->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_NAME_OF_ENUM;

    // Expose the enum as an identifier so enum values can be referenced explicitly using ENUM.value
    // @ScopeRefactoring
    {
        AstIdentifier *existing = add_identifier_to_scope(parser, parser->current_scope, ident);
        if (existing) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)(ident), "Type '%s' already defined", existing->name);
            report_error_ast(parser, LABEL_NOTE, (Ast *)(existing), "Here is the previous definition of '%s'", existing->name);
            return NULL;
        }
    }


    Token next = peek_next_token(parser);
    expect(parser, next, TOKEN_DOUBLE_COLON);
    eat_token(parser);

    Token enum_token = peek_next_token(parser);
    if (enum_token.type != TOKEN_ENUMFLAGS) expect(parser, enum_token, TOKEN_ENUM);
    eat_token(parser);

    AstEnum *ast_enum = (AstEnum *)(ast_allocate(parser, sizeof(AstEnum)));
    if (!parse_enum_flags_marker(parser, enum_token, ast_enum)) return NULL;

    // 'NodeKind :: enum: Node { ... }': the struct it is the kind of, which the subtypes of its values embed
    if (peek_next_token(parser).type == ':') {
        eat_token(parser);
        ast_enum->base = parse_type(parser);
        if (!ast_enum->base) return NULL;
    }

    bool ok = parse_enumerators(parser, ast_enum);
    if (!ok) return NULL;

    ast_enum->head.kind  = AST_ENUM;
    ast_enum->head.file  = parser->current_file;
    ast_enum->head.start = ident->head.start;
    ast_enum->head.end   = peek_token(parser, -1).end;
    ast_enum->identifier = ident;

    TypeEnum *type_enum = make_enum_type(parser, ast_enum, ident);

    ident->type = (Type *)(type_enum);
    ident->flags |= IDENTIFIER_IS_RESOLVED;

    return ast_enum;
}

AstStruct *parse_struct_defn(Parser *parser) {
    Token ident_token = peek_next_token(parser);
    expect(parser, ident_token, TOKEN_LITERAL_IDENTIFIER);
    eat_token(parser);
    AstIdentifier *ident = make_identifier_from_token(parser, ident_token, NULL);

    AstIdentifier *existing_ident = add_identifier_to_scope(parser, parser->current_scope, ident);
    if (existing_ident) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(ident), "Redeclaration of identifier '%s'", existing_ident->name);
        report_error_ast(parser, LABEL_NOTE, (Ast *)(existing_ident), "Here is the previous declaration of '%s'", existing_ident->name);
        return NULL;
    }

    Token next = peek_next_token(parser);
    expect(parser, next, TOKEN_DOUBLE_COLON);
    eat_token(parser);

    Token struct_token = peek_next_token(parser);
    if (struct_token.type != TOKEN_UNION && struct_token.type != TOKEN_INTERFACE) expect(parser, struct_token, TOKEN_STRUCT);
    eat_token(parser);

    AstStruct *struct_defn = (AstStruct *)(ast_allocate(parser, sizeof(AstStruct)));
    struct_defn->is_union       = struct_token.type == TOKEN_UNION;
    struct_defn->is_interface   = struct_token.type == TOKEN_INTERFACE;
    struct_defn->static_members = make_empty_struct_scope(parser, struct_defn);
    struct_defn->static_members->parent = parser->current_scope;
    struct_defn->type_params    = da_init(1, sizeof(AstIdentifier *));
    struct_defn->instances      = da_init(1, sizeof(TypeStruct *));

    // Type parameters of a generic struct e.g List :: struct <T> {...}
    next = peek_next_token(parser);
    if (next.type == '<') {
        bool ok = parse_type_parameters(parser, &struct_defn->type_params);
        if (!ok) return NULL;
    }

    struct_defn->identifier = ident; // Methods declared inside the struct need its name

    AstBlock *scope = new_block(parser, BLOCK_DECLARATIVE);
    scope->belongs_to_struct = struct_defn;
    if (struct_defn->is_union) {
        // The tag comes first, so the member index of a variant is its tag
        AstIdentifier *tag = make_identifier_from_string(parser, "$tag", primitive_type(PRIMITIVE_U32));
        tag->head.start = struct_token.start;
        tag->head.end   = struct_token.end;
        add_union_member(parser, tag, primitive_type(PRIMITIVE_U32));
    }
    if (struct_defn->is_interface) {
        // The value, and the table of the methods of its type for the interface. See docs/interfaces.md
        const char *names[2] = { "$value", "$table" };
        for (int i = 0; i < 2; i++) {
            TypePointer *pointer     = type_alloc(&parser->type_table, sizeof(TypePointer));
            pointer->head.head.kind  = AST_TYPE;
            pointer->head.head.file  = parser->current_file;
            pointer->head.head.start = struct_token.start;
            pointer->head.head.end   = struct_token.end;
            pointer->head.kind       = TYPE_POINTER;
            pointer->head.size       = 8;
            pointer->pointer_to      = primitive_type(PRIMITIVE_VOID);
            AstIdentifier *member = make_identifier_from_string(parser, (char *) names[i], (Type *) pointer);
            member->head.start = struct_token.start;
            member->head.end   = struct_token.end;
            add_union_member(parser, member, (Type *) pointer);
        }
    }
    scope = parse_block(parser, scope);
    if (!scope) return NULL;
    close_block(parser);

    if (struct_defn->is_union && scope->identifiers.count < 2) {
        report_error_token(parser, LABEL_ERROR, struct_token, "A union needs at least one variant");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g Shape :: union { circle: Circle; empty; }");
        return NULL;
    }
    if (struct_defn->is_union && !make_union_kind(parser, struct_defn, scope, struct_token)) return NULL;

    // Methods declared inside the struct are not members. They are checked like methods declared after the struct
    struct_defn->inside_methods = da_init(1, sizeof(AstDeclaration *));
    for (int i = 0; i < scope->statements.count; i++) {
        Ast *stmt = ((Ast **)scope->statements.items)[i];
        if (stmt->kind != AST_DECLARATION || !(stmt->flags & AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN)) continue;

        AstDeclaration *decl = (AstDeclaration *)stmt;
        for (int j = 0; j < decl->values.count; j++) {
            AstExpr *value = ((AstExpr **)decl->values.items)[j];
            if (value->head.kind == AST_FUNCTION_DEFN && ((AstFunctionDefn *)value)->self_struct == struct_defn) {
                decl->flags &= ~DECLARATION_IS_STRUCT_MEMBER;
                da_append(&struct_defn->inside_methods, decl);
                break;
            }
        }
    }

    struct_defn->head.kind  = AST_STRUCT;
    struct_defn->head.file  = parser->current_file;
    struct_defn->head.start = ident_token.start;
    struct_defn->head.end   = scope->head.end;
    struct_defn->identifier = ident;
    struct_defn->members    = scope;
    struct_defn->methods    = make_empty_struct_scope(parser, struct_defn);

    if (scope->identifiers.count == 0) {
        struct_defn->is_static_struct = true;
        // report_error_ast(parser, LABEL_ERROR, (Ast *)(struct_defn), "Structs must have atleast one member");
        // return NULL;
    }

    TypeStruct *type_struct      = ast_allocate(parser, sizeof(TypeStruct));
    type_struct->head.head.kind  = AST_TYPE;
    type_struct->head.head.file  = parser->current_file;
    type_struct->head.head.start = struct_defn->head.start;
    type_struct->head.head.end   = struct_defn->head.end;
    type_struct->head.kind       = TYPE_STRUCT;
    type_struct->head.name       = ident->name;
    type_struct->identifier      = ident;
    type_struct->node            = struct_defn;
    type_struct->qualified_name  = qualified_name(parser, ident->name);
    type_struct->local_identity  = local_identity_of(parser, ident->name);

    // type_add_user_defined(&parser->type_table, (Type *)(type_struct));

    ident->type = (Type *)type_struct;
    ident->flags |= IDENTIFIER_IS_RESOLVED | IDENTIFIER_IS_NAME_OF_STRUCT | IDENTIFIER_IS_CONSTANT;

    return struct_defn;
}

static bool is_place_expression(AstExpr *lhs) {
    if (lhs->head.kind == AST_LITERAL) return ((AstLiteral *)lhs)->kind == LITERAL_IDENTIFIER;
    return lhs->head.kind == AST_MEMBER_ACCESS || lhs->head.kind == AST_ARRAY_ACCESS || lhs->head.kind == AST_UNARY;
}

static bool is_discard(AstExpr *lhs) {
    return lhs->head.kind == AST_LITERAL && ((AstLiteral *)lhs)->kind == LITERAL_IDENTIFIER && strcmp(((AstLiteral *)lhs)->as.value.identifier.name, "_") == 0;
}

// A value that reads nothing, so it can be assigned after the others, and gets the type of its place, e.g 2 for an f64,
// .open for a Status or {1, 2} for a Point
static bool reads_nothing(AstExpr *value) {
    switch (value->head.kind) {
    case AST_LITERAL:        return ((AstLiteral *)value)->kind != LITERAL_IDENTIFIER;
    case AST_ENUM_LITERAL:   return true;
    case AST_FUNCTION_DEFN:  return true;
    case AST_UNARY:          return reads_nothing(((AstUnary *)value)->expr);
    default:                 return false;
    }
}

// An identifier that the compiler wrote, at the position of 'at'. It isn't in the index
static AstLiteral *generated_identifier_literal(Parser *parser, char *name, Ast *at) {
    AstLiteral *literal = ast_allocate(parser, sizeof(AstLiteral));
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.file  = parser->current_file;
    literal->head.head.start = at->start;
    literal->head.head.end   = at->end;
    literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    literal->kind = LITERAL_IDENTIFIER;
    literal->as.value.identifier.name   = name;
    literal->as.value.identifier.length = (int)strlen(name);
    return literal;
}

// 'a, b = f();', 'x, err = conn.read(buf);' or 'a, b = b, a;': the values are given to places that exist. It is made
// into a block that takes the values first, and then assigns them, so 'a, b = b, a' swaps:
//
//   { $1, $2 := f(); a = $1; b = $2; }
//
// '_' leaves a value out, e.g 'n, _ = conn.read(buf);'
AstBlock *parse_multi_assignment(Parser *parser, AstExpr *first) {
    DynamicArray places = da_init(4, sizeof(AstExpr *));
    da_append(&places, first);
    while (peek_next_token(parser).type == ',') {
        eat_token(parser);
        AstExpr *place = parse_expression(parser, MIN_PRECEDENCE);
        if (!place) return NULL;
        da_append(&places, place);
    }
    for (int i = 0; i < places.count; i++) {
        AstExpr *place = ((AstExpr **)places.items)[i];
        if (!is_place_expression(place)) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)place, "Syntax Error: Only a variable, a member, an element or a '*p' can be given a value");
            return NULL;
        }
    }

    Token op = peek_next_token(parser);
    if (op.type != '=') {
        if (op.type == TOKEN_COLON_EQUAL) {
            report_error_token(parser, LABEL_ERROR, op, "Syntax Error: ':=' declares names, so the names before it can't be members or elements");
        } else if (is_assignment_operator(op)) {
            report_error_token(parser, LABEL_ERROR, op, "Syntax Error: Several places are given values with '=', not '%s'", token_type_to_str(op.type));
        } else {
            report_error_token(parser, LABEL_ERROR, op, "Syntax Error: Expected '=' after the places, e.g a, b = f();");
        }
        return NULL;
    }
    eat_token(parser);

    AstBlock *block = new_block(parser, BLOCK_IMPERATIVE);
    block->head.start = first->head.start;

    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind = AST_DECLARATION;
    decl->head.file = parser->current_file;
    decl->head.flags = AST_FLAG_COMPILER_GENERATED;
    decl->flags     = DECLARATION_INFER;
    decl->idents    = da_init(places.count, sizeof(AstIdentifier *));
    decl->values    = da_init(2, sizeof(AstExpr *));
    decl->values_token_index = parser->current_token_index;
    { int *field = &decl->values_token_index; da_append(&parser->token_index_fields, field); }
    bool ok = parse_expression_list(parser, &decl->values);
    if (!ok) { close_block(parser); return NULL; }
    if (decl->values.count != 1 && decl->values.count != places.count) {
        AstExpr *value = ((AstExpr **)decl->values.items)[0];
        report_error_ast(parser, LABEL_ERROR, (Ast *)value, "%d places are given %d values", places.count, decl->values.count);
        report_error_ast(parser, LABEL_HINT, NULL, "Give each place a value, or call a function that gives %d values", places.count);
        close_block(parser);
        return NULL;
    }
    AstExpr *last = ((AstExpr **)decl->values.items)[decl->values.count - 1];
    decl->head.start = first->head.start;
    decl->head.end   = last->head.end;

    // The value of each place: a name that holds it, or the value itself when it reads nothing
    bool from_call = decl->values.count == 1 && places.count > 1;
    DynamicArray all_values = decl->values;
    decl->values = da_init(all_values.count, sizeof(AstExpr *));
    AstExpr **given = calloc(places.count, sizeof(AstExpr *));
    for (int i = 0; i < places.count; i++) {
        AstExpr *value = ((AstExpr **)all_values.items)[from_call ? 0 : i];
        if (!from_call && reads_nothing(value)) {
            given[i] = value;
            continue;
        }
        char *name = malloc(24);
        snprintf(name, 24, "$value%d.%d", parser->current_file->number, ++parser->current_file->value_count);   // Unique in the program
        AstIdentifier *ident = make_identifier_from_string(parser, name, NULL);
        ident->head.start  = value->head.start;
        ident->head.end    = value->head.end;
        ident->head.flags |= AST_FLAG_COMPILER_GENERATED;
        ident->decl        = decl;
        da_append(&decl->idents, ident);
        if (!from_call || i == 0) da_append(&decl->values, value);
        given[i] = (AstExpr *)generated_identifier_literal(parser, ident->name, (Ast *)ident);
    }
    if (decl->idents.count > 0) {
        if (add_declaration_to_scope(parser, block, decl) != NULL) { close_block(parser); return NULL; }
        da_append(&block->statements, decl);
    }

    for (int i = 0; i < places.count; i++) {
        AstExpr *place = ((AstExpr **)places.items)[i];
        if (is_discard(place)) continue;

        AstAssignment *assign = ast_allocate(parser, sizeof(AstAssignment));
        assign->head.kind  = AST_ASSIGNMENT;
        assign->head.file  = parser->current_file;
        assign->head.start = place->head.start;
        assign->head.end   = last->head.end;
        assign->lhs        = place;
        assign->op         = (AssignOp)'=';
        assign->expr       = given[i];
        da_append(&block->statements, assign);
    }
    free(given);

    block->head.end = last->head.end;
    close_block(parser);
    return block;
}

AstAssignment *parse_assignment(Parser *parser, AstExpr *lhs, Token op_token) {
    assert(is_assignment_operator(op_token));

    bool valid_lhs = false;
    if (lhs->head.kind == AST_LITERAL && ((AstLiteral *)(lhs))->kind == LITERAL_IDENTIFIER) 
        valid_lhs = true;
    if (lhs->head.kind == AST_MEMBER_ACCESS) 
        valid_lhs = true;
    if (lhs->head.kind == AST_ARRAY_ACCESS) 
        valid_lhs = true;
    if (lhs->head.kind == AST_UNARY) 
        valid_lhs = true;

    if (!valid_lhs) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)(lhs), "Invalid expression as left-hand side of assignment");
        return NULL;
    }

    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;

    AstAssignment *assign = (AstAssignment *)(ast_allocate(parser, sizeof(AstAssignment)));
    assign->head.kind     = AST_ASSIGNMENT;
    assign->head.file     = parser->current_file;
    assign->head.start    = lhs->head.start;
    assign->head.end      = expr->head.end;
    assign->lhs           = lhs;
    assign->op            = (AssignOp)(op_token.type);
    assign->expr          = expr;

    return assign;
}

AstFor *parse_for(Parser *parser) {
    ForKind kind = 0;
    AstIdentifier *index = NULL;
    AstIdentifier *iterator = NULL;
    AstExpr       *iterable = NULL;
    bool           is_by_pointer = false;
    Token          asterix = {0};

    Token for_token = peek_next_token(parser);
    eat_token(parser);

    parser->inside_statement_header = true;

    Token next = peek_next_token(parser);

    if (next.type == '*') {
        is_by_pointer = true;
        asterix = next;
        eat_token(parser);
        next = peek_next_token(parser);
    }

    // `for x in xs {...}`
    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == TOKEN_IN) {
        iterator = make_identifier_from_token(parser, next, NULL);

        eat_token(parser);
        eat_token(parser);

        iterable = parse_range_or_normal_expression(parser);
        if (!iterable) return NULL;

        kind = FOR_WITH_NAMED_ITERATOR;
    }

    // `for x, i in xs {...}`
    // `for x, i in 10..20 {...}`
    else if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == ',') {
        iterator = make_identifier_from_token(parser, next, NULL);
        eat_token(parser);
        eat_token(parser);
        
        next = peek_next_token(parser);
        if (next.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_token(parser, LABEL_ERROR, next, "Expected an identifier for the index");
            return NULL;
        }
        eat_token(parser);
        index = make_identifier_from_token(parser, next, NULL);

        next = peek_next_token(parser);
        if (next.type != TOKEN_IN) {
            report_error_token(parser, LABEL_ERROR, next, "Expected the 'in' keyword here");
            return NULL;
        }
        eat_token(parser);

        iterable = parse_range_or_normal_expression(parser);
        if (!iterable) return NULL;
        
        kind = FOR_WITH_NAMED_ITERATOR_AND_INDEX;
    }
    // `for {...}`
    else if (next.type == '{') {
        iterator = NULL;
        iterable = NULL;
        kind = FOR_INFINITY_AND_BEYOND;
    }
    // `for xs {...}` and `for 0..10 {...}`, which don't name the value
    else {
        iterable = parse_range_or_normal_expression(parser);
        if (!iterable) return NULL;

        Token next = peek_next_token(parser);
        if (next.type != '{' ) {
            report_error_range(parser, iterable->head.start, next.end, "Syntax Error: Invalid for-expression");
            return NULL;
        }

        // The loop has an iterator, but without a name that can be written: a loop that uses the values names them,
        // e.g for x in xs
        iterator = make_identifier_from_string(parser, "$it", NULL); // type is set later
        kind = FOR_WITH_EXPR;
    }

    parser->inside_statement_header = false;
    
    int body_token_index = parser->current_token_index;

    AstBlock *body;
    if (iterator || index) {
        // Push down the iterator into the scope of the body
        body = new_block(parser, BLOCK_IMPERATIVE);
        if (iterator) add_identifier_to_scope(parser, body, iterator);
        if (index)    add_identifier_to_scope(parser, body, index);
        
        body = parse_block(parser, body);
        if (!body) return NULL;
        close_block(parser);
    } else {
        body = parse_block(parser, NULL);
        if (!body) return NULL;
    }

    AstFor *ast_for = (AstFor *)(ast_allocate(parser, sizeof(AstFor)));
    ast_for->head.kind = AST_FOR;
    ast_for->head.file = parser->current_file;
    ast_for->head.start = for_token.start;
    ast_for->head.end = body->head.end;
    ast_for->kind = kind;
    ast_for->iterator = iterator;
    ast_for->index = index;
    ast_for->iterable = iterable;
    ast_for->body = body;
    ast_for->is_by_pointer = is_by_pointer;
    ast_for->asterix = asterix;
    ast_for->body_token_index = body_token_index;
    { int *field = &ast_for->body_token_index; da_append(&parser->token_index_fields, field); }

    return ast_for;
}

AstWhile *parse_while(Parser *parser) {
    Token while_token = peek_next_token(parser);
    eat_token(parser);
    assert(while_token.type == TOKEN_WHILE);

    parser->inside_statement_header = true;
    AstExpr *condition = parse_expression(parser, MIN_PRECEDENCE);
    if (!condition) return NULL;
    parser->inside_statement_header = false;
    
    AstBlock *body = parse_block(parser, NULL);
    if (!body) return NULL;

    AstWhile *ast_while = ast_allocate(parser, sizeof(AstWhile));
    ast_while->head.kind = AST_WHILE;
    ast_while->head.file = parser->current_file;
    ast_while->head.start = while_token.start;
    ast_while->head.end = body->head.end;
    ast_while->condition = condition;
    ast_while->body = body;
    ast_while->condition_label = 0;
    ast_while->done_label = 0;

    return ast_while;
}

AstExpr *parse_range_or_normal_expression(Parser *parser) {
    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;

    Token next = peek_next_token(parser);
    if (next.type == TOKEN_DOUBLE_DOT || next.type == TOKEN_TRIPLE_DOT) {
        eat_token(parser);
        AstExpr *end = parse_expression(parser, MIN_PRECEDENCE);
        if (!end) return NULL;

        AstRangeExpr *range_expr = (AstRangeExpr *)(ast_allocate(parser, sizeof(AstRangeExpr)));            
        range_expr->head.head.kind = AST_RANGE_EXPR;
        range_expr->head.head.file = parser->current_file;
        range_expr->head.head.start = expr->head.start;
        range_expr->head.head.end = end->head.end;
        range_expr->start = expr;
        range_expr->end = end;
        range_expr->inclusive = next.type == TOKEN_TRIPLE_DOT;

        return (AstExpr *)(range_expr);
    } else {
        return expr;
    }
}

AstReturn *parse_return(Parser *parser) {
    if (parser->enclosing_function == NULL) {
        report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "Syntax Error: 'return' outside of a function");
        return NULL;
    }

    AstReturn *ast_return = (AstReturn *)(ast_allocate(parser, sizeof(AstReturn)));
    ast_return->values = da_init(2, sizeof(AstExpr *));

    Token return_token = peek_next_token(parser);
    eat_token(parser);

    // 'return' at the end of a block, without its ';'
    if (peek_next_token(parser).type == '}') {
        report_missing_semicolon(parser);
        return NULL;
    }

    while (true) {
        AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
        if (!expr) return NULL;

        da_append(&ast_return->values, expr);

        Token next = peek_next_token(parser);
        if (next.type == ',') {
            eat_token(parser);
            continue;
        } else {
            break;
        }
    }
    
    ast_return->head.kind  = AST_RETURN;
    ast_return->head.file  = parser->current_file;
    ast_return->head.start = return_token.start;
    ast_return->head.end   = ((AstExpr **)ast_return->values.items)[ast_return->values.count - 1]->head.end; // last return value
    ast_return->enclosing_function = parser->enclosing_function;

    return ast_return;
}

AstStructLiteral *parse_struct_literal(Parser *parser) {
    Type *explicit_type = NULL;
    Span  written = {0};
    Token start_token = peek_next_token(parser);
    if (start_token.type == TOKEN_LITERAL_IDENTIFIER || start_token.type == TOKEN_STRUCT) {
        explicit_type = parse_written_type(parser, &written);
        if (!explicit_type) return NULL;
    }
    AstStructLiteral *literal = parse_struct_literal_body(parser, explicit_type, start_token, '{', '}');
    if (literal) literal->written_type = written;
    return literal;
}

// The initializers of a struct literal between the brackets e.g {age: 18} or (name: "id") for the value of an attribute
AstStructLiteral *parse_struct_literal_body(Parser *parser, Type *explicit_type, Token start_token, TokenType open, TokenType close) {
    Token next = peek_next_token(parser);
    expect(parser, next, open);
    eat_token(parser);

    AstStructLiteral *struct_literal = ast_allocate(parser, sizeof(AstStructLiteral));
    struct_literal->initializers     = da_init(2, sizeof(AstStructInitializer*));

    // Parse intializers
    next = peek_next_token(parser);
    AstIdentifier *designator = NULL;
    AstExpr *value            = NULL;
    while (next.type != close && next.type != TOKEN_END) {
        if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '=') {
            report_error_token(parser, LABEL_ERROR, peek_token(parser, 1), "Use ':' instead of '=' to give a member its value in a struct literal");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g Person{age: 18}");
            return NULL;
        }

        // A designated member e.g Person{age: 18}
        if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == ':') {
            eat_token(parser);
            eat_token(parser);

            designator = make_identifier_from_token(parser, next, NULL);
            value      = parse_expression(parser, MIN_PRECEDENCE);
            if (!value) return NULL;
        } else {
            designator = NULL;
            value      = parse_expression(parser, MIN_PRECEDENCE);
            if (!value) return NULL;
        }

        AstStructInitializer *init = ast_allocate(parser, sizeof(AstStructInitializer));
        init->head.kind  = AST_STRUCT_INITIALIZER;
        init->head.file  = parser->current_file;
        init->head.start = designator != NULL ? designator->head.start : value->head.start;
        init->head.end   = value->head.end;
        init->designator = designator;
        init->value      = value;
        da_append(&struct_literal->initializers, init);


        next = peek_next_token(parser);
        if (next.type == ',' && peek_token(parser, 1).type == close) {
            // Allow trailing comma
            eat_token(parser);
        } else if (next.type == close) {
            // Reached end
            break;
        } else {
            expect(parser, next, ',');
            eat_token(parser);
        }
        next = peek_next_token(parser);
    }
    expect(parser, next, close);
    eat_token(parser);

    struct_literal->head.head.kind  = AST_STRUCT_LITERAL;
    struct_literal->head.head.file  = parser->current_file;
    struct_literal->head.head.start = start_token.start;
    struct_literal->head.head.end   = next.end;
    struct_literal->explicit_type   = explicit_type;

    return struct_literal;
}

AstArrayLiteral *parse_array_literal(Parser *parser) {
    Token open_bracket = peek_next_token(parser);
    assert(open_bracket.type == '[');
    eat_token(parser);

    AstArrayLiteral *array_lit = ast_allocate(parser, sizeof(AstArrayLiteral));
    array_lit->expressions     = da_init(4, sizeof(AstExpr *));
    array_lit->keys            = da_init(1, sizeof(AstExpr *));

    Token next = peek_next_token(parser);

    // The empty map literal [:]
    if (next.type == ':' && peek_token(parser, 1).type == ']') {
        eat_token(parser);
        next = peek_next_token(parser);
        array_lit->is_map_literal = true;
    }

    while (next.type != ']' && next.type != TOKEN_END) {
        AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
        if (!expr) return NULL;

        // A map literal e.g ["alice": 31, "bob": 27]. ':' is never a part of an expression, so the first entry decides
        next = peek_next_token(parser);
        if (array_lit->expressions.count == 0 && next.type == ':') {
            array_lit->is_map_literal = true;
        }
        if (array_lit->is_map_literal) {
            if (next.type != ':') {
                report_error_token(parser, LABEL_ERROR, next, "Expected a ':' between the key and the value of the map entry");
                return NULL;
            }
            eat_token(parser);

            AstExpr *value = parse_expression(parser, MIN_PRECEDENCE);
            if (!value) return NULL;

            da_append(&array_lit->keys, expr);
            expr = value;
        }

        da_append(&array_lit->expressions, expr);

        next = peek_next_token(parser);
        if (next.type != ']' && next.type != ',') {
            report_error_token(parser, LABEL_ERROR, next, "Expected a comma here");
            stop_parsing(parser);
        }
        if (next.type == ',') {
            eat_token(parser);
            next = peek_next_token(parser);
            if (next.type == ']') break;
        }

    }
    expect(parser, next, ']');
    eat_token(parser);

    Token close_bracket = next;

    array_lit->head.head.kind  = AST_ARRAY_LITERAL;
    array_lit->head.head.file  = parser->current_file;
    array_lit->head.head.start = open_bracket.start;
    array_lit->head.head.end   = close_bracket.end;

    return array_lit;
}

AstExpr *parse_array_access(Parser *parser, Token open_bracket, AstExpr *left) {
    assert(open_bracket.type == '[');

    AstExpr *index_expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!index_expr) return NULL;

    Token next = peek_next_token(parser);
    if (next.type != ']') {
        report_error_token(parser, LABEL_ERROR, next, "Expected a closing bracket here");
        report_error_token(parser, LABEL_NOTE, open_bracket, "For this open bracket ...");
        return NULL;
    }
    eat_token(parser);

    AstArrayAccess *array_ac      = ast_allocate(parser, sizeof(AstArrayAccess));
    array_ac->head.head.kind      = AST_ARRAY_ACCESS;
    array_ac->head.head.file      = parser->current_file;
    array_ac->head.head.start     = left->head.start;
    array_ac->head.head.end       = next.end;
    array_ac->left           = left;
    array_ac->index_expr          = index_expr;
    array_ac->open_bracket        = open_bracket;
    array_ac->close_bracket       = next;

    return (AstExpr *)(array_ac);
}

// A name that can be called with type arguments e.g max or rows.map
static bool is_callee_name(AstExpr *expr) {
    if (expr->head.kind == AST_LITERAL) return ((AstLiteral *)expr)->kind == LITERAL_IDENTIFIER;
    if (expr->head.kind == AST_MEMBER_ACCESS) {
        AstExpr *right = ((AstMemberAccess *)expr)->right;
        return right->head.kind == AST_LITERAL && ((AstLiteral *)right)->kind == LITERAL_IDENTIFIER;
    }
    return false;
}

AstFunctionCall *parse_function_call(Parser *parser, AstExpr *lhs) {
    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->arguments       = da_init(2, sizeof(AstArgument *));

    if (lhs == NULL || (lhs->head.kind != AST_LITERAL && lhs->head.kind != AST_MEMBER_ACCESS)) {
        report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "Syntax Error: Only a function, by its name, can be called here");
        stop_parsing(parser);
    }

    Token next = peek_next_token(parser);
    expect(parser, next, '('); // Should also be impossible to fail
    call->paren_start_token = next;
    eat_token(parser);

    call->first_positional_argument_index = -1;
    bool first_argument_seen = false;
    parser->inside_argument_list = true;
    while (true) {
        //
        // Parse argument list
        //
        next = peek_next_token(parser);
        if (next.type == ')') {
            eat_token(parser);
            break;
        }

        if (first_argument_seen) {
            if (next.type != ',') {
                report_error_token(parser, LABEL_ERROR, next, "Expected a ',' between arguments");
                return NULL;
            }
            eat_token(parser);
            next = peek_next_token(parser);

            if (next.type == ')') {
                // Allow a trailing comma
                eat_token(parser);
                break;
            }
        }

        AstArgument *arg = ast_allocate(parser, sizeof(AstArgument));
        arg->head.kind = AST_ARGUMENT;
        arg->head.file = parser->current_file;

        if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '=') {
            report_error_token(parser, LABEL_ERROR, peek_token(parser, 1), "Use ':' instead of '=' to give a named argument its value");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g myFunction(foo: 10)");
            return NULL;
        }

        // A named argument e.g myFunction(foo: 10)
        if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == ':') {
            Token ident = next;
            eat_token(parser);
            eat_token(parser);

            arg->ident = make_identifier_from_token(parser, ident, NULL);
            arg->param_index = -1; // Set later in typechecking

            if (!call->has_positional_arguments) {
                call->has_positional_arguments = true;
                call->first_positional_argument_index = call->arguments.count;
            }
        }
        else {
            if (call->has_positional_arguments) {
                AstArgument *pos_arg = ((AstArgument **)call->arguments.items)[call->first_positional_argument_index];
                report_error_token(parser, LABEL_ERROR, next, "Normal arguments needs to be specified before positional arguments");
                report_error_ast(parser, LABEL_HINT, (Ast *) pos_arg, "Put it before this positional argument");
                return NULL;
            }
        }

        AstExpr *value = parse_expression(parser, MIN_PRECEDENCE);
        if (!value) return NULL;

        arg->head.start = arg->ident ? arg->ident->head.start : value->head.start;
        arg->head.end   = value->head.end;
        arg->value      = value;

        da_append(&call->arguments, arg);
        first_argument_seen = true;
    }
    parser->inside_argument_list = false;

    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.file  = parser->current_file;
    call->head.head.start = call->paren_start_token.start;
    call->head.head.end   = next.end;
    call->expression      = lhs;


    return call;
}

// Turns a method declared inside a struct into the same as a method declared outside it, by giving it an implicit 'self' receiver and the type parameters of the struct
// e.g 'get :: method (key: K) -> V' inside Map :: struct <K, V> {...} becomes 'get :: method <K, V>(self: *Map<K, V>, key: K) -> V'.
// 'self' is always a pointer. In a 'method' (not 'method *') the typer makes sure that nothing is changed through it
// The type of an extend block again, as a new copy, e.g raylib.Vector2 or int
static Type *reparse_extend_type(Parser *parser, AstExtend *extend) {
    int saved = parser->current_token_index;
    parser->current_token_index = extend->type_token_index;
    Type *type = parse_type(parser);
    parser->current_token_index = saved;
    return type;
}


bool add_implicit_self(Parser *parser, AstFunctionDefn *method, AstStruct *self_struct) {
    return add_self_parameter(parser, method, self_struct->identifier->name, &self_struct->type_params, NULL);
}

static bool add_self_parameter(Parser *parser, AstFunctionDefn *method, const char *type_name, DynamicArray *type_params, AstExtend *extend) {
    Token at = method->method_token;

    for (int i = 0; i < method->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)method->parameters.items)[i];
        if (strcmp(param->name, "self") == 0) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)param, "'self' is reserved inside methods declared in a struct or an extend block");
            report_error_ast(parser, LABEL_HINT, NULL, "The method already gets 'self' as its receiver. Give the parameter another name");
            return false;
        }
    }

    // The type parameters of the struct become the type parameters of the method
    for (int i = 0; i < type_params->count; i++) {
        AstIdentifier *struct_param = ((AstIdentifier **)type_params->items)[i];

        AstIdentifier *param = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(param, struct_param, sizeof(AstIdentifier));
        da_append(&method->type_params, param);
    }

    // The type of self e.g *Map<K, V>
    Type *struct_type = NULL;
    if (extend && (extend->is_slice || extend->is_flags)) {
        struct_type = reparse_extend_type(parser, extend);   // []T, or F of enum flags
        if (!struct_type) return false;
    } else if (type_params->count > 0) {
        TypeGenericInstance *instance = type_alloc(&parser->type_table, sizeof(TypeGenericInstance));
        instance->head.head.kind  = AST_TYPE;
        instance->head.head.file  = parser->current_file;
        instance->head.head.start = at.start;
        instance->head.head.end   = at.end;
        instance->head.kind       = TYPE_GENERIC_INSTANCE;
        instance->head.name       = (char *)type_name;
        instance->type_args       = da_init(type_params->count, sizeof(Type *));

        for (int i = 0; i < type_params->count; i++) {
            AstIdentifier *struct_param = ((AstIdentifier **)type_params->items)[i];

            Type *arg = type_alloc(&parser->type_table, sizeof(Type));
            arg->head.kind  = AST_TYPE;
            arg->head.file  = parser->current_file;
            arg->head.start = at.start;
            arg->head.end   = at.end;
            arg->kind       = TYPE_NAME;
            arg->name       = struct_param->name;
            da_append(&instance->type_args, arg);
        }
        struct_type = (Type *)instance;
    } else if (extend) {
        struct_type = reparse_extend_type(parser, extend);
        if (!struct_type) return false;
    } else {
        struct_type = type_alloc(&parser->type_table, sizeof(Type));
        struct_type->head.kind  = AST_TYPE;
        struct_type->head.file  = parser->current_file;
        struct_type->head.start = at.start;
        struct_type->head.end   = at.end;
        struct_type->kind       = TYPE_NAME;
        struct_type->name       = (char *)type_name;
    }

    // A slice's methods take it by value: it is a view of the elements already. Enum flags are a number
    if (extend && (extend->is_slice || extend->is_flags)) {
        return add_self_declaration(parser, method, struct_type, at);
    }

    TypePointer *self_type     = type_alloc(&parser->type_table, sizeof(TypePointer));
    self_type->head.head.kind  = AST_TYPE;
    self_type->head.head.file  = parser->current_file;
    self_type->head.head.start = at.start;
    self_type->head.head.end   = at.end;
    self_type->head.kind       = TYPE_POINTER;
    self_type->head.size       = 8;
    self_type->pointer_to      = struct_type;
    return add_self_declaration(parser, method, (Type *)self_type, at);
}

// The parameter 'self' of the type, first of the method
static bool add_self_declaration(Parser *parser, AstFunctionDefn *method, Type *self_type, Token at) {
    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = parser->current_file;
    decl->head.start = at.start;
    decl->head.end   = at.end;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->type       = (Type *)self_type;
    decl->flags      = DECLARATION_TYPED_NO_EXPR | DECLARATION_IS_COMPILER_GENERATED;

    AstIdentifier *self = make_identifier_from_string(parser, "self", (Type *)self_type);
    self->head.start = at.start;
    self->head.end   = at.end;
    self->scope      = method->body;
    self->decl       = decl;
    da_append(&decl->idents, self);

    add_identifier_to_scope(parser, method->body, self);
    da_insert(&method->parameters, self, 0);

    return true;
}

AstFunctionDefn *parse_function_defn(Parser *parser) {
    AstFunctionDefn *func_defn = new_function_defn(parser);
    func_defn->is_lambda = true;
    func_defn->first_token_index = parser->current_token_index;
    { int *field = &func_defn->first_token_index; da_append(&parser->token_index_fields, field); }
    func_defn->type_params = da_init(1, sizeof(AstIdentifier *));
    func_defn->instances   = da_init(1, sizeof(AstFunctionDefn *));

    Token next = peek_next_token(parser);

    // Directly in a struct, a function is a method without 'method', unless it is @static. The flags are of this function
    // only, not of the lambdas in it
    bool implicit  = parser->implicit_method;
    bool is_static = parser->next_is_static;
    parser->implicit_method = false;
    parser->next_is_static  = false;

    bool func_is_method  = false;
    bool self_is_mutable = false;
    bool reparsing_method = parser->reparse_self_struct != NULL || parser->reparse_extend != NULL;
    if (next.type != TOKEN_METHOD && ((implicit && !is_static) || reparsing_method)) {
        func_is_method = true;
        func_defn->method_token = next;
        if (next.type == '*') {
            self_is_mutable = true;   // * (...): a method that changes self
            eat_token(parser);
            next = peek_next_token(parser);
        }
    }
    else if (next.type == TOKEN_METHOD) {
        if (implicit && !is_static) {
            report_error_token(parser, LABEL_ERROR, next, "'method' isn't written inside a type");
            report_error_ast(parser, LABEL_HINT, NULL, "Inside a type, a function is a method: remove 'method'. 'method *' is written '* (...)', and a function of the type is @static");
            return NULL;
        }
        if (is_static) {
            report_error_token(parser, LABEL_ERROR, next, "A @static function isn't a method");
            report_error_ast(parser, LABEL_HINT, NULL, "Leave out 'method', or @static to make it a method");
            return NULL;
        }
        func_defn->method_token = next;
        func_is_method = true;
        eat_token(parser);
        next = peek_next_token(parser);

        if (next.type == '*') {
            // 'method *' gives a mutable self
            self_is_mutable = true;
            eat_token(parser);
            next = peek_next_token(parser);
        }
    }

    // A method declared directly inside a struct gets an implicit 'self'
    AstStruct *self_struct = NULL;
    AstExtend *extend      = NULL;
    if (func_is_method) {
        if (parser->reparse_extend) {
            extend = parser->reparse_extend;
            parser->reparse_extend = NULL;
        }
        else if (parser->reparse_self_struct) {
            self_struct = parser->reparse_self_struct;
            parser->reparse_self_struct = NULL;
        }
        else if (parser->current_scope->belongs_to_struct && parser->current_scope->kind == BLOCK_DECLARATIVE) {
            self_struct = parser->current_scope->belongs_to_struct;
        }
        else if (implicit && parser->current_extend) {
            extend = parser->current_extend;
        }
    }

    // A @static function of an extend block, e.g Point.origin() of 'extend Point { @static origin :: () -> Point {...} }'
    if (is_static && parser->current_extend) {
        func_defn->static_of     = parser->current_extend;
        func_defn->static_target = reparse_extend_type(parser, parser->current_extend);
        if (!func_defn->static_target) return NULL;

        // Of a generic type, e.g extend List<T>, it is one function of the generic struct, with the type parameters of the
        // block first: List.filled<int>(3, 0), or List.filled(3, 0) with them inferred
        DynamicArray *block_params = &parser->current_extend->type_params;
        if (block_params->count > 0) {
            DynamicArray params = da_init(block_params->count + func_defn->type_params.count, sizeof(AstIdentifier *));
            for (int i = 0; i < block_params->count; i++) {
                AstIdentifier *param = ast_allocate(parser, sizeof(AstIdentifier));
                memcpy(param, ((AstIdentifier **)block_params->items)[i], sizeof(AstIdentifier));
                da_append(&params, param);
            }
            for (int i = 0; i < func_defn->type_params.count; i++) da_append(&params, ((AstIdentifier **)func_defn->type_params.items)[i]);
            func_defn->type_params = params;
        }
    }

    if (self_is_mutable && !self_struct && !extend) {
        report_error_token(parser, LABEL_ERROR, func_defn->method_token, "'method *' is only for methods declared inside a struct");
        report_error_ast(parser, LABEL_HINT, NULL, "A method declared outside a struct takes its receiver as the first parameter. Make it a pointer to be able to change it e.g method (p: *Point)");
        return NULL;
    }

    // Type parameters of a generic function e.g max :: <T>(...). A method declared inside a struct can have type parameters of
    // its own e.g the U of 'map :: method <U> (f: (x: T) -> U) -> List<U>', besides those of the struct
    if (next.type == '<') {
        bool ok = parse_type_parameters(parser, &func_defn->type_params);
        if (!ok) return NULL;

        if (extend) {
            for (int i = 0; i < func_defn->type_params.count; i++) {
                AstIdentifier *own = ((AstIdentifier **)func_defn->type_params.items)[i];
                for (int j = 0; j < extend->type_params.count; j++) {
                    AstIdentifier *of_type = ((AstIdentifier **)extend->type_params.items)[j];
                    if (strcmp(own->name, of_type->name) == 0) {
                        report_error_ast(parser, LABEL_ERROR, (Ast *)own, "Type parameter '%s' is already a type parameter of the extend block", own->name);
                        report_error_ast(parser, LABEL_HINT, NULL, "A method of an extend block has the type parameters of the block. Give the method's own type parameter another name");
                        return NULL;
                    }
                }
            }
        }

        if (self_struct) {
            for (int i = 0; i < func_defn->type_params.count; i++) {
                AstIdentifier *own = ((AstIdentifier **)func_defn->type_params.items)[i];
                for (int j = 0; j < self_struct->type_params.count; j++) {
                    AstIdentifier *of_struct = ((AstIdentifier **)self_struct->type_params.items)[j];
                    if (strcmp(own->name, of_struct->name) == 0) {
                        report_error_ast(parser, LABEL_ERROR, (Ast *)own, "Type parameter '%s' is already a type parameter of '%s'", own->name, self_struct->identifier->name);
                        report_error_ast(parser, LABEL_HINT, NULL, "A method declared inside a struct has the type parameters of the struct. Give the method's own type parameter another name");
                        return NULL;
                    }
                }
            }
        }

        // A function constant inside a generic struct has the type parameters of the struct e.g 'make :: (capacity := 2) -> List<T>'
        AstBlock  *around = parser->current_scope;
        AstStruct *constant_of = !func_is_method && around && around->kind == BLOCK_DECLARATIVE ? around->belongs_to_struct : NULL;
        if (constant_of) {
            for (int i = 0; i < func_defn->type_params.count; i++) {
                AstIdentifier *own = ((AstIdentifier **)func_defn->type_params.items)[i];
                for (int j = 0; j < constant_of->type_params.count; j++) {
                    AstIdentifier *of_struct = ((AstIdentifier **)constant_of->type_params.items)[j];
                    if (strcmp(own->name, of_struct->name) == 0) {
                        report_error_ast(parser, LABEL_ERROR, (Ast *)own, "Type parameter '%s' is already a type parameter of '%s'", own->name, constant_of->identifier->name);
                        report_error_ast(parser, LABEL_HINT, NULL, "Leave out <%s>. A function declared inside a generic struct has the type parameters of the struct, as it is used on an instance e.g %s<int>.name(...)", own->name, constant_of->identifier->name);
                        return NULL;
                    }
                }
            }
        }

        if (parser->inside_extern_block) {
            report_error_token(parser, LABEL_ERROR, next, "External C functions cannot be generic");
            return NULL;
        }
    }

    // The body of a method declared inside a struct is not inside the struct's scope, so the members can only be reached through self
    AstBlock *struct_scope = NULL;
    if (self_struct) {
        func_defn->self_struct     = self_struct;
        func_defn->self_is_mutable = self_is_mutable;

        if (parser->current_scope->belongs_to_struct == self_struct) {
            struct_scope = parser->current_scope;
            parser->current_scope = struct_scope->parent;
        }
    }

    parser->enclosing_function = func_defn;

    bool ok = parse_parameter_list(parser, func_defn);
    if (!ok) return NULL;
    for (int i = 0; i < func_defn->parameters.count; i++) {
        AstIdentifier *param = ((AstIdentifier **)func_defn->parameters.items)[i];
        if (param->type && param->type->kind == TYPE_CODE) func_defn->has_code_params = true;   // Copied for each call
    }

    // A method of an interface gets its self after its result: with a body, it is given to the types that implement the
    // interface, and its self is a *Self of the type it is made for
    bool of_interface = self_struct && self_struct->is_interface;
    if (self_struct && !of_interface) {
        ok = add_implicit_self(parser, func_defn, self_struct);
        if (!ok) return NULL;
    }
    if (extend) {
        func_defn->extend_of       = extend;
        func_defn->self_is_mutable = self_is_mutable;
        ok = add_self_parameter(parser, func_defn, extend->type_name, &extend->type_params, extend);
        if (!ok) return NULL;
    }

    if (func_is_method && !of_interface && func_defn->parameters.count == 0) {
        report_error_token(parser, LABEL_ERROR, func_defn->method_token, "Method is missing the receiver type");
        report_error_ast(parser, LABEL_HINT, NULL, "A method declared outside a struct takes its receiver as the first parameter e.g area :: method (r: Rect) -> int");
        return NULL;
    }

    ok = parse_function_return_types(parser, func_defn);
    if (!ok) return NULL;

    if (of_interface) {
        if (peek_next_token(parser).type == '{') {
            func_defn->is_given_method = true;
            DynamicArray none = {0};
            none.item_size = sizeof(AstIdentifier *);
            ok = add_self_parameter(parser, func_defn, "Self", &none, NULL);
        } else {
            ok = add_implicit_self(parser, func_defn, self_struct);
        }
        if (!ok) return NULL;
    }

    func_defn->calling_convention = CALLING_CONV_SAAD;
    if (parser->inside_extern_block) {
        func_defn->calling_convention = CALLING_CONV_MSVC;
        func_defn->is_extern = true;
        func_defn->extern_library = parser->extern_library;
        func_defn->extern_library_path = parser->extern_library_path;
    }

    // A method of an interface has no body: it is a method that the types of the interface have, e.g 'area :: method () -> f64;'
    if (of_interface && !func_defn->is_given_method) {
        func_defn->is_interface_method = true;
        next = peek_next_token(parser);
        expect(parser, next, ';');
        eat_token(parser);
    }

    if (!func_defn->is_extern && !func_defn->is_interface_method) {
        AstBlock *body_parsed = parse_block(parser, func_defn->body); // Here we tell parse_block to explicitly not make a new lexical scope, but instead use our existing function header
        if (!body_parsed) return NULL;
    }

    close_block(parser);
    parser->enclosing_function = parser->enclosing_function ? parser->enclosing_function->parent_function : NULL;
    if (struct_scope) {
        parser->current_scope = struct_scope;
    }

    AstIdentifier *ident = make_identifier_from_string(parser, "lambda", NULL); // The type of the identifier is set to a type representation of this function later down
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;

    func_defn->head.head.kind   = AST_FUNCTION_DEFN;
    func_defn->head.head.file   = parser->current_file;
    func_defn->head.head.start  = func_defn->paren_start_token.start;
    func_defn->head.head.end    = func_defn->body->head.start;
    func_defn->identifier       = ident;
    func_defn->is_method        = func_is_method;
    func_defn->num_bytes_locals       = 0;
    func_defn->num_bytes_temporaries  = 0;
    func_defn->base_ptr               = 0;
    func_defn->temp_ptr               = 0;

    TypeFunction *func_type    = type_alloc(&parser->type_table, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.file  = parser->current_file;
    func_type->head.head.start = func_defn->head.head.start;
    func_type->head.head.end   = func_defn->head.head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;

    // This is later down
    ident->type = (Type *)func_type;

    return func_defn;
}

// Parses a generic function again from its first token, giving a new copy of it to use as an instance. The type parameters
// of the instance are bound in 'scope', which must have the scope of the generic function as its parent
static AstFunctionDefn *parse_short_lambda(Parser *parser);
static AstFunctionDefn *reparse_function(Parser *parser, AstFunctionDefn *generic, AstBlock *scope);

AstFunctionDefn *reparse_generic_function(Parser *parser, AstFunctionDefn *generic, AstBlock *scope) {
    return reparse_function(parser, generic, scope);
}

// Parses a short lambda again, for a copy of its AST e.g to make an expression tree of. 'scope' is the scope around it
AstFunctionDefn *reparse_short_lambda(Parser *parser, AstFunctionDefn *lambda, AstBlock *scope) {
    return reparse_function(parser, lambda, scope);
}

static AstFunctionDefn *parse_enum_constant(Parser *parser);

static AstFunctionDefn *reparse_function(Parser *parser, AstFunctionDefn *generic, AstBlock *scope) {
    int              saved_token_index        = parser->current_token_index;
    AstBlock        *saved_scope              = parser->current_scope;
    AstFile         *saved_file               = parser->current_file;
    AstFunctionDefn *saved_enclosing_function = parser->enclosing_function;
    bool             saved_statement_header   = parser->inside_statement_header;
    bool             saved_parameter_list     = parser->inside_parameter_list;
    bool             saved_argument_list      = parser->inside_argument_list;
    bool             saved_extern_block       = parser->inside_extern_block;
    int              saved_split_token        = parser->split_shift_right_token;

    parser->current_token_index     = generic->first_token_index;
    parser->current_scope           = scope;
    parser->current_file            = generic->head.head.file;
    parser->enclosing_function      = generic->parent_function;
    parser->inside_statement_header = false;
    parser->inside_parameter_list   = false;
    parser->inside_argument_list    = false;
    parser->inside_extern_block     = false;
    parser->split_shift_right_token = 0;
    parser->reparse_self_struct     = generic->self_struct;
    parser->reparse_extend          = generic->extend_of;

    // A @static function of an extend block, e.g of extend List<T>, gets the type parameters of the block again
    AstExtend *saved_extend = parser->current_extend;
    if (generic->static_of) {
        parser->current_extend = generic->static_of;
        parser->next_is_static = true;
    }

    // A syntax error in it was reported when the file was parsed, so it isn't reported again
    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    diagnostics.muted += 1;
    int skipped = parser->skipped_statements;
    AstFunctionDefn *volatile instance = NULL;
    if (setjmp(on_syntax_error) == 0) {
        instance = generic->is_enum_constant ? parse_enum_constant(parser) : generic->is_short_lambda ? parse_short_lambda(parser) : parse_function_defn(parser);
    }
    if (parser->skipped_statements != skipped) instance = NULL; // It isn't whole, so it isn't checked
    diagnostics.muted -= 1;
    parser->syntax_error = saved_syntax_error;
    parser->current_extend          = saved_extend;
    parser->next_is_static          = false;
    parser->reparse_self_struct     = NULL;
    parser->reparse_extend          = NULL;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->enclosing_function      = saved_enclosing_function;
    parser->inside_statement_header = saved_statement_header;
    parser->inside_parameter_list   = saved_parameter_list;
    parser->inside_argument_list    = saved_argument_list;
    parser->inside_extern_block     = saved_extern_block;
    parser->split_shift_right_token = saved_split_token;

    return instance;
}

// Parses the types of an @implements(...) again from its first type, in 'scope', e.g with the type parameters of an
// instance bound. Gives false after a syntax error, which was reported when the file was parsed
bool reparse_type_list(Parser *parser, int token_index, AstBlock *scope, AstFile *file, DynamicArray *types) {
    int       saved_token_index = parser->current_token_index;
    AstBlock *saved_scope       = parser->current_scope;
    AstFile  *saved_file        = parser->current_file;
    int       saved_split_token = parser->split_shift_right_token;

    parser->current_token_index     = token_index;
    parser->current_scope           = scope;
    parser->current_file            = file;
    parser->split_shift_right_token = 0;

    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    diagnostics.muted += 1;
    volatile bool ok = false;
    if (setjmp(on_syntax_error) == 0) {
        while (true) {
            Type *type = parse_type(parser);
            if (!type) break;
            da_append(types, type);
            Token next = peek_next_token(parser);
            if (next.type == ',') { eat_token(parser); continue; }
            ok = next.type == ')';
            break;
        }
    }
    diagnostics.muted -= 1;
    parser->syntax_error = saved_syntax_error;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->split_shift_right_token = saved_split_token;
    return ok;
}

// The body of a for loop parsed again in 'scope', with 'iterator' in its scope. NULL after a syntax error, which was
// reported when the file was parsed
AstBlock *reparse_loop_body(Parser *parser, AstFor *loop, AstBlock *scope, AstFunctionDefn *enclosing, AstIdentifier *iterator) {
    int              saved_token_index = parser->current_token_index;
    AstBlock        *saved_scope       = parser->current_scope;
    AstFile         *saved_file        = parser->current_file;
    AstFunctionDefn *saved_enclosing   = parser->enclosing_function;
    int              saved_split_token = parser->split_shift_right_token;
    bool             saved_header      = parser->inside_statement_header;

    parser->current_token_index     = loop->body_token_index;
    parser->current_scope           = scope;
    parser->current_file            = loop->head.file;
    parser->enclosing_function      = enclosing;
    parser->split_shift_right_token = 0;
    parser->inside_statement_header = false;

    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    diagnostics.muted += 1;
    int skipped = parser->skipped_statements;
    AstBlock *volatile body = NULL;
    if (setjmp(on_syntax_error) == 0) {
        AstBlock *block = new_block(parser, BLOCK_IMPERATIVE);
        if (iterator) add_identifier_to_scope(parser, block, iterator);
        body = parse_block(parser, block);
        close_block(parser);
    }
    if (parser->skipped_statements != skipped) body = NULL;
    diagnostics.muted -= 1;
    parser->syntax_error = saved_syntax_error;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->enclosing_function      = saved_enclosing;
    parser->split_shift_right_token = saved_split_token;
    parser->inside_statement_header = saved_header;
    return body;
}

// The type of an extend block, parsed again in 'scope'
Type *reparse_extend_target(Parser *parser, AstExtend *extend, AstBlock *scope) {
    AstBlock *saved_scope = parser->current_scope;
    AstFile  *saved_file  = parser->current_file;
    parser->current_scope = scope;
    parser->current_file  = extend->file;
    Type *type = reparse_extend_type(parser, extend);
    parser->current_scope = saved_scope;
    parser->current_file  = saved_file;
    return type;
}

// Parses the default values of a member of a generic struct again for an instance of it, as checking an expression changes it.
// The type parameters of the instance are bound in 'scope'
bool reparse_default_values(Parser *parser, AstDeclaration *generic_decl, AstBlock *scope, DynamicArray *values) {
    int       saved_token_index = parser->current_token_index;
    AstBlock *saved_scope       = parser->current_scope;
    AstFile  *saved_file        = parser->current_file;
    int       saved_split_token = parser->split_shift_right_token;

    parser->current_token_index     = generic_decl->values_token_index;
    parser->current_scope           = scope;
    parser->current_file            = generic_decl->head.file;
    parser->split_shift_right_token = 0;

    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    diagnostics.muted += 1;
    volatile bool ok = false;
    if (setjmp(on_syntax_error) == 0) {
        ok = parse_expression_list(parser, values);
    }
    diagnostics.muted -= 1;
    parser->syntax_error = saved_syntax_error;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->split_shift_right_token = saved_split_token;
    return ok;
}

// Parses a constant declared inside a generic struct again for an instance of it e.g 'make :: (capacity := 2) -> List<T>'
// or 'Empty :: List<T>{}'. 'scope' is the members of the instance, below the scope that binds its type parameters, so the
// constant is added to the static members of the instance
AstDeclaration *reparse_struct_constant(Parser *parser, AstDeclaration *generic_decl, AstBlock *scope) {
    int              saved_token_index        = parser->current_token_index;
    AstBlock        *saved_scope              = parser->current_scope;
    AstFile         *saved_file               = parser->current_file;
    AstFunctionDefn *saved_enclosing_function = parser->enclosing_function;
    bool             saved_statement_header   = parser->inside_statement_header;
    bool             saved_parameter_list     = parser->inside_parameter_list;
    bool             saved_argument_list      = parser->inside_argument_list;
    int              saved_split_token        = parser->split_shift_right_token;

    parser->current_token_index     = generic_decl->first_token_index;
    parser->current_scope           = scope;
    parser->current_file            = generic_decl->head.file;
    parser->enclosing_function      = NULL;
    parser->inside_statement_header = false;
    parser->inside_parameter_list   = false;
    parser->inside_argument_list    = false;
    parser->split_shift_right_token = 0;

    // A syntax error in it was reported when the file was parsed, so it isn't reported again
    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    diagnostics.muted += 1;
    int skipped = parser->skipped_statements;
    AstDeclaration *volatile decl = NULL;
    if (setjmp(on_syntax_error) == 0) {
        parser->next_is_static = generic_decl->is_static;   // The attribute is before the tokens that are parsed again
        decl = parse_declaration(parser);
        parser->next_is_static = false;
    }
    if (parser->skipped_statements != skipped) decl = NULL;
    diagnostics.muted -= 1;
    parser->syntax_error = saved_syntax_error;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->enclosing_function      = saved_enclosing_function;
    parser->inside_statement_header = saved_statement_header;
    parser->inside_parameter_list   = saved_parameter_list;
    parser->inside_argument_list    = saved_argument_list;
    parser->split_shift_right_token = saved_split_token;

    return decl;
}

// True if the next token is the first on its line
bool starts_line(Parser *parser) {
    return peek_token(parser, -1).end.line < peek_next_token(parser).start.line;
}

AstSwitch *parse_switch(Parser *parser, bool is_expression) {
    Token switch_token = peek_next_token(parser);
    eat_token(parser);

    AstSwitch *ast_switch  = ast_allocate(parser, sizeof(AstSwitch));
    ast_switch->head.head.kind  = AST_SWITCH;
    ast_switch->head.head.file  = parser->current_file;
    ast_switch->head.head.start = switch_token.start;
    ast_switch->cases      = da_init(4, sizeof(AstCase *));

    // switch v in shape {
    if (peek_next_token(parser).type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == TOKEN_IN) {
        ast_switch->binding = peek_next_token(parser);
        eat_token(parser);
        eat_token(parser);
    }

    ast_switch->is_expression = is_expression;

    if (peek_next_token(parser).type == '{') {
        report_error_token(parser, LABEL_ERROR, switch_token, "A switch needs a value to switch on");
        report_error_ast(parser, LABEL_HINT, NULL, "Use if and else for conditions");
        return NULL;
    }
    parser->inside_statement_header = true;
    ast_switch->subject = parse_expression(parser, MIN_PRECEDENCE);
    parser->inside_statement_header = false;
    if (!ast_switch->subject) return NULL;

    Token open = peek_next_token(parser);
    expect(parser, open, '{');
    eat_token(parser);

    while (true) {
        Token next = peek_next_token(parser);
        if (next.type == '}') {
            eat_token(parser);
            ast_switch->head.head.end = next.end;
            break;
        }

        AstCase *ast_case   = ast_allocate(parser, sizeof(AstCase));
        ast_case->head.kind  = AST_CASE;
        ast_case->head.file  = parser->current_file;
        ast_case->head.start = next.start;
        ast_case->values     = da_init(1, sizeof(AstExpr *));

        if ((next.type == TOKEN_ELSE || next.type == TOKEN_CASE) && !starts_line(parser)) {
            report_error_token(parser, LABEL_ERROR, next, "Each case of a switch goes on its own line");
            return NULL;
        }

        if (next.type == TOKEN_ELSE) {
            eat_token(parser);
            ast_case->is_else = true;
        } else if (next.type == TOKEN_CASE) {
            // One value per case. Cases on the lines right after each other share the block of the last one e.g
            //     case .closed
            //     case .locked { ... }
            while (true) {
                eat_token(parser); // case

                parser->inside_statement_header = true;
                AstExpr *value = parse_range_or_normal_expression(parser);
                parser->inside_statement_header = false;
                if (!value) return NULL;
                da_append(&ast_case->values, value);

                Token after = peek_next_token(parser);
                if (after.type == ',') {
                    report_error_token(parser, LABEL_ERROR, after, "A case has one value");
                    report_error_ast(parser, LABEL_HINT, NULL, "Put the next value in a case on the next line. Cases right after each other share the block");
                    return NULL;
                }
                if (after.type != TOKEN_CASE) break;
                if (!starts_line(parser)) {
                    report_error_token(parser, LABEL_ERROR, after, "Each case of a switch goes on its own line");
                    return NULL;
                }
            }
        } else {
            report_error_token(parser, LABEL_ERROR, next, "Expected a 'case' or an 'else' in the switch");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g switch status { case .open { ... } else { ... } }");
            return NULL;
        }

        if (is_expression) {
            // case 1 => "icecream";
            Token arrow = peek_next_token(parser);
            if (arrow.type != TOKEN_FAT_ARROW) {
                report_error_token(parser, LABEL_ERROR, arrow, "Expected a '=>' and the value of the case");
                report_error_ast(parser, LABEL_HINT, NULL, "e.g choice := switch x { case 1 => \"icecream\"; else => \"mango\"; }");
                return NULL;
            }
            eat_token(parser);

            AstExpr *value = parse_expression(parser, MIN_PRECEDENCE);
            if (!value) return NULL;

            Token semicolon = peek_next_token(parser);
            expect(parser, semicolon, ';');
            eat_token(parser);

            AstSwitchArm *arm = ast_allocate(parser, sizeof(AstSwitchArm));
            arm->head.kind  = AST_SWITCH_ARM;
            arm->head.file  = parser->current_file;
            arm->head.start = value->head.start;
            arm->head.end   = value->head.end;
            arm->value      = value;
            arm->owner      = ast_switch;

            ast_case->block = new_block(parser, BLOCK_IMPERATIVE);
            ast_case->block->head.start = arrow.start;
            ast_case->block->head.end   = semicolon.end;
            da_append(&ast_case->block->statements, arm);
            close_block(parser);
        } else {
            if (peek_next_token(parser).type == TOKEN_FAT_ARROW) {
                report_error_token(parser, LABEL_ERROR, peek_next_token(parser), "Only a switch that gives a value has '=>' cases");
                report_error_ast(parser, LABEL_HINT, NULL, "Give the case a block e.g case 1 { ... }, or use the value e.g x := switch y { case 1 => ...; }");
                return NULL;
            }
            ast_case->block = parse_block(parser, NULL);
            if (!ast_case->block) return NULL;
        }
        ast_case->head.end = ast_case->block->head.end;
        da_append(&ast_switch->cases, ast_case);
    }

    return ast_switch;
}

// A case of an if-then expression: '=> value;' in a block, like a case of a switch expression
static AstCase *make_if_then_case(Parser *parser, AstSwitch *sw, AstExpr *match, AstExpr *value) {
    AstCase *ast_case    = ast_allocate(parser, sizeof(AstCase));
    ast_case->head.kind  = AST_CASE;
    ast_case->head.file  = parser->current_file;
    ast_case->head.start = value->head.start;
    ast_case->head.end   = value->head.end;
    ast_case->values     = da_init(1, sizeof(AstExpr *));
    ast_case->is_else    = match == NULL;
    if (match) da_append(&ast_case->values, match);

    AstSwitchArm *arm = ast_allocate(parser, sizeof(AstSwitchArm));
    arm->head.kind  = AST_SWITCH_ARM;
    arm->head.file  = parser->current_file;
    arm->head.start = value->head.start;
    arm->head.end   = value->head.end;
    arm->value      = value;
    arm->owner      = sw;

    ast_case->block = new_block(parser, BLOCK_IMPERATIVE);
    ast_case->block->head.start = value->head.start;
    ast_case->block->head.end   = value->head.end;
    da_append(&ast_case->block->statements, arm);
    close_block(parser);
    return ast_case;
}

// if c then a else b: the value is a when c is true, else b. It is a switch expression on c, so it is typed and lowered
// like one. 'else if d then ...' is an if-then in the else
static AstExpr *parse_if_then(Parser *parser) {
    Token if_token = peek_next_token(parser);
    eat_token(parser);   // if

    bool saved_header = parser->inside_statement_header;
    parser->inside_statement_header = false;
    AstExpr *condition = parse_expression(parser, MIN_PRECEDENCE);
    if (!condition) return NULL;

    Token then = peek_next_token(parser);
    if (then.type != TOKEN_THEN) {
        report_error_token(parser, LABEL_ERROR, then, "Expected 'then' after the condition of an if that gives a value");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g biggest := if a > b then a else b;");
        return NULL;
    }
    eat_token(parser);
    AstExpr *yes = parse_expression(parser, MIN_PRECEDENCE);
    if (!yes) return NULL;

    Token else_token = peek_next_token(parser);
    if (else_token.type != TOKEN_ELSE) {
        report_error_token(parser, LABEL_ERROR, else_token, "An if-then expression needs an else, the value when the condition is false");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g biggest := if a > b then a else b;");
        return NULL;
    }
    eat_token(parser);
    AstExpr *no = parse_expression(parser, MIN_PRECEDENCE);
    if (!no) return NULL;
    parser->inside_statement_header = saved_header;

    AstSwitch *sw = ast_allocate(parser, sizeof(AstSwitch));
    sw->head.head.kind  = AST_SWITCH;
    sw->head.head.file  = parser->current_file;
    sw->head.head.start = if_token.start;
    sw->head.head.end   = no->head.end;
    sw->subject       = condition;
    sw->binding.type  = TOKEN_NONE;
    sw->cases         = da_init(2, sizeof(AstCase *));
    sw->is_expression = true;
    sw->is_if_then    = true;

    AstLiteral *true_literal = ast_allocate(parser, sizeof(AstLiteral));
    true_literal->head.head.kind  = AST_LITERAL;
    true_literal->head.head.file  = parser->current_file;
    true_literal->head.head.start = then.start;
    true_literal->head.head.end   = then.end;
    true_literal->head.head.flags = AST_FLAG_COMPILER_GENERATED;
    true_literal->kind = LITERAL_BOOLEAN;
    true_literal->as.value.boolean = true;

    AstCase *yes_case = make_if_then_case(parser, sw, (AstExpr *)true_literal, yes);
    da_append(&sw->cases, yes_case);
    AstCase *no_case = make_if_then_case(parser, sw, NULL, no);
    da_append(&sw->cases, no_case);
    return (AstExpr *)sw;
}

AstIf *parse_if(Parser *parser) {
    Token if_token = peek_next_token(parser);
    eat_token(parser);

    parser->inside_statement_header = true;
    AstExpr *condition = parse_expression(parser, MIN_PRECEDENCE);
    parser->inside_statement_header = false;

    if (!condition) return NULL;

    AstBlock *block = parse_block(parser, NULL);
    if (!block) return NULL;

    AstIf *ast_if      = (AstIf *)(ast_allocate(parser, sizeof(AstIf)));
    ast_if->head.kind  = AST_IF;
    ast_if->head.file  = parser->current_file;
    ast_if->head.start = if_token.start;
    ast_if->head.end   = block->head.end;
    ast_if->then_block = block;
    ast_if->condition  = condition;
    ast_if->else_ifs   = da_init(2, sizeof(AstIf *));

    while (true) {
        Token next = peek_next_token(parser);
        if (next.type == TOKEN_ELSE) {
            Token else_token = next;
            eat_token(parser);
            next = peek_next_token(parser);
            if (next.type == TOKEN_IF) {
                eat_token(parser);
                
                parser->inside_statement_header = true;            
                AstExpr *condition = parse_expression(parser, MIN_PRECEDENCE);
                if (!condition) return NULL;
                parser->inside_statement_header = false;
                AstBlock *block = parse_block(parser, NULL);
                if (!block) return NULL;


                AstIf *else_if      = ast_allocate(parser, sizeof(AstIf));
                else_if->head.kind  = AST_IF;
                else_if->head.file  = parser->current_file;
                else_if->head.start = else_token.start;
                else_if->head.end   = block->head.end;
                else_if->then_block = block;
                else_if->condition  = condition;

                da_append(&ast_if->else_ifs, else_if);

                continue; // Look for more else ifs
            }

            AstBlock *else_block = parse_block(parser, NULL);
            if (!else_block) return NULL;

            ast_if->else_block = else_block;
            break;
        }
        break;
    }

    return ast_if;
}

// If 'new(' is followed by a type and ')' or ',', e.g new(Point) or new(game.Player, &arena) or new(*int). Otherwise it is
// new of a value in parentheses, e.g new(Point{1, 2})
static bool new_takes_type(Parser *parser) {
    int k = 1; // After the '('
    Token t = peek_token(parser, k);
    if (t.type == '*' || t.type == '[' || t.type == '?') return true;
    if (is_primitive_type_token(t)) return peek_token(parser, k + 1).type == ')' || peek_token(parser, k + 1).type == ','; // e.g int
    if (t.type != TOKEN_LITERAL_IDENTIFIER) return false;
    k++;
    while (peek_token(parser, k).type == '.' && peek_token(parser, k + 1).type == TOKEN_LITERAL_IDENTIFIER) k += 2;
    TokenType after = peek_token(parser, k).type;
    return after == ')' || after == ',' || after == '<';
}

// A call of a function of the prelude by its name, e.g allocateNew, at the position of 'new'
static AstFunctionCall *prelude_call(Parser *parser, const char *name, Token at) {
    AstLiteral *callee = ast_allocate(parser, sizeof(AstLiteral));
    callee->head.head.kind  = AST_LITERAL;
    callee->head.head.file  = parser->current_file;
    callee->head.head.start = at.start;
    callee->head.head.end   = at.end;
    callee->kind = LITERAL_IDENTIFIER;
    callee->as.value.identifier.name   = (char *)name;
    callee->as.value.identifier.length = (int)strlen(name);

    AstFunctionCall *call = ast_allocate(parser, sizeof(AstFunctionCall));
    call->head.head.kind  = AST_FUNCTION_CALL;
    call->head.head.file  = parser->current_file;
    call->head.head.start = at.start;
    call->head.head.end   = at.end;
    call->expression      = (AstExpr *)callee;
    call->arguments       = da_init(2, sizeof(AstArgument *));
    call->type_args       = da_init(1, sizeof(Type *));
    call->first_positional_argument_index = -1;
    return call;
}

static void add_call_argument(Parser *parser, AstFunctionCall *call, AstExpr *value) {
    AstArgument *arg = ast_allocate(parser, sizeof(AstArgument));
    arg->head.kind  = AST_ARGUMENT;
    arg->head.file  = parser->current_file;
    arg->head.start = value->head.start;
    arg->head.end   = value->head.end;
    arg->value      = value;
    da_append(&call->arguments, arg);
}

// new(T), new(T, allocator) and new value, e.g new Point{1, 2}. They are calls of the prelude: allocateNew<T>(allocator)
// and allocateCopy(value), so the memory comes from an Allocator (the heap when there is none)
AstExpr *parse_new(Parser *parser) {
    Token start_token = peek_next_token(parser);
    expect(parser, start_token, TOKEN_NEW);
    eat_token(parser);

    if (peek_next_token(parser).type == '(' && new_takes_type(parser)) {
        eat_token(parser); // (
        Type *type = parse_type(parser);
        if (!type) return NULL;

        AstFunctionCall *call = prelude_call(parser, "allocateNew", start_token);
        da_append(&call->type_args, type);
        if (peek_next_token(parser).type == ',') {
            eat_token(parser);
            AstExpr *allocator = parse_expression(parser, MIN_PRECEDENCE);
            if (!allocator) return NULL;
            add_call_argument(parser, call, allocator);
        }
        Token close = peek_next_token(parser);
        if (close.type != ')') {
            report_error_token(parser, LABEL_ERROR, close, "Expected a ')' after the type of new, e.g new(Point) or new(Point, &arena)");
            return NULL;
        }
        eat_token(parser);
        call->paren_start_token = close;
        call->head.head.end = close.end;
        return (AstExpr *)call;
    }

    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;

    AstFunctionCall *call = prelude_call(parser, "allocateCopy", start_token);
    add_call_argument(parser, call, expr);
    call->head.head.end = expr->head.end;
    return (AstExpr *)call;
}

AstTypeof *parse_typeof(Parser *parser) {
    Token start_token = peek_next_token(parser);
    expect(parser, start_token, TOKEN_TYPEOF);
    eat_token(parser);

    Token next = peek_next_token(parser);
    expect(parser, next, '(');
    eat_token(parser);

    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;

    next = peek_next_token(parser);
    expect(parser, next, ')');
    eat_token(parser);

    AstTypeof *ast_typeof       = (AstTypeof *)(ast_allocate(parser, sizeof(AstTypeof)));
    ast_typeof->head.head.kind  = AST_TYPEOF;
    ast_typeof->head.head.file  = parser->current_file;
    ast_typeof->head.head.start = start_token.start;
    ast_typeof->head.head.end   = next.end;
    ast_typeof->expr            = expr;

    return ast_typeof;
}

AstSizeof *parse_sizeof(Parser *parser) {
    Token start_token = peek_next_token(parser);
    expect(parser, start_token, TOKEN_SIZEOF);
    eat_token(parser);

    Token next = peek_next_token(parser);
    expect(parser, next, '(');
    eat_token(parser);

    Span written = {0};
    Type *type = parse_written_type(parser, &written);
    if (!type) return NULL;

    next = peek_next_token(parser);
    expect(parser, next, ')');
    eat_token(parser);

    AstSizeof *ast_sizeof       = (AstSizeof *)(ast_allocate(parser, sizeof(AstSizeof)));
    ast_sizeof->head.head.kind  = AST_SIZEOF;
    ast_sizeof->head.head.file  = parser->current_file;
    ast_sizeof->head.head.start = start_token.start;
    ast_sizeof->head.head.end   = next.end;
    ast_sizeof->type            = type;
    ast_sizeof->written_type    = written;

    return ast_sizeof;
}

bool parse_expression_list(Parser *parser, DynamicArray *exprs) {
    Token next = {0};
    while (true) {
        AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
        if (!expr) return false;

        da_append(exprs, expr);

        if (parser->inside_parameter_list) {
            // Prevent parsing the expressions of a function parameter list
            // as being multiple expressions.
            // e.g
            //
            // foo :: (a := 3, b: int) {...}
            //         ^------------- Here we are inside a parameter list and we want the comma to seperate the parameters and not the two expressions 3, b
            //
            break;
        }

        next = peek_next_token(parser);
        if (next.type == ',') {
            eat_token(parser);
            continue;
        }
        break;
    }

    return true;
}

// The name of an operator that a program can declare, e.g "+" of 'operator + :: (a: Vector2, b: Vector2) -> Vector2', or NULL
const char *declarable_operator_name(int token) {
    switch (token) {
    case '+': return "+";
    case '-': return "-";
    case '*': return "*";
    case '/': return "/";
    case '%': return "%";
    case '<': return "<";
    case '>': return ">";
    case TOKEN_LESS_EQUAL:    return "<=";
    case TOKEN_GREATER_EQUAL: return ">=";
    case TOKEN_DOUBLE_EQUAL:  return "==";
    default: return NULL;
    }
}

// An operator of its own e.g 'operator + :: (a: Vector2, b: Vector2) -> Vector2 { ... }'. It is a function, named "operator +",
// which isn't in a scope: a + b of two Vector2 is a call of it, see check_operator_call() in typer.c and docs/operators.md
static AstDeclaration *parse_operator_declaration(Parser *parser, AstDeclaration *decl) {
    Token keyword = peek_next_token(parser);
    eat_token(parser);

    Token op = peek_next_token(parser);
    const char *name = declarable_operator_name(op.type);
    if (op.type == TOKEN_NOT_EQUAL) {
        report_error_token(parser, LABEL_ERROR, op, "'!=' is the opposite of '==', so it can't be declared on its own");
        report_error_ast(parser, LABEL_HINT, NULL, "Declare 'operator ==', which a != b uses too");
        return NULL;
    }
    if (name == NULL) {
        report_error_token(parser, LABEL_ERROR, op, "Expected an operator that can be declared after 'operator', one of + - * / %% < <= > >= ==");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g operator + :: (a: Vector2, b: Vector2) -> Vector2 { ... }");
        return NULL;
    }
    eat_token(parser);

    if (parser->enclosing_function || parser->inside_extern_block || (parser->current_scope && parser->current_scope->belongs_to_struct)) {
        report_error_range(parser, keyword.start, op.end, "An operator is declared at the top of a file, not inside a %s",
            parser->enclosing_function ? "function" : parser->inside_extern_block ? "extern block" : "struct");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g operator %s :: (a: Vector2, b: Vector2) -> Vector2 { ... } after the struct", name);
        return NULL;
    }

    Token colons = peek_next_token(parser);
    if (colons.type != TOKEN_DOUBLE_COLON) {
        report_error_token(parser, LABEL_ERROR, colons, "Expected '::' after 'operator %s'", name);
        report_error_ast(parser, LABEL_HINT, NULL, "e.g operator %s :: (a: Vector2, b: Vector2) -> Vector2 { ... }", name);
        return NULL;
    }
    eat_token(parser);

    Token start = peek_next_token(parser);
    if (start.type == TOKEN_METHOD) {
        report_error_token(parser, LABEL_ERROR, start, "An operator is a function, not a method");
        report_error_ast(parser, LABEL_HINT, NULL, "e.g operator %s :: (a: Vector2, b: Vector2) -> Vector2 { ... }", name);
        return NULL;
    }
    if (start.type != '(' && start.type != '<') {
        report_error_token(parser, LABEL_ERROR, start, "Expected the parameters of the operator, e.g operator %s :: (a: Vector2, b: Vector2) -> Vector2 { ... }", name);
        return NULL;
    }
    AstFunctionDefn *func_defn = parse_function_defn(parser);
    if (func_defn == NULL) return NULL;

    StringBuilder sb = sb_init(16);
    sb_append(&sb, "operator %s", name);

    AstIdentifier *ident = (AstIdentifier *) ast_allocate(parser, sizeof(AstIdentifier));
    ident->head.kind  = AST_IDENTIFIER;
    ident->head.file  = parser->current_file;
    ident->head.start = keyword.start;
    ident->head.end   = op.end;
    ident->name       = sb_to_string(&sb);
    ident->scope      = parser->current_scope;
    ident->decl       = decl;
    ident->type       = func_defn->identifier->type;
    ident->flags     |= func_defn->identifier->flags | IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN;
    da_append(&decl->idents, ident);
    AstExpr *value = (AstExpr *)func_defn;
    da_append(&decl->values, value);

    decl->flags      |= DECLARATION_CONSTANT;
    decl->head.flags |= AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN;
    decl->head.start  = keyword.start;
    decl->head.end    = func_defn->head.head.end;

    func_defn->identifier      = ident;
    func_defn->is_lambda       = false;
    func_defn->operator_token  = op.type;
    func_defn->head.head.start = keyword.start;

    // Not added to a scope: it has no name to be used by, and there may be many operators +. It is found by the types of its operands
    da_append(&parser->operators, func_defn);
    return decl;
}

AstDeclaration *parse_declaration(Parser *parser) {
    AstDeclaration *decl = (AstDeclaration *) ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind = AST_DECLARATION;
    decl->head.file = parser->current_file;

    decl->idents = da_init(2, sizeof(AstIdentifier *));
    decl->values = da_init(2, sizeof(AstExpr *));
    decl->first_token_index = parser->current_token_index; // Instances of generic structs parse their constants again from here
    { int *field = &decl->first_token_index; da_append(&parser->token_index_fields, field); }

    if (peek_next_token(parser).type == TOKEN_OPERATOR) return parse_operator_declaration(parser, decl);

    // Parse the identifiers
    Token next = {0};

    while (true) {
        next = peek_next_token(parser);
        if (next.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_token(parser, LABEL_ERROR, next, "Expected an identifier here");
            return NULL;
        }

        AstIdentifier *ident = make_identifier_from_token(parser, next, NULL);
        ident->decl = decl;
        da_append(&decl->idents, ident);

        if (strcmp(ident->name, "self") == 0) {
            for (AstFunctionDefn *func = parser->enclosing_function; func; func = func->parent_function) {
                if (func->self_struct) {
                    report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "'self' is reserved inside methods declared in a struct");
                    report_error_ast(parser, LABEL_HINT, NULL, "Give it another name");
                    return NULL;
                }
            }
        }

        eat_token(parser);
        next = peek_next_token(parser);
        if (next.type == ',') {
            eat_token(parser);
            continue;
        }

        break;
    }

    // Parse the values
    next = peek_next_token(parser);

    // Infer. e.g. a := b
    if (next.type == TOKEN_COLON_EQUAL) {
        decl->flags |= DECLARATION_INFER;
        eat_token(parser);

        decl->values_token_index = parser->current_token_index; // Instances of generic structs parse the default values of members again
        { int *field = &decl->values_token_index; da_append(&parser->token_index_fields, field); }
        bool ok = parse_expression_list(parser, &decl->values);
        if (!ok || !has_values(parser, decl)) return NULL;
    }
    // Typed. 'a: int = b' or 'a: int'
    else if (next.type == ':') {
        eat_token(parser);

        Type *type = parse_written_type(parser, &decl->written_type);
        if (type == NULL) return NULL;
        decl->type = type;

        next = peek_next_token(parser);

        if (next.type == '=') {
            decl->flags |= DECLARATION_TYPED;
            eat_token(parser);

            decl->values_token_index = parser->current_token_index; // Instances of generic structs parse the default values of members again
            { int *field = &decl->values_token_index; da_append(&parser->token_index_fields, field); }
            bool ok = parse_expression_list(parser, &decl->values);
            if (!ok || !has_values(parser, decl)) return NULL;

        } 
        else {
            decl->flags |= DECLARATION_TYPED_NO_EXPR;
        }

        // Add the type to all of the identifiers
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            ident->type = type;
        }
    }

    // A new type made of another e.g Meters :: newtype f64; It has the values and the operators of f64, but is only equal to itself
    else if (next.type == TOKEN_DOUBLE_COLON && peek_token(parser, 1).type == TOKEN_NEWTYPE) {
        Token newtype_token = peek_token(parser, 1);
        eat_token(parser);
        eat_token(parser);

        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
        if (decl->idents.count != 1) {
            report_error_token(parser, LABEL_ERROR, newtype_token, "A newtype declares one name, e.g Meters :: newtype f64;");
            return NULL;
        }
        if (parser->current_scope->belongs_to_struct) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "A newtype can't be declared inside a struct");
            report_error_ast(parser, LABEL_HINT, NULL, "Declare it at the top of the file, e.g %s :: newtype f64;", ident->name);
            return NULL;
        }

        Type *type = parse_type(parser);
        if (type == NULL) return NULL;

        decl->flags |= DECLARATION_CONSTANT | DECLARATION_TYPE_ALIAS | DECLARATION_NEWTYPE;
        decl->type   = type;
        ident->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_TYPE_ALIAS;
    }

    // Type alias. e.g. Byte :: u8; or IntList :: List<int>;
    else if (next.type == TOKEN_DOUBLE_COLON && decl->idents.count == 1 && starts_type_alias(parser, 1)) {
        eat_token(parser);

        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[0];
        if (parser->current_scope->belongs_to_struct) {
            report_error_ast(parser, LABEL_ERROR, (Ast *)ident, "Type aliases inside structs are not supported yet");
            return NULL;
        }

        Type *type = parse_type(parser);
        if (type == NULL) return NULL;

        decl->flags |= DECLARATION_CONSTANT | DECLARATION_TYPE_ALIAS;
        decl->type   = type;
        ident->flags |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_TYPE_ALIAS;
    }

    // Constant. e.g. A :: 5;
    else if (next.type == TOKEN_DOUBLE_COLON) {
        decl->flags |= DECLARATION_CONSTANT;

        eat_token(parser);
        // A function directly in a struct is a method, unless it is @static
        parser->implicit_method = ((parser->current_scope->belongs_to_struct && parser->current_scope->kind == BLOCK_DECLARATIVE) ||
                                   (parser->current_extend && parser->current_scope == parser->current_file->scope)) &&
                                  !parser->inside_extern_block;
        if (parser->implicit_method && !starts_function_defn(parser)) parser->implicit_method = false;   // Not a function, e.g Max :: 10
        bool ok;
        if (parser->current_extend && parser->current_extend->is_enum && parser->current_scope == parser->current_file->scope &&
            !parser->next_is_static && decl->idents.count == 1 && !starts_function_defn(parser)) {
            // A constant of every enum, e.g count :: E.type.values.count
            AstFunctionDefn *constant = parse_enum_constant(parser);
            ok = constant != NULL;
            if (ok) {
                da_append(&decl->values, constant);
                Token semicolon = peek_next_token(parser);   // Read like a function declaration, which ends without one
                expect(parser, semicolon, ';');
                eat_token(parser);
            }
        } else {
            ok = parse_expression_list(parser, &decl->values);
        }
        parser->implicit_method = false;
        parser->next_is_static  = false;
        if (!ok || !has_values(parser, decl)) return NULL;

        // Mark all the identifiers as constant
        for (int i = 0; i < decl->idents.count; i++) {
            AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
            ident->flags |= IDENTIFIER_IS_CONSTANT;

            // Assign constant functions the name of the constant identifier
            if (i < decl->values.count) {
                AstExpr *expr = ((AstExpr **)decl->values.items)[i];

                if (expr->head.kind == AST_FUNCTION_DEFN) {
                    AstFunctionDefn *func_defn = (AstFunctionDefn *) expr;

                    decl->head.flags |= AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN;

                    // Transfer all identifier info from the function to this constant identifier
                    ident->type = func_defn->identifier->type;
                    ident->flags |= func_defn->identifier->flags | IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN;
                    if (func_defn->is_method) {
                        ident->flags |= IDENTIFIER_IS_STRUCT_METHOD;
                    }
                    if (func_defn->static_of) {
                        ident->flags |= IDENTIFIER_IS_EXTEND_STATIC;
                    }

                    // A function declared inside a struct e.g 'make :: (capacity := 2) -> List<T>'. It is named after the struct
                    if (parser->current_scope->belongs_to_struct && !func_defn->is_method) {
                        func_defn->static_struct = parser->current_scope->belongs_to_struct;
                    }

                    // Bind the function definitions' identifier to this constant identifier
                    func_defn->identifier = ident;
                    func_defn->is_lambda = false;
                    func_defn->head.head.start = ident->head.start; // Make the function appear to start at the identifier instead of the lambda function
                }
            }
        }

    }
    else {
        report_error_token(parser, LABEL_ERROR, next, "Invalid declaration");
        return NULL;
    }

    // Add decl position info
    decl->head.start = ((AstIdentifier **)decl->idents.items)[0]->head.start;                                                        // Pos of first ident
    decl->head.end   = decl->values.count > 0 ? ((AstExpr **)decl->values.items)[decl->values.count - 1]->head.end : decl->type->head.end; // Pos of last value or the type

    if (parser->current_scope->belongs_to_struct) {
        decl->flags |= DECLARATION_IS_STRUCT_MEMBER;
    }

    // Parent each identifier to this declaration
    for (int i = 0; i < decl->idents.count; i++) {
        AstIdentifier *ident = ((AstIdentifier **)decl->idents.items)[i];
        ident->decl = decl;
    }

    // Add the identifiers to the current scope
    if (parser->current_scope) {

        AstIdentifier *existing = NULL;
        if (parser->current_scope->belongs_to_struct && decl->flags & DECLARATION_CONSTANT) {
            existing = add_declaration_to_scope(parser, parser->current_scope->belongs_to_struct->static_members, decl);
        }
        else {
            existing = add_declaration_to_scope(parser, parser->current_scope, decl);
        }

        if (existing != NULL) {
            return NULL;
        }
    
    } else {
        report_error_ast(parser, LABEL_ERROR, (Ast *)decl, "Compiler Error: No scope is present while parsing the following declaration");
        return NULL;
    }

    return decl;
}

AstIdentifier *generate_identifier(Parser *parser, char *ident_name, Type *type, IdentifierFlags flags) {
    assert(type);
    AstIdentifier *ident = make_identifier_from_string(parser, ident_name, type);
    ident->flags |= flags;
    ident->head.flags |= AST_FLAG_COMPILER_GENERATED | AST_FLAG_IS_TYPE_CHECKED;
    return ident;
}

int align_value(int value, int alignment) {
    if (alignment == 0) return value;

    int rem = value % alignment;
    if (rem == 0) return value;
    else {
        if (value < 0) return value - (alignment + rem);
        else           return value + (alignment - rem);
    }
}

int align_up(int value, int alignment) {
    if (alignment <= 0) return value;
    return (value + alignment - 1) / alignment * alignment;
}

AstIdentifier *make_identifier_from_string(Parser *parser, const char *name, Type *type) {
    AstIdentifier *ident = (AstIdentifier *) ast_allocate(parser, sizeof(AstIdentifier));
    ident->head.kind = AST_IDENTIFIER;
    ident->head.file = parser->current_file;
    ident->type      = type;
    ident->name      = (char *)(name);
    ident->scope     = parser->current_scope;

    return ident;
}

AstIdentifier *make_identifier_from_token(Parser *parser, Token ident_token, Type *type) {
    assert(ident_token.type == TOKEN_LITERAL_IDENTIFIER);

    AstIdentifier *ident = (AstIdentifier *) ast_allocate(parser, sizeof(AstIdentifier));
    ident->head.kind  = AST_IDENTIFIER;
    ident->head.file  = parser->current_file;
    ident->head.start = ident_token.start;
    ident->head.end   = ident_token.end;
    ident->type       = type;
    ident->name       = ident_token.as_value.value.identifier.name;
    ident->scope      = parser->current_scope;

    return ident;
}

// Stops parsing the file after a syntax error that was reported: parse_file() returns NULL
//
// insertcode text, see AstInsert
//

static bool is_old_insert(Parser *parser, int lookahead) {
    Token name = peek_token(parser, lookahead + 1);
    return peek_token(parser, lookahead).type == '#' && name.type == TOKEN_LITERAL_IDENTIFIER && strcmp(name.as_value.value.identifier.name, "insert") == 0;
}

static bool is_insert_start(Parser *parser, int lookahead) {
    return is_old_insert(parser, lookahead) || peek_token(parser, lookahead).type == TOKEN_INSERTCODE;
}

static AstInsert *parse_insert(Parser *parser, bool is_statement) {
    Token hash = peek_next_token(parser);
    if (hash.type == '#') {
        report_error_token(parser, LABEL_ERROR, hash, "#insert is written insertcode now, e.g insertcode eval jsonWriter(User);");
        return NULL;
    }
    eat_token(parser);   // insertcode
    // The code is the rest of the expression, like eval: insertcode "x := " + value + ";";
    AstExpr *text = parse_expression(parser, MIN_PRECEDENCE);
    if (!text) return NULL;

    bool in_struct = parser->current_scope && parser->current_scope->belongs_to_struct && parser->current_scope->kind == BLOCK_DECLARATIVE;
    if (is_statement && parser->enclosing_function == NULL && (in_struct || parser->current_extend)) {
        report_error_token(parser, LABEL_ERROR, hash, "insertcode of members, in a struct, isn't there yet");
        report_error_ast(parser, LABEL_HINT, NULL, "Insert the methods at the top of the file in an extend block, e.g insertcode eval jsonMethods(User);");
        return NULL;
    }

    AstInsert *insert = ast_allocate(parser, sizeof(AstInsert));
    insert->head.head.kind  = AST_INSERT;
    insert->head.head.file  = parser->current_file;
    insert->head.head.start = hash.start;
    insert->head.head.end   = text->head.end;
    insert->text         = text;
    insert->is_statement = is_statement;
    insert->scope        = parser->current_scope;
    insert->function     = parser->enclosing_function;
    insert->statements   = da_init(4, sizeof(Ast *));
    insert->is_top_level = is_statement && parser->enclosing_function == NULL;
    if (parser->current_file != parser->generated_file) {
        AstInsert *written = insert;
        da_append(&parser->inserts, written);
    }
    return insert;
}

// Adds the header (comments of where it came from) and the code to build/generated.sd, and lexes the code. Gives the
// index of its first token, or -1. The tokens are placed at their lines in generated.sd
static int lex_generated(Parser *parser, char *text, const char *code, int code_start, int code_line);

int add_generated_code(Parser *parser, AstFile *source, const char *source_path, const char *header, const char *code, const char *footer) {
    // A banner above the first code of each file
    char banner[1200] = "";
    if (source != parser->generated_last_source) {
        snprintf(banner, sizeof(banner), "%s////////////////////////////////////////////////////////////////////////////////\n// %s\n////////////////////////////////////////////////////////////////////////////////\n\n",
                 parser->generated_last_source ? "\n" : "", source_path);
        parser->generated_last_source = source;
    }
    char *full_header = malloc(strlen(banner) + strlen(header) + 1);
    strcpy(full_header, banner);
    strcat(full_header, header);
    header = full_header;
    int header_length = (int) strlen(header);
    int code_length   = (int) strlen(code);
    int footer_length = (int) strlen(footer);
    int needed = parser->generated_length + header_length + code_length + footer_length + 4;
    if (needed > parser->generated_capacity) {
        int capacity = parser->generated_capacity ? parser->generated_capacity : 4096;
        while (capacity < needed) capacity *= 2;
        parser->generated_text = realloc(parser->generated_text, capacity);
        parser->generated_capacity = capacity;
    }
    if (parser->generated_length == 0) {
        const char *top = "// The code of every insertcode of the last build, with where it came from, by file and line. See docs/compile_time.md\n"
                          "// Each piece is compiled where its insertcode is written, in that scope, not here: two pieces may declare the same\n"
                          "// names. This file only holds the text, to read and to step through in a debugger. It is written again by each build\n\n";
        int top_length = (int) strlen(top);
        parser->generated_text = realloc(parser->generated_text, parser->generated_capacity + top_length);
        parser->generated_capacity += top_length;
        memcpy(parser->generated_text, top, top_length);
        parser->generated_length = top_length;
        parser->generated_lines  = 4;
    }
    char *text = parser->generated_text;
    memcpy(text + parser->generated_length, header, header_length);
    parser->generated_length += header_length;
    for (int i = 0; i < header_length; i++) if (header[i] == '\n') parser->generated_lines++;

    int code_start = parser->generated_length;
    int code_line  = parser->generated_lines;   // Lines before the code
    memcpy(text + parser->generated_length, code, code_length);
    parser->generated_length += code_length;
    for (int i = 0; i < code_length; i++) if (code[i] == '\n') parser->generated_lines++;
    if (code_length == 0 || code[code_length - 1] != '\n') { text[parser->generated_length++] = '\n'; parser->generated_lines++; }
    memcpy(text + parser->generated_length, footer, footer_length);
    parser->generated_length += footer_length;
    for (int i = 0; i < footer_length; i++) if (footer[i] == '\n') parser->generated_lines++;
    text[parser->generated_length++] = '\n';
    parser->generated_lines++;
    text[parser->generated_length] = '\0';
    free(full_header);

    // build/generated.sd, which errors in the code point into
    if (parser->last_generated_text == NULL) {   // An editor doesn't write it
        make_directory("build");
        FILE *out = fopen("build/generated.sd", "wb");
        if (out) { fwrite(text, 1, parser->generated_length, out); fclose(out); }
    }
    return lex_generated(parser, text, code, code_start, code_line);
}

// build/generated.sd with the text, and the tokens of the code, which is at code_start in it, at their lines in it
static int lex_generated(Parser *parser, char *text, const char *code, int code_start, int code_line) {
    if (parser->generated_file == NULL) {
        AstFile *file       = ast_allocate(parser, sizeof(AstFile));
        file->head.kind     = AST_FILE;
        char *absolute      = get_absolute_path("build/generated.sd");
        file->absolute_path = absolute ? absolute : "build/generated.sd";
        file->statements    = da_init(1, sizeof(Ast *));
        file->imports       = da_init(1, sizeof(AstImport *));
        file->flattened_function_defns = da_init(4, sizeof(AstFunctionDefn *));
        file->referenced_roots = da_init(1, sizeof(char *));
        file->blocks        = da_init(4, sizeof(AstBlock *));
        AstBlock *scope     = ast_allocate(parser, sizeof(AstBlock));   // Empty: the code sees the names of where it is inserted
        scope->head.kind    = AST_BLOCK;
        scope->head.file    = file;
        scope->kind         = BLOCK_IMPERATIVE;
        scope->statements   = da_init(1, sizeof(Ast *));
        scope->identifiers  = da_init(1, sizeof(AstIdentifier *));
        file->scope         = scope;
        file->is_parsed     = true;
        file->check_state   = 2;
        file->number        = parser->file_number++;
        parser->generated_file = file;
    }
    AstFile *file = parser->generated_file;
    file->text = text;
    if (file->line_starts) { free(file->line_starts); file->line_starts = NULL; file->line_count = 0; }
    for (int i = 0; i < parser->generated_twins.count; i++) {
        AstFile *twin = ((AstFile **)parser->generated_twins.items)[i];
        twin->text = text;
        if (twin->line_starts) { free(twin->line_starts); twin->line_starts = NULL; twin->line_count = 0; }
    }

    // Lex the code alone, and move its tokens to where it is in generated.sd
    char *saved_text = parser->lexer->file_text;
    char *saved_path = parser->lexer->file_path;
    parser->lexer->file_text = (char *) code;
    parser->lexer->file_path = file->absolute_path;
    int first = parser->lexer->tokens.count;
    bool ok = lex_file(parser->lexer);
    parser->lexer->file_text = saved_text;
    parser->lexer->file_path = saved_path;
    if (!ok) return -1;
    Token *tokens = (Token *) parser->lexer->tokens.items;
    for (int i = first; i < parser->lexer->tokens.count; i++) {
        tokens[i].start.line += code_line;  tokens[i].start.input_idx += code_start;
        tokens[i].end.line   += code_line;  tokens[i].end.input_idx   += code_start;
    }
    return first;
}

// For an editor: the code of an insertcode from the last build's build/generated.sd, from code_start to code_end. It isn't
// run, and generated.sd isn't written
int lex_last_generated_code(Parser *parser, int code_start, int code_end) {
    char *text = parser->last_generated_text;
    int code_line = 0;
    for (int i = 0; i < code_start; i++) if (text[i] == '\n') code_line++;
    char *code = malloc(code_end - code_start + 1);
    memcpy(code, text + code_start, code_end - code_start);
    code[code_end - code_start] = '\0';
    int first = lex_generated(parser, text, code, code_start, code_line);
    free(code);
    return first;
}

// Parses the code of an insertcode from its first token: statements into the block the insertcode is in, or an expression
// build/generated.sd as the file of the insertcode sees it: its declarations are that file's, see generated_for
AstFile *generated_twin_of(Parser *parser, AstFile *source) {
    if (source == NULL || source == parser->generated_file || source->generated_for) return source;
    for (int i = 0; i < parser->generated_twins.count; i++) {
        AstFile *twin = ((AstFile **)parser->generated_twins.items)[i];
        if (twin->generated_for == source) return twin;
    }
    AstFile *twin = ast_allocate(parser, sizeof(AstFile));
    *twin = *source;
    twin->generated_for = source;
    twin->absolute_path = parser->generated_file->absolute_path;
    twin->text          = parser->generated_file->text;
    twin->line_starts   = NULL;
    twin->line_count    = 0;
    twin->blocks        = da_init(4, sizeof(AstBlock *));
    twin->statements    = da_init(1, sizeof(Ast *));
    twin->flattened_function_defns = da_init(4, sizeof(AstFunctionDefn *));
    if (parser->generated_twins.capacity == 0) parser->generated_twins = da_init(4, sizeof(AstFile *));
    da_append(&parser->generated_twins, twin);
    return twin;
}

bool parse_inserted_code(Parser *parser, AstInsert *insert, int first_token, AstExpr **expression) {
    int       saved_token_index = parser->current_token_index;
    AstBlock *saved_scope       = parser->current_scope;
    AstFile  *saved_file        = parser->current_file;
    AstFunctionDefn *saved_function = parser->enclosing_function;
    bool saved_header   = parser->inside_statement_header;
    bool saved_argument = parser->inside_argument_list;
    int  saved_split    = parser->split_shift_right_token;

    parser->current_token_index     = first_token;
    parser->current_scope           = insert->scope;
    parser->current_file            = generated_twin_of(parser, insert->head.head.file);
    parser->enclosing_function      = insert->function;
    parser->inside_statement_header = false;
    parser->inside_argument_list    = false;
    parser->split_shift_right_token = 0;

    jmp_buf  on_syntax_error;
    jmp_buf *saved_syntax_error = parser->syntax_error;
    parser->syntax_error = &on_syntax_error;
    volatile bool ok = false;
    if (setjmp(on_syntax_error) == 0) {
        if (insert->is_top_level) {
            // Declarations, as at the top of the file of the insertcode. The methods of an extend block go to that file
            ok = true;
            while (peek_next_token(parser).type != TOKEN_END) {
                if (peek_next_token(parser).type == TOKEN_EXTEND) {
                    if (!parse_extend(parser, parser->current_file)) { parser->current_extend = NULL; ok = false; break; }
                    continue;
                }
                Ast *stmt = parse_statement(parser);
                if (stmt == &parsed_extend_marker) continue;
                if (stmt && is_statement_of_a_function(stmt)) {
                    report_error_ast(parser, LABEL_ERROR, stmt, "Only declarations can be inserted at the top of a file, e.g 'f :: () { ... }'. This must be inside a function");
                    stmt = NULL;
                }
                if (!stmt) { ok = false; break; }
                da_append(&insert->statements, stmt);
            }
        } else if (insert->is_statement) {
            ok = true;
            while (peek_next_token(parser).type != TOKEN_END) {
                Ast *stmt = block_statement(parser, insert->scope);
                if (!stmt) { ok = false; break; }
                da_append(&insert->statements, stmt);
            }
        } else {
            AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
            Token after = peek_next_token(parser);
            if (expr && after.type != TOKEN_END) {
                report_error_token(parser, LABEL_ERROR, after, "The code of an insertcode in an expression is one expression, and this comes after it");
            } else if (expr) {
                *expression = expr;
                ok = true;
            }
        }
    }
    parser->syntax_error = saved_syntax_error;

    parser->current_token_index     = saved_token_index;
    parser->current_scope           = saved_scope;
    parser->current_file            = saved_file;
    parser->enclosing_function      = saved_function;
    parser->inside_statement_header = saved_header;
    parser->inside_argument_list    = saved_argument;
    parser->split_shift_right_token = saved_split;
    return ok;
}

void stop_parsing(Parser *parser) {
    if (parser->syntax_error) longjmp(*parser->syntax_error, 1);
    exit(1);
}

void expect(Parser *parser, Token given, TokenType expected_type) {
    if (given.type != expected_type) {
        report_error_token(parser, LABEL_ERROR, given, "Unexpected token '%s'. Expected '%s'", token_type_to_str(given.type), token_type_to_str(expected_type));
        stop_parsing(parser);
    }
    // Everything's cool dude
}

// The bitwise operators bind tighter than the comparisons, like in Rust and Go and unlike C, so 'x & mask == 0' is
// '(x & mask) == 0' and 'flags == .a | .b' is 'flags == (.a | .b)'
int get_operator_precedence(OperatorType op) {
    switch (op) {
        case OP_LOGICAL_OR: 
            return 1;
        case OP_LOGICAL_AND: 
            return 2;
        case OP_DOUBLE_EQUAL:
        case OP_NOT_EQUAL: 
            return 3;
        case OP_GREATER_THAN: 
        case OP_LESS_THAN:
        case OP_GREATER_THAN_EQUAL:
        case OP_LESS_THAN_EQUAL:
            return 4;
        case OP_BITWISE_OR: 
            return 5;
        case OP_BITWISE_XOR: 
            return 6;
        case OP_BITWISE_AND: 
            return 7;
        case OP_BITWISE_SHIFT_LEFT:
        case OP_BITWISE_SHIFT_RIGHT:
        case OP_OPTIONAL_DEFAULT: // Like Swift: age ?? 0 > 18 is (age ?? 0) > 18, and age ?? x + 1 is age ?? (x + 1)
            return 8;
        case OP_MINUS:
        case OP_PLUS:
            return 9;
        case OP_TIMES:
        case OP_DIVIDE:
        case OP_MODULO:
            return 10;
        case OP_POWER:
            return 11;
        case OP_AS:
            return 12; // Looser than the unary operators: *p as i64 is (*p) as i64, and tighter than the binary: a * b as f64 is a * (b as f64)
        case OP_NOT:
        case OP_BITWISE_NOT:
        case OP_UNARY_MINUS:
        case OP_ADDRESS_OF:
        case OP_POINTER_DEREFERENCE:
        case OP_SPREAD:
            return 13;
        case OP_DOT:
        case OP_OPTIONAL_DOT:
        case OP_SUBSCRIPT:
        case OP_FUNC_CALL:
            return 14;
        default:
            printf("%s:%d: compiler-error: Unexpected token type '%s'. Expected token to be an operator\n", __FILE__, __LINE__, token_type_to_str((TokenType)(op)));
            return 0;
    }
}

bool ends_expression(Token token) {
    if (token.type == TOKEN_END) return true;
    if (token.type == ')') return true;
    if (token.type == ';') return true;
    if (token.type == ']') return true;
    if (token.type == '{') return true;
    if (token.type == '}') return true;
    if (token.type == ',') return true;
    if (token.type == TOKEN_DOUBLE_DOT) return true;
    if (token.type == TOKEN_TRIPLE_DOT) return true;
    if (is_assignment_operator(token)) return true;

    return false;
}

AstExpr *parse_expression(Parser *parser, int min_prec) {
    AstExpr *left = parse_leaf(parser);
    if (!left) return NULL;

    // 'xx n', the auto-cast that was in the language, followed by a value on the same line. The cast is written with as
    Token after = peek_next_token(parser);
    if (left->head.kind == AST_LITERAL && ((AstLiteral *)left)->kind == LITERAL_IDENTIFIER && strcmp(((AstLiteral *)left)->as.value.identifier.name, "xx") == 0 &&
        (after.type == TOKEN_LITERAL_IDENTIFIER || after.type == TOKEN_LITERAL_INTEGER || after.type == TOKEN_LITERAL_FLOAT) && after.start.line == left->head.end.line) {
        report_error_ast(parser, LABEL_ERROR, (Ast *)left, "The auto-cast 'xx' is gone from the language");
        report_error_ast(parser, LABEL_HINT, NULL, "Write the type with 'as', e.g 'n as i32' instead of 'xx n'");
        stop_parsing(parser);
    }

    Token next = peek_next_token(parser);
    if (ends_expression(next)) return left;

    while (true) {
        Token next = peek_next_token(parser);

        // x as T, from left to right: a as A as B is (a as A) as B. Not inside the operand of a unary operator, e.g *p as i64
        if (next.type == TOKEN_AS && get_operator_precedence((OperatorType) TOKEN_AS) > min_prec) {
            eat_token(parser);
            
            Span written = {0};
            Type *type = parse_written_type(parser, &written);
            if (!type) return NULL;

            AstCast *as_cast = ast_allocate(parser, sizeof(AstCast));
            as_cast->head.head.kind  = AST_CAST;
            as_cast->head.head.file  = parser->current_file;
            as_cast->head.head.start = left->head.start;
            as_cast->head.head.end   = type->head.end;
            as_cast->expr            = left;
            as_cast->cast_to         = type;
            as_cast->written_to      = written;
            as_cast->is_as_cast      = true;

            left = (AstExpr *)as_cast;
            continue; // Another cast or an operator may follow
        }

        // Type arguments of a call e.g max<f64>(a, b) or rows.map<string>(f). It is a call when the '<...>' can be a list of
        // types and is followed by '(', like C#. 'a < b > (c)' is read as a call too, so a comparison like that needs parentheses
        if (next.type == '<' && is_callee_name(left)) {
            int end = scan_type_arguments(parser, 0);
            if (end != -1 && peek_token(parser, end).type == '(') {
                DynamicArray type_args = da_init(1, sizeof(Type *));
                DynamicArray written   = da_init(1, sizeof(Span));
                if (!parse_type_arguments(parser, &type_args, &written)) return NULL;

                AstFunctionCall *call = parse_function_call(parser, left);
                if (!call) return NULL;
                call->type_args = type_args;
                call->written_type_args = written;
                left = (AstExpr *)call;
                continue;
            }
        }

        if (ends_expression(next))          break;
        if (!is_binary_operator(next.type)) break;

        int next_prec = get_operator_precedence((OperatorType)(next.type));
        if (next_prec <= min_prec) {
            break;
        } else {
            if (next.type == '.' || next.type == TOKEN_QUESTION_DOT) {
                eat_token(parser);
                AstExpr *right = parse_leaf(parser);
                if (!right) return NULL;

                Token dot = next;
                dot.type  = '.';
                left = make_member_access(parser, dot, left, right);
                if (next.type == TOKEN_QUESTION_DOT) ((AstMemberAccess *)left)->flags |= MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN;
            } 
            else if (next.type == '[') {
                eat_token(parser);
                left = parse_array_access(parser, next, left);
                if (!left) return NULL;
            }
            else if (next.type == '(') {
                left = (AstExpr *) parse_function_call(parser, left);
                if (!left) return NULL;
            }
            else {
                eat_token(parser);
                AstExpr *right = parse_expression(parser, next_prec);
                if (!right) return NULL;
                left = make_binary_node(parser, next, left, right);
            }
        }
    }

    return left;
}

// x => expr, (a, b) => expr or () => expr. Not in the header of a statement, e.g 'case Limit => ...', unless in the arguments
// of a call there
static bool starts_short_lambda(Parser *parser) {
    if (parser->inside_statement_header && !parser->inside_argument_list) return false;
    Token t = peek_token(parser, 0);
    if (t.type == TOKEN_LITERAL_IDENTIFIER) return peek_token(parser, 1).type == TOKEN_FAT_ARROW;
    if (t.type != '(') return false;
    int i = 1;
    if (peek_token(parser, i).type != ')') {
        while (true) {
            if (peek_token(parser, i).type != TOKEN_LITERAL_IDENTIFIER) return false;
            i += 1;
            if (peek_token(parser, i).type == ',') { i += 1; continue; }
            break;
        }
        if (peek_token(parser, i).type != ')') return false;
    }
    return peek_token(parser, i + 1).type == TOKEN_FAT_ARROW;
}

// A short lambda: a function of one expression, whose types are given by where it is used, e.g filter(x => x.age > 18)
static AstFunctionDefn *parse_short_lambda(Parser *parser) {
    Token start = peek_next_token(parser);
    AstFunctionDefn *func_defn = new_function_defn(parser);
    func_defn->is_lambda         = true;
    func_defn->is_short_lambda   = true;
    func_defn->infer_return_type = true;
    func_defn->first_token_index = parser->current_token_index;
    { int *field = &func_defn->first_token_index; da_append(&parser->token_index_fields, field); }
    func_defn->type_params = da_init(1, sizeof(AstIdentifier *));
    func_defn->instances   = da_init(1, sizeof(AstFunctionDefn *));
    func_defn->paren_start_token = start;
    func_defn->default_parameter_index = -1;

    // The names of the parameters
    Token names[32];
    int count = 0;
    if (start.type == TOKEN_LITERAL_IDENTIFIER) {
        names[count++] = start;
        eat_token(parser);
    } else {
        eat_token(parser); // (
        while (peek_next_token(parser).type == TOKEN_LITERAL_IDENTIFIER) {
            if (count < 32) names[count++] = peek_next_token(parser);
            eat_token(parser);
            if (peek_next_token(parser).type == ',') eat_token(parser);
        }
        eat_token(parser); // )
    }
    Token arrow = peek_next_token(parser);
    expect(parser, arrow, TOKEN_FAT_ARROW);
    eat_token(parser);

    AstFunctionDefn *saved_function = parser->enclosing_function;
    bool saved_header   = parser->inside_statement_header;
    bool saved_argument = parser->inside_argument_list;
    parser->enclosing_function      = func_defn;
    parser->inside_statement_header = false;
    parser->inside_argument_list    = false;

    func_defn->body = new_block(parser, BLOCK_IMPERATIVE);
    for (int i = 0; i < count; i++) {
        AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
        decl->head.kind  = AST_DECLARATION;
        decl->head.file  = parser->current_file;
        decl->head.start = names[i].start;
        decl->head.end   = names[i].end;
        decl->idents     = da_init(1, sizeof(AstIdentifier *));
        decl->values     = da_init(1, sizeof(AstExpr *));
        decl->flags     |= DECLARATION_TYPED_NO_EXPR;

        AstIdentifier *ident = make_identifier_from_token(parser, names[i], NULL); // The type is given by the typer
        ident->decl = decl;
        da_append(&decl->idents, ident);
        if (add_declaration_to_scope(parser, parser->current_scope, decl) != NULL) return NULL;
        da_append(&func_defn->parameters, ident);
    }

    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;

    AstReturn *ast_return = ast_allocate(parser, sizeof(AstReturn));
    ast_return->head.kind  = AST_RETURN;
    ast_return->head.file  = parser->current_file;
    ast_return->head.start = expr->head.start;
    ast_return->head.end   = expr->head.end;
    ast_return->values     = da_init(1, sizeof(AstExpr *));
    da_append(&ast_return->values, expr);
    ast_return->enclosing_function = func_defn;
    da_append(&func_defn->body->statements, ast_return);
    func_defn->body->head.start = arrow.start;
    func_defn->body->head.end   = expr->head.end;
    close_block(parser);

    parser->enclosing_function      = saved_function;
    parser->inside_statement_header = saved_header;
    parser->inside_argument_list    = saved_argument;

    // A placeholder, set by the typer from the expression
    Type *void_type = primitive_type(PRIMITIVE_VOID);
    da_append(&func_defn->return_types, void_type);

    AstIdentifier *ident = make_identifier_from_string(parser, "lambda", NULL);
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;

    func_defn->head.head.kind  = AST_FUNCTION_DEFN;
    func_defn->head.head.file  = parser->current_file;
    func_defn->head.head.start = start.start;
    func_defn->head.head.end   = expr->head.end;
    func_defn->identifier      = ident;
    func_defn->calling_convention = CALLING_CONV_SAAD;

    TypeFunction *func_type    = type_alloc(&parser->type_table, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.file  = parser->current_file;
    func_type->head.head.start = func_defn->head.head.start;
    func_type->head.head.end   = func_defn->head.head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;
    ident->type = (Type *)func_type;
    return func_defn;
}

// eval expr: the expression as a function of no parameters, like the short lambda () => expr, which the typer runs
static AstExpr *parse_run(Parser *parser) {
    Token hash = peek_next_token(parser);
    eat_token(parser);   // eval

    AstFunctionDefn *func_defn = new_function_defn(parser);
    func_defn->is_lambda         = true;
    func_defn->is_short_lambda   = true;
    func_defn->infer_return_type = true;
    func_defn->type_params = da_init(1, sizeof(AstIdentifier *));
    func_defn->instances   = da_init(1, sizeof(AstFunctionDefn *));

    AstFunctionDefn *saved_function = parser->enclosing_function;
    bool saved_header   = parser->inside_statement_header;
    bool saved_argument = parser->inside_argument_list;
    parser->enclosing_function      = func_defn;
    parser->inside_statement_header = false;
    parser->inside_argument_list    = false;

    // eval { ... }: a block that runs for what it does, e.g a check, or writing a file
    __typeof__(hash.end) end;
    if (peek_next_token(parser).type == '{') {
        func_defn->infer_return_type = false;
        func_defn->body = parse_block(parser, NULL);
        if (!func_defn->body) return NULL;
        end = func_defn->body->head.end;
    } else {
    // eval binds like a unary operator: eval fib(15) + 1 is (eval fib(15)) + 1
    func_defn->body = new_block(parser, BLOCK_IMPERATIVE);
    AstExpr *expr = NULL;
    expr = parse_expression(parser, get_operator_precedence(OP_UNARY_MINUS));
    if (!expr) return NULL;
    end = expr->head.end;

    AstReturn *ast_return = ast_allocate(parser, sizeof(AstReturn));
    ast_return->head.kind  = AST_RETURN;
    ast_return->head.file  = parser->current_file;
    ast_return->head.start = expr->head.start;
    ast_return->head.end   = expr->head.end;
    ast_return->values     = da_init(1, sizeof(AstExpr *));
    da_append(&ast_return->values, expr);
    ast_return->enclosing_function = func_defn;
    da_append(&func_defn->body->statements, ast_return);
    func_defn->body->head.start = expr->head.start;
    func_defn->body->head.end   = expr->head.end;
    close_block(parser);
    }

    parser->enclosing_function      = saved_function;
    parser->inside_statement_header = saved_header;
    parser->inside_argument_list    = saved_argument;

    Type *void_type = primitive_type(PRIMITIVE_VOID);   // Set by the typer from the expression
    da_append(&func_defn->return_types, void_type);

    AstIdentifier *ident = make_identifier_from_string(parser, "eval", NULL);
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;
    func_defn->head.head.kind  = AST_FUNCTION_DEFN;
    func_defn->head.head.file  = parser->current_file;
    func_defn->head.head.start = hash.start;
    func_defn->head.head.end   = end;
    func_defn->identifier      = ident;
    func_defn->calling_convention = CALLING_CONV_SAAD;

    TypeFunction *func_type    = type_alloc(&parser->type_table, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.file  = parser->current_file;
    func_type->head.head.start = hash.start;
    func_type->head.head.end   = end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;
    ident->type = (Type *)func_type;

    AstRun *run = ast_allocate(parser, sizeof(AstRun));
    run->head.head.kind  = AST_RUN;
    run->head.head.file  = parser->current_file;
    run->head.head.start = hash.start;
    run->head.head.end   = end;
    run->thunk           = func_defn;
    return (AstExpr *)run;
}

// A constant of 'extend enum E { ... }', e.g count :: E.type.values.count; It is a @static function of every enum that gives the
// expression, like the short lambda () => expr, which runs while compiling, once for each enum: Color.count is its value
static AstFunctionDefn *parse_enum_constant(Parser *parser) {
    AstExtend *extend = parser->current_extend;
    Token start = peek_next_token(parser);
    AstFunctionDefn *func_defn = new_function_defn(parser);
    func_defn->is_short_lambda   = true;
    func_defn->infer_return_type = true;
    func_defn->is_enum_constant  = true;
    func_defn->first_token_index = parser->current_token_index;
    { int *field = &func_defn->first_token_index; da_append(&parser->token_index_fields, field); }
    func_defn->instances   = da_init(1, sizeof(AstFunctionDefn *));
    func_defn->paren_start_token = start;
    func_defn->default_parameter_index = -1;
    func_defn->static_of     = extend;
    func_defn->static_target = reparse_extend_type(parser, extend);
    if (!func_defn->static_target) return NULL;
    func_defn->type_params = da_init(extend->type_params.count + 1, sizeof(AstIdentifier *));
    for (int i = 0; i < extend->type_params.count; i++) {
        AstIdentifier *param = ast_allocate(parser, sizeof(AstIdentifier));
        memcpy(param, ((AstIdentifier **)extend->type_params.items)[i], sizeof(AstIdentifier));
        da_append(&func_defn->type_params, param);
    }

    AstFunctionDefn *saved_function = parser->enclosing_function;
    bool saved_header   = parser->inside_statement_header;
    bool saved_argument = parser->inside_argument_list;
    parser->enclosing_function      = func_defn;
    parser->inside_statement_header = false;
    parser->inside_argument_list    = false;

    func_defn->body = new_block(parser, BLOCK_IMPERATIVE);
    AstExpr *expr = parse_expression(parser, MIN_PRECEDENCE);
    if (!expr) return NULL;
    AstReturn *ast_return = ast_allocate(parser, sizeof(AstReturn));
    ast_return->head.kind  = AST_RETURN;
    ast_return->head.file  = parser->current_file;
    ast_return->head.start = expr->head.start;
    ast_return->head.end   = expr->head.end;
    ast_return->values     = da_init(1, sizeof(AstExpr *));
    da_append(&ast_return->values, expr);
    ast_return->enclosing_function = func_defn;
    da_append(&func_defn->body->statements, ast_return);
    func_defn->body->head.start = expr->head.start;
    func_defn->body->head.end   = expr->head.end;
    close_block(parser);

    parser->enclosing_function      = saved_function;
    parser->inside_statement_header = saved_header;
    parser->inside_argument_list    = saved_argument;

    Type *void_type = primitive_type(PRIMITIVE_VOID);   // Set by the typer from the expression
    da_append(&func_defn->return_types, void_type);

    AstIdentifier *ident = make_identifier_from_string(parser, "lambda", NULL);
    ident->flags |= IDENTIFIER_IS_NAME_OF_FUNCTION;
    func_defn->head.head.kind  = AST_FUNCTION_DEFN;
    func_defn->head.head.file  = parser->current_file;
    func_defn->head.head.start = start.start;
    func_defn->head.head.end   = expr->head.end;
    func_defn->identifier      = ident;
    func_defn->calling_convention = CALLING_CONV_SAAD;

    TypeFunction *func_type    = type_alloc(&parser->type_table, sizeof(TypeFunction));
    func_type->head.head.kind  = AST_TYPE;
    func_type->head.head.file  = parser->current_file;
    func_type->head.head.start = start.start;
    func_type->head.head.end   = expr->head.end;
    func_type->head.kind       = TYPE_FUNCTION;
    func_type->head.size       = 8;
    func_type->node            = func_defn;
    ident->type = (Type *)func_type;
    return func_defn;
}

// The name of an instance of a generic struct in an expression e.g the List<int> of List<int>.make(16). It is an identifier
// that names an alias of the instance, which the compiler declares where it is used
static AstExpr *parse_generic_instance_name(Parser *parser) {
    Token name_token = peek_next_token(parser);
    add_referenced_root(parser, name_token.as_value.value.identifier.name);

    Type *type = parse_type(parser);
    if (!type) return NULL;

    AstDeclaration *decl = ast_allocate(parser, sizeof(AstDeclaration));
    decl->head.kind  = AST_DECLARATION;
    decl->head.file  = parser->current_file;
    decl->head.start = type->head.start;
    decl->head.end   = type->head.end;
    decl->head.flags = AST_FLAG_COMPILER_GENERATED;
    decl->idents     = da_init(1, sizeof(AstIdentifier *));
    decl->values     = da_init(1, sizeof(AstExpr *));
    decl->type       = type;
    decl->flags      = DECLARATION_CONSTANT | DECLARATION_TYPE_ALIAS | DECLARATION_IS_COMPILER_GENERATED;

    AstIdentifier *alias = make_identifier_from_string(parser, name_token.as_value.value.identifier.name, NULL);
    alias->head.start = type->head.start;
    alias->head.end   = type->head.end;
    alias->head.flags |= AST_FLAG_COMPILER_GENERATED;
    alias->flags     |= IDENTIFIER_IS_CONSTANT | IDENTIFIER_IS_TYPE_ALIAS;
    alias->decl       = decl;
    alias->scope      = parser->current_scope;
    da_append(&decl->idents, alias);

    AstLiteral *literal = (AstLiteral *) make_literal_node(parser, name_token);
    literal->head.head.end = type->head.end;
    literal->as.value.identifier.resolved_identifier = alias;
    return (AstExpr *) literal;
}

AstExpr *parse_leaf(Parser *parser) {
    Token t = peek_next_token(parser);
    if (t.type == TOKEN_LITERAL_BOOLEAN ||
        t.type == TOKEN_LITERAL_INTEGER ||
        t.type == TOKEN_LITERAL_FLOAT   ||
        t.type == TOKEN_LITERAL_NULL
    ) {
        eat_token(parser);
        return make_literal_node(parser, t);
    }

    if (t.type == TOKEN_LITERAL_STRING) {
        if (!parser->current_file->has_imported_builtin_string && (parser->builtin_string_file_path == NULL || strcmp(parser->current_file->absolute_path, parser->builtin_string_file_path) != 0)) {
            bool ok = generate_and_add_import(parser, "builtin_string", parser->builtin_string_file_path);
            if (!ok) return NULL;
            parser->current_file->has_imported_builtin_string = true;
        }
        eat_token(parser);
        return make_literal_node(parser, t);
    }

    if (t.type == ';') {
        // We intentionally don't eat the semicolon because we want the expression to end right after this. 'a := ;' is an error, see has_values()
        AstSemicolonExpr *sce = ast_allocate(parser, sizeof(AstSemicolonExpr));
        sce->head.head.kind   = AST_SEMICOLON_EXPR;
        sce->head.head.file   = parser->current_file;
        sce->head.head.start  = t.start;
        sce->head.head.end    = t.end;
        return (AstExpr *) sce;
    }

    if (starts_short_lambda(parser)) {
        return (AstExpr *) parse_short_lambda(parser);
    }

    if (starts_function_defn(parser)) {
        AstFunctionDefn *func_defn = parse_function_defn(parser);
        return (AstExpr *) func_defn;
    }

    if (t.type == '(') {
        eat_token(parser);
        AstExpr *sub_expr = parse_expression(parser, MIN_PRECEDENCE);
        if (!sub_expr) return NULL;

        Token next = peek_next_token(parser);
        if (next.type != ')') {
            report_error_token(parser, LABEL_ERROR, t, "Expected a closing paranthesis for this parenthesis");
            stop_parsing(parser);
        }
        eat_token(parser);
        return sub_expr;
    }

    if (t.type == '!') {
        eat_token(parser);
        int prec = get_operator_precedence(OP_NOT);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_NOT);
    }

    if (t.type == '~') {
        eat_token(parser);
        int prec = get_operator_precedence(OP_BITWISE_NOT);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_BITWISE_NOT);
    }

    if (t.type == '-') {
        eat_token(parser);
        int prec = get_operator_precedence(OP_UNARY_MINUS);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_UNARY_MINUS);
    }

    if (t.type == '&') {
        eat_token(parser);
        int prec = get_operator_precedence(OP_ADDRESS_OF);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_ADDRESS_OF);
    }

    if (t.type == '*') {
        eat_token(parser);
        int prec = get_operator_precedence(OP_POINTER_DEREFERENCE);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_POINTER_DEREFERENCE);
    }

    if (t.type == TOKEN_TRIPLE_DOT) {
        eat_token(parser);
        int prec = get_operator_precedence(OP_SPREAD);
        AstExpr *sub_expr = parse_expression(parser, prec); 
        if (!sub_expr) return NULL;
        return make_unary_node(parser, t, sub_expr, OP_SPREAD);
    }

    // An anonymous struct is made with a struct literal right after it e.g struct { age: int; } {36}
    if (t.type == TOKEN_STRUCT) {
        Token after = peek_token(parser, 1);
        if (after.type != '{') {
            report_error_token(parser, LABEL_ERROR, t, "Expected '{' after 'struct'");
            return NULL;
        }

        // Find the end of the struct type, to check that a struct literal follows it
        int depth = 0;
        int i = 1;
        for (;; i++) {
            Token token = peek_token(parser, i);
            if (token.type == TOKEN_END) break;
            if (token.type == '{') depth += 1;
            if (token.type == '}') {
                depth -= 1;
                if (depth == 0) break;
            }
        }
        if (peek_token(parser, i + 1).type != '{') {
            Token end = peek_token(parser, i);
            report_error_range(parser, t.start, end.end, "An anonymous struct in an expression must be followed by a struct literal to make a value of it");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g person := struct { name: string; age: int; } {\"ada\", 36};");
            return NULL;
        }

        AstStructLiteral *struct_literal = parse_struct_literal(parser);
        if (!struct_literal) return NULL;
        return (AstExpr *)(struct_literal);
    }

    // A value of an anonymous enum is picked right after it e.g enum { open, closed }.closed
    if (t.type == TOKEN_ENUM) {
        TypeEnum *enum_type = parse_anonymous_enum_type(parser);
        if (!enum_type) return NULL;

        Token dot = peek_next_token(parser);
        Token name = peek_token(parser, 1);
        if (dot.type != '.' || name.type != TOKEN_LITERAL_IDENTIFIER) {
            report_error_range(parser, t.start, enum_type->head.head.end, "An anonymous enum in an expression must be followed by one of its enumerators to make a value of it");
            report_error_ast(parser, LABEL_HINT, NULL, "e.g status := enum { open, closed }.open;");
            return NULL;
        }
        eat_token(parser);
        eat_token(parser);

        AstEnumLiteral *literal  = ast_allocate(parser, sizeof(AstEnumLiteral));
        literal->head.head.kind  = AST_ENUM_LITERAL;
        literal->head.head.file  = parser->current_file;
        literal->head.head.start = t.start;
        literal->head.head.end   = name.end;
        literal->identifier      = make_identifier_from_token(parser, name, NULL);
        literal->explicit_type   = (Type *)enum_type;
        return (AstExpr *)literal;
    }

    // choice := switch x { case 1 => "icecream"; else => "mango"; }
    if (t.type == TOKEN_SWITCH) {
        AstSwitch *ast_switch = parse_switch(parser, true);
        if (!ast_switch) return NULL;
        return (AstExpr *)ast_switch;
    }

    if (starts_struct_literal(parser)) {
        AstStructLiteral *struct_literal = parse_struct_literal(parser);
        if (!struct_literal) return NULL;
        return (AstExpr *)(struct_literal);
    }

    if (starts_array_literal(parser))  {
        AstArrayLiteral *array_lit = parse_array_literal(parser);
        if (!array_lit) return NULL;
        return (AstExpr *)(array_lit);
    }

    if (t.type == '.' && peek_token(parser, 1).type == TOKEN_LITERAL_IDENTIFIER) {
        Token ident = peek_token(parser, 1);

        eat_token(parser);
        eat_token(parser);

        AstEnumLiteral *eval  = ast_allocate(parser, sizeof(AstEnumLiteral));
        eval->head.head.kind  = AST_ENUM_LITERAL;
        eval->head.head.file  = parser->current_file;
        eval->head.head.start = t.start;
        eval->head.head.end   = ident.end;
        eval->identifier      = make_identifier_from_token(parser, ident, NULL);

        return (AstExpr *)(eval);
    }

    // default: the value a variable of the type that is wanted here starts with, e.g 'return default, err;'
    if (t.type == TOKEN_DEFAULT) {
        eat_token(parser);
        AstExpr *value = ast_allocate(parser, sizeof(AstExpr));
        value->head.kind  = AST_DEFAULT_VALUE;
        value->head.file  = parser->current_file;
        value->head.start = t.start;
        value->head.end   = t.end;
        return value;
    }

    if (t.type == TOKEN_TYPEOF) {
        AstTypeof *ast_typeof = parse_typeof(parser);
        if (!ast_typeof) return NULL;
        return (AstExpr *)(ast_typeof);
    }

    if (t.type == TOKEN_EVAL) {
        return parse_run(parser);
    }

    if (t.type == TOKEN_IF) return parse_if_then(parser);
    if ((t.type == TOKEN_INSERTCODE || t.type == '#') && is_insert_start(parser, 0)) return (AstExpr *) parse_insert(parser, false);   // x := insertcode eval f();

    if (is_old_type_directive(parser, 0)) {
        report_error_token(parser, LABEL_ERROR, t, "#type(...) is written eval now, e.g eval pickType() gives the *Type");
        return NULL;
    }

    // A built-in type as a value, e.g 'int' in print(int): its descriptor
    if (is_primitive_type_token(t) || t.type == TOKEN_STRING || t.type == TOKEN_ANY) {
        Type *type = parse_type(parser);
        if (!type) return NULL;
        AstTypeValue *value = ast_allocate(parser, sizeof(AstTypeValue));
        value->head.head.kind  = AST_TYPE_VALUE;
        value->head.head.file  = parser->current_file;
        value->head.head.start = t.start;
        value->head.head.end   = t.end;
        value->type    = type;
        value->is_name = true;
        return (AstExpr *) value;
    }
    if (t.type == '#' && peek_token(parser, 1).type == TOKEN_LITERAL_IDENTIFIER && strcmp(peek_token(parser, 1).as_value.value.identifier.name, "run") == 0) {
        report_error_token(parser, LABEL_ERROR, t, "#run is written eval now, e.g eval fibonacci(20)");
        return NULL;
    }

    if (t.type == TOKEN_SIZEOF) {
        AstSizeof *ast_sizeof = parse_sizeof(parser);
        if (!ast_sizeof) return NULL;
        return (AstExpr *)(ast_sizeof);
    }

    if (t.type == TOKEN_NEW) {
        return parse_new(parser);
    }

    // A constant of an instance of a generic struct e.g List<int>.make(16). The instance is named by a type alias that the
    // compiler declares, so it is read like 'IntList.make(16)' with 'IntList :: List<int>;'
    if (t.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '<') {
        int end = scan_type_arguments(parser, 1);
        if (end != -1 && peek_token(parser, end).type == '.') {
            return parse_generic_instance_name(parser);
        }
    }

    if (t.type == TOKEN_LITERAL_IDENTIFIER) {
        eat_token(parser);
        return make_literal_node(parser, t);
    }

    report_error_token(parser, LABEL_ERROR, t, "Syntax Error: Invalid start of expression");
    return NULL;
}

bool starts_array_literal(Parser *parser) {
    Token token = peek_next_token(parser);

    if (token.type == '[') return true;

    return false;
}

bool starts_struct_literal(Parser *parser) {
    // Prevent parsing an ending identifer and open bracket as a struct literal if we are in a statement header
    //
    // for a {...}
    //     ^^^
    // here the identifier 'a' and bracket would otherwise be parsed as a struct literal
    if (parser->inside_statement_header && !parser->inside_argument_list) return false;

    Token next = peek_next_token(parser);
    if (next.type == '{') return true;
    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '{') return true;

    // A qualified struct name e.g math.Vec2{1, 2} or game.Box<int>{}
    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '.') {
        int i = 0;
        while (peek_token(parser, i).type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, i + 1).type == '.') i += 2;
        if (peek_token(parser, i).type != TOKEN_LITERAL_IDENTIFIER) return false;
        i += 1;
        if (peek_token(parser, i).type == '{') return true;
        if (peek_token(parser, i).type == '<') {
            int end = scan_type_arguments(parser, i);
            return end != -1 && peek_token(parser, end).type == '{';
        }
        return false;
    }
    if (next.type == TOKEN_LITERAL_IDENTIFIER && peek_token(parser, 1).type == '<') {
        // Instance of a generic struct e.g List<int>{...}
        int end = scan_type_arguments(parser, 1);
        if (end != -1 && peek_token(parser, end).type == '{') return true;
    }

    return false;
}

void *ast_allocate(Parser *parser, size_t size) {
    return arena_allocate(&parser->ast_nodes, size);
}

AstExpr *make_member_access(Parser *parser, Token token, AstExpr *lhs, AstExpr *rhs) {
    assert(token.type == '.');

    if (lhs->head.kind == AST_LITERAL && ((AstLiteral *)lhs)->kind == LITERAL_IDENTIFIER) {
        add_referenced_root(parser, ((AstLiteral *)lhs)->as.value.identifier.name);
    }

    AstMemberAccess *ma = ast_allocate(parser, sizeof(AstMemberAccess));
    ma->head.head.kind  = AST_MEMBER_ACCESS;
    ma->head.head.file  = parser->current_file;
    ma->head.head.start = lhs->head.start;
    ma->head.head.end   = rhs->head.end;
    ma->left            = lhs;
    ma->right           = rhs;

    return (AstExpr *)(ma);
}

AstExpr *make_unary_node(Parser *parser, Token token, AstExpr *expr, OperatorType op_type) {
    assert(is_unary_operator(token.type));

    AstUnary *unary_op = (AstUnary *) ast_allocate(parser, sizeof(AstUnary));
    unary_op->head.head.kind  = AST_UNARY;
    unary_op->head.head.file  = parser->current_file;
    unary_op->head.head.start = token.start;
    unary_op->head.head.end   = expr->head.end;
    unary_op->operator        = op_type;
    unary_op->expr            = expr;

    return (AstExpr *)(unary_op);
}

AstExpr *make_binary_node(Parser *parser, Token token, AstExpr *lhs, AstExpr *rhs) {
    assert(is_binary_operator(token.type));

    AstBinary *bin_op = (AstBinary *) ast_allocate(parser, sizeof(AstBinary));
    bin_op->head.head.kind  = AST_BINARY;
    bin_op->head.head.file  = parser->current_file;
    bin_op->head.head.start = lhs->head.start;
    bin_op->head.head.end   = rhs->head.end;
    bin_op->operator        = token.type;
    bin_op->left            = lhs;
    bin_op->right           = rhs;

    return (AstExpr *)(bin_op);
}
 
AstExpr *make_literal_node(Parser *parser, Token token) {
    assert(is_literal(token));

    AstLiteral *literal = (AstLiteral *)(ast_allocate(parser, sizeof(AstLiteral)));
    literal->head.head.kind  = AST_LITERAL;
    literal->head.head.file  = parser->current_file;
    literal->head.head.start = token.start;
    literal->head.head.end   = token.end;
    literal->kind            = (LiteralKind)(token.type);
    literal->as              = token.as_value;

    return (AstExpr *)(literal);
}

void eat_token(Parser *parser) {
    parser->current_token_index++;
}

void vomit_token(Parser *parser) {
    parser->current_token_index--;
}

Token peek_token(Parser *parser, int lookahead) {
    if (parser->current_token_index + lookahead >= parser->lexer->tokens.count) {
        return (Token){.type = TOKEN_END};
    }
    return ((Token *)parser->lexer->tokens.items)[parser->current_token_index + lookahead];
}

// The statement ends with the token before the next one, e.g the '5' of 'x := 5' on the line above 'y := 6;'. That
// token is marked, as the next one can be far away
static void report_missing_semicolon(Parser *parser) {
    Token last = peek_token(parser, -1);
    report_error_range(parser, last.start, last.end, "Syntax Error: Expected a ';' after this");
}

Token peek_next_token(Parser *parser) {
    return ((Token *)parser->lexer->tokens.items)[parser->current_token_index];
}

// A statement whose ';' is missing, but which clearly ends there: the next token is on a later line, or is the '}' of
// the block. The mistake is reported, and the statement is kept as if the ';' was there, so the names in it are still
// checked and in the index, e.g for an editor, where the line that is being written is the one without its ';'
static bool recovers_missing_semicolon(Parser *parser) {
    Token last = peek_token(parser, -1);
    Token next = peek_next_token(parser);
    if (next.type == TOKEN_END) return false;
    if (next.type != '}' && next.start.line <= last.end.line) return false;
    report_missing_semicolon(parser);
    if (parser->current_file) parser->current_file->has_syntax_errors = true;
    return true;
}

bool is_literal(Token token) {
    if (token.type == TOKEN_LITERAL_BOOLEAN)    return true;
    if (token.type == TOKEN_LITERAL_INTEGER)    return true;
    if (token.type == TOKEN_LITERAL_FLOAT)      return true;
    if (token.type == TOKEN_LITERAL_STRING)     return true;
    if (token.type == TOKEN_LITERAL_NULL)       return true;
    if (token.type == TOKEN_LITERAL_IDENTIFIER) return true;
    return false;
}

bool is_type_specifier(Token token) {
    return is_primitive_type_token(token) || token.type == TOKEN_LITERAL_IDENTIFIER;
}

bool is_primitive_type_token(Token token) {
    return (token.type >= TOKEN_TYPE_UINT && token.type <= TOKEN_TYPE_VOID);
}

bool is_assignment_operator(Token token) {
    if (token.type == '=')                return true;
    if (token.type == TOKEN_PLUS_EQUAL)   return true;
    if (token.type == TOKEN_MINUS_EQUAL)  return true;
    if (token.type == TOKEN_TIMES_EQUAL)  return true;
    if (token.type == TOKEN_DIVIDE_EQUAL) return true;
    if (token.type == TOKEN_MODULO_EQUAL) return true;
    if (token.type == TOKEN_XOR_EQUAL)    return true;
    if (token.type == TOKEN_OR_EQUAL)     return true;
    if (token.type == TOKEN_AND_EQUAL)    return true;
    if (token.type == TOKEN_SHIFT_LEFT_EQUAL)  return true;
    if (token.type == TOKEN_SHIFT_RIGHT_EQUAL) return true;
    return false;
}


/*
SNIPPETS:

// Break at a specific AST node where you know the file and linenumber
if ( debug_break((Ast *) decl, "test.sd", 20) ) {
    int VSCODE = 1;
}


// Debug a particular function
if (strcmp(func_defn->identifier->name, "add") == 0) {
    int VSCODE = 1;
}

*/

bool debug_break(Ast *site, char *filename, int line) {
    if (!site) return false;

    if (site->start.line == line) {
        if (strcmp(site->file->absolute_path, filename) == 0) {
            return true;
        }
    }

    return false;
}

void report_error_range(Parser *parser, Pos start, Pos end, const char *message, ...) {
    va_list args;
    va_start(args, message);
    assert(parser->current_file);

    parser->reported_error = true;

    report_error_helper(parser->current_file->absolute_path, parser->current_file->text, LABEL_ERROR, start, end, message, args);

    va_end(args);
}

// Passing NULL to failing_ast omits reporting specific line info. Should mostly be for hints
void report_error_ast(Parser *parser, const char* label, Ast *failing_ast, const char *message, ...) {
    va_list args;
    va_start(args, message);
    assert(parser->current_file);

    parser->reported_error = true;

    // Check if the failing ast has a location
    if (failing_ast != NULL) {
        if      (failing_ast->file == NULL) failing_ast = NULL;
        else if (failing_ast->start.input_idx == 0 && failing_ast->end.input_idx == 0) failing_ast = NULL;
    }

    if (failing_ast) {
        report_error_helper(failing_ast->file->absolute_path, failing_ast->file->text, label, failing_ast->start, failing_ast->end, message, args);
    } else {
        Pos ghost_pos = (Pos){-1, -1, -1};
        report_error_helper(parser->current_file->absolute_path, parser->current_file->text, label, ghost_pos, ghost_pos, message, args);
    }

    va_end(args);
}

void report_error_token(Parser *parser, const char* label, Token failing_token, const char *message, ...) {
    va_list args;
    va_start(args, message);
    assert(parser->current_file);

    parser->reported_error = true;

    report_error_helper(parser->current_file->absolute_path, parser->current_file->text, label, failing_token.start, failing_token.end, message, args);

    va_end(args);
}