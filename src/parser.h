#include <setjmp.h>
#include "ast.h"
#include "lib/file.h"

typedef struct Parser {
    Lexer *lexer;

    Arena ast_nodes;

    int current_token_index;
    int current_ast_node_index;

    AstFunctionDefn *enclosing_function;
    AstBlock *current_scope;
    AstFile  *current_file;
    TypeTable type_table;

    bool inside_statement_header;
    bool inside_parameter_list;
    bool unnamed_parameters; // The next parameter list is of a function type with only the types of its parameters e.g (T) -> U
    bool inside_argument_list;
    bool inside_extern_block;
    char *extern_library;  // The library of the extern block that is parsed, e.g "kernel32.dll". NULL for extern "C"
    char *extern_library_path; // Where it is, for a library written as a path, e.g ".../std/vendor/raylib/lib/raylib.dll". NULL for sys:
    bool reported_error;

    int split_shift_right_token; // Index + 1 of a '>>' token whose first '>' has been eaten as the end of a list of type arguments e.g List<List<int>>. 0 if none
    AstExtend *current_extend;      // Set while parsing the body of an extend block
    AstExtend *reparse_extend;      // Set when parsing an instance of a generic method of an extend block
    AstStruct *reparse_self_struct; // Set when parsing an instance of a generic method that was declared inside this struct
    bool       implicit_method;     // The value of a constant directly in a struct: a function there is a method, e.g length :: () -> f64
    bool       next_is_static;      // @static came before the declaration: a function of the type, not a method

    // The prelude in std/prelude is imported by every file without an import. Its files are in layers, and a file only
    // imports the layers below it (see docs/standard_library.md):
    //   0  runtime.sd, allocator.sd, thread_blocks.sd, std/c   only std/c and the runtime
    //   1  slices.sd, collections/ (the namespace collections)   and allocator.sd
    //   2  string.sd, ast.sd, errors.sd                        and the collections
    //   Every other file imports all of them
    char *runtime_file_path;
    char *allocator_file_path;     // std/prelude/allocator.sd: Allocator, the heap, the allocator of the thread, --check-memory
    AstFile *allocator_file;
    char *thread_blocks_file_path; // std/prelude/thread_blocks.sd: the blocks of the @threadLocal globals
    AstFile *thread_blocks_file;
    char *collections_path;      // Absolute path of std/prelude/collections: the namespace collections, holding List, Map and
                                 // Optional. Every file above it has 'use collections;' without writing it
    Namespace *collections_ns;   // Found after the files are parsed
    char *any_file_path;       // std/prelude/any.sd, the methods of any, and what every enum has
    AstFile *any_file;
    char *slices_file_path;    // std/prelude/slices.sd, the methods on slices. Every file but itself imports it
    bool     parsing_parameter_type;  // The next type parsed is the type of a parameter, where Code is the Code parameter type
    char    *ast_file_path;      // std/prelude/ast.sd, the nodes of Code, which a Code parameter read as a value is made of
    AstFile *ast_file;           // Every file that imports the collections imports it, but itself
    char *assert_file_path;  // std/prelude/assert.sd, assert and assertFailed. Imported like errors.sd
    AstFile *assert_file;
    char *compiler_file_path;  // std/prelude/compiler.sd, compiler.error, warning, info and hint
    AstFile *compiler_file;
    char *errors_file_path;  // std/prelude/errors.sd, error and the functions that throw. Imported like ast.sd
    AstFile *errors_file;
    char *c_bindings_path;     // Absolute path of std/c. The prelude is built on these files, so they don't import it
    char *stdlib_path;         // Absolute path of std, to count its lines apart from the program's
    long long lines_parsed;    // Of all the files parsed, for the report of 'saad build': lines per second
    long long stdlib_lines_parsed;
    int       files_parsed;

    DynamicArray namespaces; // of *Namespace. All the namespaces found in the project and the standard library
    DynamicArray thread_locals; // of *AstIdentifier. The global variables with @threadLocal, laid out in the block of each thread
    DynamicArray operators;            // of *AstFunctionDefn. The operators of the program, e.g operator + :: (a: Vector2, b: Vector2) -> Vector2
    DynamicArray implementing_extends; // of *AstExtend. The extend blocks with @implements(...)
    DynamicArray attributed_functions; // of *AstIdentifier. The functions with attribute values, e.g @Route("/posts"). See attributedFunctions()
    char *builtin_string_file_path;

    jmp_buf *syntax_error; // Where parse_file() continues after a syntax error, see stop_parsing()
    int          skipped_statements; // How many statements with syntax errors were skipped
    DynamicArray type_statics;   // of AstFunctionDefn *. The @static functions of extend blocks of types that aren't structs, e.g 'extend int { @static zero :: ... }'
    DynamicArray enum_statics;   // The @static functions of 'extend enum E { ... }', of every enum, e.g names of Color.names

    // build/generated.sd: the code of every insertcode, with where it came from. Its text grows with each insertcode, and is
    // written out each time, so an error in the code can point into it
    AstFile *generated_file;
    char    *generated_text;
    int      generated_length;
    int      generated_capacity;
    DynamicArray generated_twins;  // Of AstFile *: build/generated.sd as seen by each file with an insertcode, see generated_for
    DynamicArray inserts;          // Of AstInsert *: those written in the program, which run_inserts_early() runs in file and line order
    bool     inserts_early_done;   // run_inserts_early() ran: an insertcode of a file parsed later runs when its scope is prepared
    AstFile *generated_last_source;  // The file of the last code in generated.sd, which has a banner above its first
    char    *last_generated_text;  // For an editor ('saad index', 'saad complete'): build/generated.sd of the last build. The code of
                                   // an insertcode is taken from it, not run, and the file isn't written. "" when there is none
    int      generated_lines;    // Lines in generated_text: the next code starts on line generated_lines + 1
    DynamicArray poisoned_names; // of char *. Names declared by statements with syntax errors. See is_poisoned_name()

    // Every name declared in a scope of the parsed files, e.g locals, parameters and types. A set with open addressing.
    // The compiler asks it if the first name of a qualified name, e.g the p of p.x, may be a namespace of the project
    char **declared_names;
    int    declared_names_capacity; // A power of two
    int    declared_names_count;

    char *(*read_source)(const char *path); // Reads a file to parse. NULL means read_entire_file(), 'saad index --overlay' gives the text of an editor

    // A file is parsed with a parser and a lexer of its own, maybe on another thread, and then taken over by the main
    // parser (see parse_all_files in compiler.c). These are for that
    int          file_number;        // The number the next parsed file gets, AstFile.number
    DynamicArray token_index_fields; // of int*. Where the parse kept an index of a token of its lexer, e.g first_token_index,
                                     // so it can be moved when the tokens are added to the main lexer
} Parser;

char *existing_library_file(const char *path); // The file of a library written as a path, or NULL, see parse_extern()

// The target of #if, e.g 'OS == .windows'. Set by the compiler: linux with --elf, otherwise windows
extern const char *target_os;
extern const char *target_arch;

Parser   parser_init(Lexer *lexer);
Namespace *find_namespace(Parser *parser, const char *name);
Namespace *add_namespace(Parser *parser, const char *name);
AstFile *parse_file(Parser *parser, char *file_path);
bool     is_poisoned_name(Parser *parser, const char *name);

AstIdentifier  *generate_identifier(Parser *parser, char *ident_name, Type *type, IdentifierFlags flags);
TypeStruct     *generate_struct_type_with_data_and_count(Parser *parser, Type *type_pointed_to_by_data, char *struct_name);
TypeStruct     *generate_struct_for_slice(Parser *parser, Type *type_data);
AstFunctionDefn *reparse_generic_function(Parser *parser, AstFunctionDefn *generic, AstBlock *scope);
AstFunctionDefn *reparse_short_lambda(Parser *parser, AstFunctionDefn *lambda, AstBlock *scope);
bool            is_collections_file(Parser *parser, const char *file_path);
AstBlock       *reparse_loop_body(Parser *parser, AstFor *loop, AstBlock *scope, AstFunctionDefn *enclosing, AstIdentifier *iterator);
bool            reparse_type_list(Parser *parser, int token_index, AstBlock *scope, AstFile *file, DynamicArray *types);
Type           *reparse_extend_target(Parser *parser, AstExtend *extend, AstBlock *scope);
bool            reparse_default_values(Parser *parser, AstDeclaration *generic_decl, AstBlock *scope, DynamicArray *values);
AstDeclaration *reparse_struct_constant(Parser *parser, AstDeclaration *generic_decl, AstBlock *scope);
TypeStruct     *generate_empty_struct_type(Parser *parser, char *name);
TypePointer    *generate_pointer_to_type(Parser *parser, Type *type);
TypeArray      *generate_slice_of(Parser *parser, Type *type);
AstIdentifier  *add_member_to_struct_scope(Parser *parser, AstStruct *struct_defn, AstIdentifier *member);
void *ast_allocate(Parser *parser, size_t size);
int   align_value(int value, int alignment);
int   align_up(int value, int alignment);
bool  debug_break(Ast *site, char *filename, int line);

AstBlock *make_empty_struct_scope(Parser *parser, AstStruct *struct_defn);

void report_error_range(Parser *parser, Pos start, Pos end, const char *message, ...);
void report_error_ast(Parser *parser, const char* label, Ast *failing_ast, const char *message, ...);
void report_error_token(Parser *parser, const char* label, Token failing_token, const char *message, ...);


#define For(T, arr, body)                                      \
    for (int _i = 0; _i < (arr).count; _i++) {                 \
        T it = ((T *)(arr).items)[_i];                         \
        int it_index = _i;                                     \
        (void)it_index;                                        \
        body                                                   \
    }                                                          

