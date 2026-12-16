#ifndef AST_H
#define AST_H

#include "lexer.h"
#include "lib/table.h"
#include "lib/dynamic_array.h"
#include "lib/string_builder.h"
#include <stdint.h>

typedef struct AstDeclaration AstDeclaration;
typedef struct AstBlock AstBlock;
typedef struct AstStruct AstStruct;
typedef struct AstEnum AstEnum;
typedef struct AstFile AstFile;
typedef struct AstFunctionDefn AstFunctionDefn;
typedef struct Type Type;
typedef struct TypeTable TypeTable;
typedef struct TypeStruct TypeStruct;

typedef uint8_t   u8;
typedef uint16_t  u16;
typedef uint32_t  u32;
typedef uint64_t  u64;
typedef int8_t    i8;
typedef int16_t   i16;
typedef int32_t   i32;
typedef int64_t   i64;

typedef struct String {
    char *data;
    i64   len;
} String;

typedef enum AstKind {
    AST_ERR,
    AST_FILE,
    AST_BLOCK,
    AST_STRUCT,
    AST_STRUCT_LITERAL,
    AST_STRUCT_INITIALIZER,
    AST_ARRAY_LITERAL,
    AST_ENUM,
    AST_ENUMERATOR,
    AST_ENUM_LITERAL,
    AST_FUNCTION_DEFN,
    AST_FUNCTION_CALL,
    AST_ARGUMENT,
    AST_DECLARATION,
    AST_ASSIGNMENT,
    AST_DIRECTIVE,
    AST_IMPORT,
    AST_EXTERN,
    AST_RETURN,
    AST_DEFER,
    AST_TRY,
    AST_THROW,
    AST_BREAK_OR_CONTINUE,
    AST_IF,
    AST_SWITCH,
    AST_CASE,
    AST_SWITCH_ARM,
    AST_FOR,
    AST_WHILE,
    AST_EXPR,
    AST_EXPR_STMT,
    AST_TYPE,
    AST_RANGE_EXPR,
    AST_SEMICOLON_EXPR,
    AST_DEFAULT_VALUE, // 'default': the value a variable of the type wanted where it is written starts with
    AST_BINARY,
    AST_UNARY,
    AST_CAST,
    AST_TYPEOF,
    AST_SIZEOF,
    AST_IDENTIFIER,
    AST_SUBSCRIPT,
    AST_ACCESSOR,
    AST_MEMBER_ACCESS,
    AST_ARRAY_ACCESS,
    AST_LITERAL,
    AST_OPTIONAL_CHAIN, // a?.b and a?.m(), made by the typer
    AST_OPTIONAL_VALUE, // The value inside the optional of an AST_OPTIONAL_CHAIN
    AST_RUN,            // eval expr: the expression runs while compiling, and its value is a constant. See docs/compile_time.md
    AST_TYPE_VALUE,     // A type where a value is wanted, e.g t := User;: its descriptor, a *Type
    AST_INSERT,         // insertcode text: code from a string known while compiling, see docs/compile_time.md
    AST_EXTEND,         // An extend block. Its methods are statements of the file, the block itself isn't one
} AstKind;

typedef enum OperatorType {     // Here so that operators with the same symbols still can have different enumerations f.x unary minus and binary minus
    OP_LOGICAL_OR         = TOKEN_LOGICAL_OR,
    OP_LOGICAL_AND        = TOKEN_LOGICAL_AND,
    OP_DOUBLE_EQUAL       = TOKEN_DOUBLE_EQUAL,
    OP_NOT_EQUAL          = TOKEN_NOT_EQUAL,
    OP_NOT                = '!',
    OP_GREATER_THAN       = '>',
    OP_LESS_THAN          = '<',
    OP_GREATER_THAN_EQUAL = TOKEN_GREATER_EQUAL,
    OP_LESS_THAN_EQUAL    = TOKEN_LESS_EQUAL,

    OP_MINUS        = '-',
    OP_PLUS         = '+',
    OP_TIMES        = '*',
    OP_DIVIDE       = '/',
    OP_MODULO       = '%',
    OP_POWER        = 1,
    OP_UNARY_MINUS  = 2, // Picked arbitrarily. Should just not conflict with the others

    OP_BITWISE_AND = '&',
    OP_BITWISE_OR  = '|',
    OP_BITWISE_XOR = '^',
    OP_BITWISE_NOT = '~',
    OP_BITWISE_SHIFT_LEFT  = TOKEN_BITWISE_SHIFT_LEFT,
    OP_BITWISE_SHIFT_RIGHT = TOKEN_BITWISE_SHIFT_RIGHT,
    
    OP_DOT          = '.',
    OP_SUBSCRIPT    = '[',
    OP_FUNC_CALL    = '(',
    OP_ADDRESS_OF   = 3,
    OP_POINTER_DEREFERENCE = 4, // Picked arbitrarily. Should just not conflict with the others
    OP_SPREAD       = TOKEN_TRIPLE_DOT, // Spread operator e.g `foo(...args)`
    OP_AS           = TOKEN_AS,
    OP_OPTIONAL_DEFAULT = TOKEN_DOUBLE_QUESTION, // a ?? b
    OP_OPTIONAL_DOT     = TOKEN_QUESTION_DOT,    // a?.b
} OperatorType;

typedef enum AstFlags {
    AST_FLAG_COMPILER_GENERATED                    = 1 << 0,
    AST_FLAG_CG_EXPR_ASSIGNED_DIRECTLY_TO_VARIABLE = 1 << 1,
    AST_FLAG_IS_TYPE_CHECKED                       = 1 << 2, // Ast nodes that have this flag has gone through type checking
    AST_FLAG_IS_CODE_GENED                         = 1 << 3, // Set if the Ast Node has gone through codegeneration e.g function definitions, enums etc. so we don't duplicate symbols in the outputted .asm
    AST_FLAG_IS_C_VARARG                           = 1 << 4, // Set if the argument is a variadic c argument
    AST_FLAG_EXPR_IS_SPREADED                      = 1 << 5, // Set if the expression has had the operator ... applied to it
    AST_FLAG_IS_ARRAY_INDEX_INTO_POINTER           = 1 << 7, // Set on an array access on a pointer
    AST_FLAG_DECL_IS_CONSTANT_FUNCTION_DEFN        = 1 << 8, // Set on constant identifiers having a function as value
    AST_FLAG_IS_BEING_CHECKED                      = 1 << 9, // Set on a type alias while its type is resolved, to find aliases that refer to themselves
    AST_FLAG_HAS_ERRORS                            = 1 << 10, // Type checking it failed. It isn't checked again, see check_declaration_of()
    AST_FLAG_TREE_VALUE_OF_RESULTS                 = 1 << 11, // A call in a Code lambda that gives a value and an error, which is its value, e.g a.posts().count()
    AST_FLAG_THROWS_ON_ERROR                       = 1 << 12, // A call that gives an error which isn't taken, e.g 'text := os.readFile(p);'. The error is thrown
    AST_FLAG_OPERAND_CHECKED                       = 1 << 13, // An operand of an operator of its own, which was checked before the call that replaces the operator. It isn't checked again
    AST_FLAG_WARNED                                = 1 << 14, // A warning was given about it, so that an expression that is checked again doesn't warn twice
    AST_FLAG_DECL_IN_PROGRESS                      = 1 << 15, // A declaration that check_declaration_of() checks. Met again while checking it, its value uses itself
} AstFlags;

typedef struct Ast {
    AstKind  kind;
    AstFlags flags;
    AstFile *file;
    Pos      start;
    Pos      end;
} Ast;

// Where something is written in its file, from the start of its first token to the end of its last, e.g the f64 of
// 'n as f64'. A type is swapped for the type it resolves to, which is where that is declared, so a node keeps where its
// types are written. Zero when it isn't written, e.g a type that is inferred
typedef struct Span {
    Pos start;
    Pos end;
} Span;

typedef struct AstExpr {
    Ast   head;
    Type *type;
    struct AstExpr *replacement; // Set by the typer when the expression means another expression e.g xs[i] means *xs.indexRef(i) when xs is a collection. The backend lowers the replacement instead
} AstExpr;

typedef struct Namespace Namespace;

typedef struct AstFile {
    Ast          head;
    char        *text;
    char        *absolute_path;
    struct AstFile *generated_for; // Of build/generated.sd: the file whose insertcode's code this holds. It has the scope and namespace
                                   // of that file, so the code's declarations are that file's, and the path and text of generated.sd
    DynamicArray statements; // of Ast*
    DynamicArray imports;    // of AstImport*
    AstBlock    *scope;      // All exported declarations in this file e.g function definitions, struct definitions etc is contained here
    DynamicArray flattened_function_defns; // of AstFunctionDefn*. A list of all the functions found in this file, both at top-level or inner functions
    bool         is_parsed;
    bool         has_syntax_errors; // Statements with syntax errors were skipped, see skip_failed_statement()
    bool         reported_missing_close; // A '{' that has no '}' at the end of the file was reported
    DynamicArray blocks;           // of AstBlock*. Every block of the file, to find the scope at a position, see 'saad complete'
    bool         has_imported_builtin_string;

    Namespace   *ns;               // The namespace declared with 'namespace a.b;' at the top of the file, or NULL
    DynamicArray referenced_roots; // of char*. First names of qualified names e.g the 'math' in math.sin(x), so that their namespaces get loaded
    int          check_state;      // 0 not checked, 1 being checked, 2 checked. Files can use each other
    bool         scope_prepared;     // The names it sees are in its scope: its namespace, imports and uses (prepare_file_scope)
    bool         scope_ok;
    bool         methods_registered; // Its methods are on their types (register_methods_early)
    int         *line_starts;      // Where each line of text starts, made when first needed (see line_starts_of)
    int          line_count;
    int          std_state;        // Whether it is a file of the standard library, for the index: 0 not known yet, 1 it is, 2 it isn't
    Pos          ns_name_start; // The name in 'namespace a.b;', for an editor
    Pos          ns_name_end;
    int          number;           // The order it was found in, from 0 for the main file. Makes names unique, see local_identity_of()
    int          local_type_count; // The structs and enums declared in its functions so far, for their identities
    int          value_count;      // The $value names made so far, see parse_multi_assignment
} AstFile;

// A namespace e.g 'game.physics'. Any number of files, in any folders, can declare that they are in it with 'namespace game.physics;'
typedef struct Namespace {
    char        *name;
    DynamicArray paths;       // of char*. The files declaring the namespace
    DynamicArray files;       // of *AstFile. The parsed files of the namespace
    bool         is_standard; // Declared by the standard library. Other files cannot join it
    bool         queued;      // Its files are queued to be parsed already (parse_all_files)
    struct AstIdentifier **found; // A hash table of the declarations found by name already (find_namespace_declaration)
    int          found_size;
    int          found_count;
} Namespace;

typedef enum ImportKind {
    IMPORT_FILE,      // import "fmt"; The old way of importing all the declarations of a file. Deprecated
    IMPORT_NAMESPACE, // import math; or import math as m; Makes the namespace usable as a qualified name e.g math.sin(x)
    IMPORT_NAME,      // import math.sin; or import math.sin as s; A single declaration of a namespace
    IMPORT_USE,       // use os; Every public declaration of the namespace
} ImportKind;

typedef struct AstImport {
    Ast      head;
    Token    path_token;
    char    *string;
    char    *resolved_path;
    AstFile *imported_file;
    bool     is_prelude; // An import of the prelude that every file gets, e.g 'use collections;'. A file's own declarations win over the ones it imports
    bool     failed;     // The file or namespace wasn't found. It is reported, and left out (drop_failed_import in compiler.c)
    bool     declarations_imported; // Its declarations are in the scope of the file, before the imported file is checked. See check_file()
    bool     names_added; // The names it gives the file are in its scope, e.g the m of 'import math as m;'. See add_import_names()
    bool     names_ok;
    bool     declarations_ok;

    ImportKind kind;
    char      *path;  // The dotted path e.g "math.sin"
    char      *alias; // The name after 'as', or NULL
    char      *name;  // IMPORT_NAME: the name of the declaration e.g "sin"
    Namespace *ns;    // The namespace, found when the files are loaded
    Pos        path_start; // The dotted path e.g math.sin, for an editor
    Pos        path_end;
} AstImport;

typedef struct AstExtern {
    Ast       head;
    Token     extern_token;
    char     *extern_string;
    AstBlock *block;
} AstExtern;

typedef enum IdentifierFlags {
    IDENTIFIER_IS_NAME_OF_ENUM      = 1 << 0,
    IDENTIFIER_IS_NAME_OF_STRUCT    = 1 << 1,
    IDENTIFIER_IS_NAME_OF_FUNCTION  = 1 << 2,
    IDENTIFIER_IS_STRUCT_MEMBER     = 1 << 3,
    IDENTIFIER_IS_STRUCT_METHOD     = 1 << 4,
    IDENTIFIER_IS_CONSTANT          = 1 << 5,
    IDENTIFIER_IS_CONSTANT_FUNCTION_DEFN = 1 << 6,
    IDENTIFIER_IS_RESOLVED          = 1 << 7,
    IDENTIFIER_IS_BUILTIN_FUNCTION  = 1 << 8,
    IDENTIFIER_IS_TYPE_ALIAS        = 1 << 9,  // e.g Byte :: u8; or IntList :: List<int>; Also set on the type parameters bound in an instance of a generic
    IDENTIFIER_IS_NAMESPACE         = 1 << 10, // The name of an imported namespace e.g the 'm' of 'import math as m;'
    IDENTIFIER_IS_AMBIGUOUS         = 1 << 11, // Brought into scope by more than one 'use'. Using it is an error, see 'ambiguous'
    IDENTIFIER_IS_IMPORTED_NAME     = 1 << 12, // A copy made by 'import math.sin;' or 'import math.sin as s;'
    IDENTIFIER_IS_PRIVATE           = 1 << 13, // @private. Only visible inside its own namespace, or its own file if it has no namespace
    IDENTIFIER_IS_DEPRECATED        = 1 << 14, // @deprecated("message"). Using it gives a warning
    IDENTIFIER_IS_GLOBAL            = 1 << 15, // A variable at the top of a file e.g 'count := 0;'. It lives in the data of the program
    IDENTIFIER_IS_POISONED          = 1 << 16, // Its declaration has errors. Using it fails without another error, so one mistake gives one error
    IDENTIFIER_IS_EMBEDDED          = 1 << 17, // @embed on a struct member. Its members and methods can be used on the struct it is in
    IDENTIFIER_IS_THREAD_LOCAL      = 1 << 18, // @threadLocal on a global variable. Each thread has its own, see thread_block in ir_lower.c
    IDENTIFIER_IS_EXTEND_STATIC     = 1 << 19, // A @static function of an extend block. It is added to the static members of the type, not to the file
} IdentifierFlags;

typedef struct AstIdentifier {
    Ast      head;
    char    *name;
    Type    *type;
    Type    *constraint; // Of a type parameter: the interface its type must be, e.g the Shape of <S: Shape>
    AstExpr *value;     // The value the identifier is set to in a declaration. @Note: Only available after typechecking
    IdentifierFlags flags;

    AstBlock       *scope; // The scope this identifier was declared in
    AstDeclaration *decl; // The declaration it belongs to

    bool           holds_frame_closure;   // A local that was given a lambda with captures, which can't leave the function (docs/closures.md)
    AstExpr       *code;   // Of a parameter of type Code, in the copy of the function made for a call: the code of its
                           // argument, checked where it was written
    AstBlock      *code_scope;   // ... and the scope and file where it was written, where the values of a lambda in it are made
    AstFile       *code_file;
    struct AstFunctionDefn *code_function;
    AstExpr       *known_code;   // A local given a part of a Code that is known while compiling, e.g b := c as *ast.BinaryExpr: the part
    AstIdentifier *known_from;   // ... and the Code parameter it is a part of
    char          *known_string; // A local given what is known of a Code, e.g name := b.name: the string, or of op := b.op the name of its value, e.g "equal"
    signed char    known_bool;   // A local given a condition that is known, e.g isEqual := b.op == .equal: 1 + its value, or 0
    AstIdentifier *ident_override; // Set on certain identifiers to tell codegen to use a lowered identifier representation instead. E.g variadic parameters are overriden
    int member_index;   // Used to know the insertion order of a struct member
    int member_offset;  // Relative positive offset of the member within the struct
    int stack_offset;

    Namespace     *ns;                 // IDENTIFIER_IS_NAMESPACE: the namespace
    DynamicArray   ambiguous;          // IDENTIFIER_IS_AMBIGUOUS: of *AstIdentifier. The declarations with this name
    AstIdentifier *imported_from;      // IDENTIFIER_IS_IMPORTED_NAME: the declaration it is a copy of
    char          *deprecated_message; // IDENTIFIER_IS_DEPRECATED
    DynamicArray   attributes;         // of *AstStructLiteral. The values of the custom attributes of a struct member e.g @json.Field(name: "id")
    bool           is_read;            // Its value is used somewhere, not only given one. A variable that isn't is warned about
} AstIdentifier;

typedef enum DeclarationFlags {
    DECLARATION_TYPED                 = 1 << 0,
    DECLARATION_TYPED_NO_EXPR         = 1 << 1,
    DECLARATION_INFER                 = 1 << 2,
    DECLARATION_CONSTANT              = 1 << 3,
    DECLARATION_IS_STRUCT_MEMBER      = 1 << 4,
    DECLARATION_IS_FUNCTION_PARAMETER = 1 << 6,
    DECLARATION_IS_COMPILER_GENERATED = 1 << 7,
    DECLARATION_TYPE_ALIAS            = 1 << 8, // e.g Byte :: u8; The aliased type is in 'type'. Also has DECLARATION_CONSTANT
    DECLARATION_NEWTYPE               = 1 << 9, // e.g Meters :: newtype f64; A new type made of 'type'. Also has DECLARATION_TYPE_ALIAS
} DeclarationFlags;

typedef struct AstDeclaration {
    Ast              head;
    DynamicArray     idents; // of *AstIdentifier
    Type            *type;   // type is *TypeTuple if doing a multi declaration
    Span             written_type; // Where type is written, e.g the int of n: int
    DynamicArray     values; // of *AstExpr. For a struct member, its default value
    DeclarationFlags flags;
    int              values_token_index; // The first token of the values. Instances of generic structs parse the default values of their members again from here
    int              first_token_index;  // The first token of the declaration. Instances of generic structs parse their constants again from here
    bool             is_static;          // @static: a function of the type inside a struct. Instances of generic structs parse it again as one
} AstDeclaration;

typedef enum AssignOp {
    ASSIGN_EQUAL        = '=',
    ASSIGN_PLUS_EQUAL   = TOKEN_PLUS_EQUAL,
    ASSIGN_MINUS_EQUAL  = TOKEN_MINUS_EQUAL,
    ASSIGN_TIMES_EQUAL  = TOKEN_TIMES_EQUAL,
    ASSIGN_DIVIDE_EQUAL = TOKEN_DIVIDE_EQUAL,
    ASSIGN_MODULO_EQUAL      = TOKEN_MODULO_EQUAL,
    ASSIGN_XOR_EQUAL         = TOKEN_XOR_EQUAL,
    ASSIGN_OR_EQUAL          = TOKEN_OR_EQUAL,
    ASSIGN_AND_EQUAL         = TOKEN_AND_EQUAL,
    ASSIGN_SHIFT_LEFT_EQUAL  = TOKEN_SHIFT_LEFT_EQUAL,
    ASSIGN_SHIFT_RIGHT_EQUAL = TOKEN_SHIFT_RIGHT_EQUAL,
} AssignOp;

typedef struct AstAssignment {
    Ast       head;
    AstExpr  *lhs;
    AssignOp  op;
    AstExpr  *expr;
    AstExpr  *operator_call;                  // a += b with an operator + of the program: the call operator +(a, b), stored at a
    struct AstOptionalValue *operator_place;  // Its first operand, the value at the place a, which is evaluated once
} AstAssignment;

typedef enum DirectiveKind {
    DIRECTIVE_INVALID,
    DIRECTIVE_IMPORT,
    DIRECTIVE_EXTERN,
} DirectiveKind;

extern const char *directive_names[]; // Defined in ast.c

typedef enum Abi {
    ABI_INVALID,
    ABI_C,
} Abi;

typedef struct AstDirective {
    Ast           head;
    DirectiveKind kind;
    union {
        char      *import_name;
        Abi        extern_abi;
    };
} AstDirective;

typedef enum BlockKind {
    BLOCK_INVALID,
    BLOCK_IMPERATIVE,
    BLOCK_DECLARATIVE, // a struct or enum
} BlockKind;

typedef struct AstBlock {
    Ast           head;
    BlockKind     kind;
    AstBlock     *parent;
    DynamicArray  statements;
    DynamicArray  identifiers; // of *AstIdentifier
    AstFunctionDefn *enclosing_function; // The function this scope was made in or null if in global scope
    AstStruct       *belongs_to_struct;        // If the scope is a struct scope, this is set to that struct
    int           scope_number; // Only for debug purposes

    // A hash table of the names of identifiers, to find one without going through all of them: a file scope gets every
    // name of the namespaces it uses. Made when it is first needed, and kept up to date as names are added at the end
    // (see find_identifier_in_scope). Slots hold an index into identifiers, plus one, or 0 when empty
    int          *lookup;
    int           lookup_capacity;  // A power of two
    int           lookup_count;     // The identifiers that are in it: the first lookup_count
    void         *lookup_items;     // identifiers.items when they were put in it. Another one is another array
} AstBlock;

typedef struct AstStruct {
    Ast            head;
    AstIdentifier *identifier;
    AstBlock      *members;
    AstBlock      *static_members;
    AstBlock      *methods;
    bool           is_static_struct; // All members in this struct are constants

    // Generics
    DynamicArray   type_params;      // of *AstIdentifier. Set if this is a generic struct e.g List :: struct <T> {...}. Generic structs are never sized themselves, only their instances are
    DynamicArray   instances;        // of *TypeStruct. All the instantiations of this generic struct, e.g List<int>, List<float>
    AstStruct     *generic_struct;   // Set on an instance to the generic struct it was instantiated from
    DynamicArray   type_args;        // of *Type. Set on an instance to the (resolved) types it was instantiated with

    DynamicArray   inside_methods;   // of *AstDeclaration. The methods declared inside the struct. They are not members of the struct
    bool           is_anonymous;     // e.g struct { name: string; age: int; }. Anonymous structs with the same members are the same type
    bool           is_attribute;     // Marked with @attribute, so its values can be given to struct members e.g @json.Field(name: "id")
    bool           is_union;         // Shape :: union { circle: Circle; empty; }. The first member is the hidden '$tag' (u32), the index of the variant + 1
    bool           is_interface;     // Shape :: interface { area :: method () -> f64; }. Its members are the hidden '$value' and '$table' (*void): the
                                     // value and the methods of its type. Its methods have no bodies. See docs/interfaces.md
                                     // that is held. The other members are the variants, which all start at the same offset
    int            implements_token_index; // The first type of @implements(...) before it, or 0
    Token          implements_at;
    DynamicArray   implemented;            // of *TypeStruct. The interfaces it implements, resolved, with those of extend blocks
    bool           implemented_known;
} AstStruct;

typedef struct AstEnum {
    Ast head;

    AstIdentifier *identifier;
    DynamicArray   enumerators; // of *AstEnumerator
    bool           is_anonymous; // e.g enum { open, closed }. Anonymous enums with the same enumerators are the same type
    bool           is_flags;     // enum flags { a, b, c }: the values are 1, 2, 4, ..., and are combined with | & ^ ~
    bool           is_being_checked; // Set while check_enum_defn() runs, so a value can't make the enum check itself again

    // A kind enum: its values may have subtypes, 'struct: TypeStruct', and groups of values may have names,
    // 'expr: Expr { name: Name, binary: Binary }' (docs/kind_enums.md). The values of a group are in enumerators, in order
    DynamicArray   groups;         // of *AstEnumerator with is_group, in the order they are written
    AstBlock      *scope;          // Where it is declared: the names of its subtypes are found there
    bool           has_subtypes;   // A value or a group has a subtype: x.kind == .v narrows x
    Type          *base;           // 'enum: Node': the struct it is the kind of (a TypeStruct once checked), or null
    struct AstIdentifier *kind_member;  // The member of the base that has the enum, e.g kind of Node. Set when checked
    bool           base_checked;   // The base and the subtypes were checked (with errors or not)
    bool           failed;         // Its check had errors, which are reported once
} AstEnum;

typedef struct AstEnumerator {
    Ast      head;
    AstEnum *parent;
    char    *name;
    AstExpr *expr;  // null if auto-incremented enum
    int      value; // Evaluated value set by the typer
    int      index;

    Type    *subtype;      // 'struct: TypeStruct': what a struct whose kind is this value (or one in this group) is, or null
    bool     is_group;     // 'expr: Expr { ... }': a name for the values written in its braces. It has no value of its own
    struct AstEnumerator *group;  // The group it is written in, or null
    int      depth;        // How many groups it is written in
} AstEnumerator;

typedef struct AstEnumLiteral {
    AstExpr head;

    AstIdentifier *identifier;
    AstEnumerator *enum_member;
    Type          *explicit_type; // Set for a value of an anonymous enum e.g enum { open, closed }.open
} AstEnumLiteral;

typedef enum CallingConv {
    CALLING_CONV_SAAD,  // See the ABI in emit_function_defn or emit_function_call for the "spec" on this
    CALLING_CONV_MSVC,
    // CALLING_CONV_SYSTEM_V,
    // CALLING_CONV_C_DECL,
    // CALLING_CONV_STD_CALL,
    // CALLING_CONV_FAST_CALL,
} CallingConv;

typedef struct AstFunctionDefn {
    AstExpr         head;
    AstIdentifier  *identifier;
    struct AstRun  *enum_static_value; // An instance of a @static function of every enum read like a constant, e.g Color.names: its value
    Token           method_token;  // set if its a method
    Token           paren_start_token;
    AstIdentifier  *receiver;   // set if its a method and is just a short-hand for the 0'th parameter
    TypeStruct     *receiver_struct; // set to the struct of the receiver type (as currently methods can only be defined on structs)
    DynamicArray    parameters; // of *AstIdentifier
    int             variadic_parameter_index; // set to the index of a variadic parameter in the parameter list
    int             default_parameter_index;   // set to the first index where a default parameter appears. Set to -1 if the function contains no default parameters
    DynamicArray    return_types;  // of *Type
    DynamicArray    written_returns; // of Span. Where each of return_types is written, e.g int and string of -> (int, string)
    AstBlock       *body;
    CallingConv     calling_convention;
    bool            is_method;
    bool            is_lambda;
    bool            is_short_lambda;     // x => expr. The types of its parameters come from where it is used
    bool            infer_return_type;   // The return type is the type of the expression of a short lambda
    bool            has_code_params;     // A parameter is of type Code: the function is copied and put in where it is called
    bool            is_enum_constant;    // A constant of extend enum E, e.g count :: E.type.values.count: a function of E that runs
                                         // while compiling, once for each enum, and E.count is its value
    bool            is_code_lambda;      // A short lambda given for an ast.Expr<F>: a closure, whose tree is read too, e.g by dbms. A call in it
                                         // that gives a value and an error is its value, e.g p.author() of p => p.author().name
    bool            runs_only_as_tree;   // ... which uses a call that gives a value and an error as its value, e.g p.author().name,
                                         // so it can only be read as a tree, e.g by dbms, and not run with insertcode
    bool            is_extern;
    bool            is_given_method;     // A method of an interface with a body: given to the types that @implements it, with self: *Self
    bool            is_interface_method; // A method of an interface, without a body. A call of it goes through the table of the interface value
    char           *extern_library; // The library of an extern function, e.g "kernel32.dll". NULL for the C runtime
    char           *extern_library_path; // The file of a library written as a path, e.g ".../lib/raylib.dll". NULL for sys: and C
    bool            is_variadic;
    bool            has_default_parameters;

    // Misc. stuff
    AstFunctionDefn *parent_function;
    DynamicArray     captures;   // Of a lambda: the locals of the functions around it that it uses (AstIdentifier *), copied
                                 // when it is made. See docs/closures.md

    // Parser specific stuff
    bool            parser_is_inside_parameter_list;

    // Codegen specific stuff
    int   num_bytes_locals;      // Number of bytes allocated for variables in the function
    int   num_bytes_temporaries; // Number of bytes allocated for temporaries in the function
    int   base_ptr;              // Where rbp is currently at in codegen
    int   temp_ptr;              // Offset to allocate temporary stack locations (used for function calls and function arguments). The lifetime of the temporary storage is as long as a statement, to allow expressions to be fully evaluated
    int   return_label;
    char *display_name;          // The name in the program, for a debugger, e.g json.Parser.parse or max<int>. Unlike symbol_name, nothing is mangled
    char *symbol_name;           // The assembly symbol name for the function call. Methods gets a prefix symbolname in the outputted asm to be namespaced to their receiver. E.g `foo :: method (bar: Bar)` would get an asm function name: `Bar.foo:`
    
    DynamicArray    lowered_return_params;  // of *AstIdentifier
    DynamicArray    lowered_params;         // of *AstIdentifier. A lowered representation of the parameter list with hidden return parameters / methods and all

    // Generics
    DynamicArray     type_params;       // of *AstIdentifier. Set if this is a generic function e.g max :: <T>(...). Generic functions are never checked or lowered themselves, only their instances are
    int              first_token_index; // Index of the first token of the function. Each instance of a generic function is made by parsing the function again from here
    DynamicArray     instances;         // of *AstFunctionDefn. All the instantiations of this generic function
    AstFunctionDefn *generic_function;  // Set on an instance to the generic function it was instantiated from
    DynamicArray     type_args;         // of *Type. Set on an instance to the types it was instantiated with
    char            *instance_name;     // Set on an instance to a readable name e.g "max<int>"
    char            *instance_key;      // Set on an instance to the name with namespaces e.g "max<raylib.Color>", which tells instances apart

    bool             is_registered_method; // Set when the method has been added to the methods of its receiver struct
    TypeStruct      *method_struct;        // A generic method of a struct that isn't generic e.g 'choice :: method <T>(r: *Random, xs: []T) -> T'. Its instances are plain functions

    // Methods declared inside a struct e.g 'get :: method (key: K) -> V' inside Map :: struct <K, V> {...}. They are turned into the same
    // as a method declared outside the struct with an implicit 'self' receiver e.g 'get :: method <K, V>(self: *Map<K, V>, key: K) -> V'
    AstStruct       *self_struct;     // The struct the method is declared inside. Set if the method has an implicit 'self'
    bool             self_is_mutable; // Declared as 'method *'. Otherwise 'self' is read-only
    struct AstExtend *static_of;      // The extend block of a @static function in it, e.g 'extend Point { @static origin :: () -> Point {...} }'
    Type             *static_target;  // The type of that extend block, which the function is a static member of
    struct AstExtend *extend_of;      // The extend block the method is declared in, e.g 'extend Grid<T> { at :: (...) }'. It has an implicit 'self' too

    int              operator_token;    // An operator of its own e.g 'operator + :: (a: Vector2, b: Vector2) -> Vector2', the token of '+'. See docs/operators.md
    bool             no_overflow_check; // @noOverflowCheck: its integer arithmetic wraps around instead of throwing a Panic on overflow
    AstStruct       *static_struct;   // The struct a function constant is declared inside e.g 'make :: (capacity := 2) -> List<T>' in List :: struct <T> {...}
} AstFunctionDefn;

// An extend block, e.g 'extend raylib.Vector2 { length :: () -> f32 {...} }' or 'extend Grid<T: Printable> {...}'. Its methods
// are methods declared outside of the type with 'self: *Type' as their first parameter, and its type parameters by position
typedef struct AstExtend {
    Ast          head;               // From 'extend' to the '}' of the block
    char        *type_name;          // e.g raylib.Vector2, or NULL for a type that is no name e.g int
    DynamicArray type_params;        // Of AstIdentifier *, with their requirements
    int          type_token_index;   // The first token of the type, to parse its type again for each method
    Token        extend_token;
    bool         is_slice;           // extend []T { ... }: methods of slices, with self a []T by value
    bool         is_flags;           // extend enumflags F { ... }: methods of all enum flags, with self an F by value
    bool         is_enum;            // extend enum E { ... }: @static functions of every enum, e.g Color.names, see enum_statics of Parser
    int          implements_token_index; // The first type of @implements(...) before it, or 0
    Token        implements_at;
    AstFile     *file;
} AstExtend;

typedef struct AstArgument {
    Ast            head;
    AstExpr       *value;
    AstIdentifier *ident;       // set if its a positional argument
    int            param_index; // set to the parameter index that the positional argument is initializing
    int            vararg_index;
    bool           is_vararg;
    bool           is_default;  // Not written: the default value of its parameter, which the typer added
} AstArgument;

typedef struct AstFunctionCall {
    AstExpr          head;
    AstIdentifier   *identifer;
    AstExpr         *expression; // Expression that the function is called on. E.g `foo()`. In this case 'foo' is the identifier expression that the function call is made on
    Token            paren_start_token;
    AstFunctionDefn *func_defn;         // The called function
    DynamicArray     arguments;         // of *AstArgument
    int              first_positional_argument_index;
    bool             is_method_call;    // If the function is called with an implicit self parameter in which the function definition is a method
    bool             is_member_call;    // If the function is called on a member of a struct. Member calls does not take an implicit 'self' parameter
    bool             is_lambda_call;    // If the function symbol name is not known at compile time, and we only have a function pointer. Some languages calls these annonymous functions
    bool             has_positional_arguments;
    DynamicArray     type_args;              // of *Type. The type arguments given at the call e.g the f64 in max<f64>(a, b)
    DynamicArray     written_type_args;      // of Span. Where each of type_args is written

    DynamicArray     lowered_arguments;      // of *AstExpr. A lowered representation of the argument list including hidden return arguments
    Type            *results;                // With AST_FLAG_THROWS_ON_ERROR: all the results, with the error last
    bool             is_inline;              // A call of a function with Code parameters: func_defn is its copy for this call, which is put in here
    bool             is_compile_time_only;   // compiler.warning, info or hint that was reported while compiling: nothing to lower
} AstFunctionCall;

typedef struct AstExprStmt {
    AstExpr  head;
    AstExpr *expr;
} AstExprStmt;


typedef struct AstTypeof {
    AstExpr  head;
    AstExpr *expr;
} AstTypeof;

// eval expr: a function of no parameters that gives the expression, run while compiling. The typer puts the literal of its
// value in its place (head.replacement)
// A type where a value is wanted, e.g 't := User;' or 'int': its descriptor, a *Type (see docs/compile_time.md)
typedef struct AstTypeValue {
    AstExpr  head;
    Type    *type;
    bool     is_name;   // Written as the name of a type, e.g int in int.type, so on the left of '.' it is the type
} AstTypeValue;

// insertcode text: the text, a string known while compiling (usually eval f()), is parsed where it is written and checked
// like code written there. As a statement it gives statements, in an expression an expression (head.replacement). The
// text is added to build/generated.sd, so errors and the debugger point there
typedef struct AstInsert {
    AstExpr          head;
    AstExpr         *text;
    bool             is_statement;
    AstBlock        *scope;        // The block it is in, where the names of its statements are declared
    AstFunctionDefn *function;     // The function it is in
    DynamicArray     statements;   // of Ast *. Of a statement, once it is checked
    bool             inserted;
    bool             generated;    // Its code is in build/generated.sd, from first_token on
    int              first_token;
    int              names_before; // The names of its scope before its code, which are poisoned after an error
    bool             running;      // Its text is being made, e.g by an eval that checks the file it is in
    bool             is_top_level; // At the top of a file: its declarations are the file's, see run_inserts_early()
} AstInsert;

typedef struct AstRun {
    AstExpr          head;
    AstFunctionDefn *thunk;
    void            *value;   // RunValue (ir.h): the value of a struct, array, ... copied out of the interpreter. A number, a bool or a string is a literal in head.replacement
} AstRun;

typedef struct AstSizeof {
    AstExpr  head;
    Type    *type;
    Span     written_type; // Where type is written, inside the parens
} AstSizeof;

// defer statement; or defer { ... }: the statement runs when the block it is in ends, also by return, break or continue
typedef struct AstDefer {
    Ast  head;
    Ast *statement;
} AstDefer;

// try { ... } catch (err) { ... }: an error thrown in the body goes to the handler, as err
typedef struct AstTry {
    Ast            head;
    AstBlock      *body;
    AstIdentifier *error;    // The name of the error in the handler
    AstBlock      *handler;
} AstTry;

// throw err;
typedef struct AstThrow {
    Ast      head;
    AstExpr *value;
    Type    *error_type;   // error: the value is converted to it, e.g a *QueryError that embeds Error
} AstThrow;

typedef struct AstReturn {
    Ast              head;
    DynamicArray     values; // of *AstExpr
    AstFunctionDefn *enclosing_function;
} AstReturn;

typedef struct AstIf {
    Ast           head;
    AstExpr      *condition;
    AstBlock     *then_block;
    AstBlock     *else_block;
    DynamicArray  else_ifs;  // of *AstIf
    bool          is_known;     // Its condition is known while compiling, e.g c.kind == .binary of a Code c. Only the block
    AstBlock     *known_block;  // that runs is checked and compiled: this one, or none when it is NULL
} AstIf;

// switch status { case .open { ... } case 1..5 { ... } else { ... } }   One value per case. Cases right after each other share the block
// switch v in shape { case .circle { v is the Circle } }                  for a union
// choice := switch x { case 1 => "icecream"; else => "mango"; }         as an expression, each case gives a value
typedef struct AstCase {
    Ast           head;
    DynamicArray  values;   // of *AstExpr. Values or ranges (a..b, a...b). Empty for the else
    AstBlock     *block;    // For a switch expression, a block with the AstSwitchArm of the case
    bool          is_else;
} AstCase;

typedef struct AstSwitch {
    AstExpr        head;    // An expression for a switch expression, otherwise only its Ast is used
    AstExpr       *subject;
    Token          binding; // The name after 'switch' in 'switch v in shape'. TOKEN_NONE if there is none
    DynamicArray   cases;   // of *AstCase
    AstBlock      *lowered; // Made by the typer: a hidden local with the subject and a chain of ifs. This is what is lowered
    bool           is_expression;
    bool           is_if_then;    // if c then a else b: a switch on c with 'case true => a;' and 'else => b;'
    bool           is_exhaustive; // Has an else, or handles every value of an enum or union. Set by the typer
    Type          *result_type; // The type of the value of a switch expression
    int            result_slot; // Used while lowering a switch expression: the slot its value is stored in
} AstSwitch;

// The value of a case of a switch expression e.g the "icecream" in 'case 1 => "icecream";'. It stores the value in the result of the switch
typedef struct AstSwitchArm {
    Ast        head;
    AstExpr   *value;
    AstSwitch *owner;
} AstSwitchArm;

typedef enum ForKind {
    FOR_WITH_NAMED_ITERATOR,
    FOR_WITH_NAMED_ITERATOR_AND_INDEX,
    FOR_WITH_EXPR,
    FOR_INFINITY_AND_BEYOND,
} ForKind;

typedef struct AstFor {
    Ast            head;
    ForKind        kind;
    AstIdentifier *iterator;
    AstIdentifier *index;
    AstExpr       *iterable;
    AstBlock      *body;
    Token          asterix;
    bool           is_by_pointer;
    int            body_token_index;  // The '{' of the body, which a loop over the arguments of a known call parses again for each
    struct AstBlock *unrolled;        // for arg in call.args of a known call: a copy of the body for each argument, in place of the loop

    int post_expression_label; // Set in CodeGenerator so break and continue know where to branch to
    int done_label;
} AstFor;

typedef struct AstWhile {
    Ast       head;
    AstExpr  *condition;
    AstBlock *body;

    int condition_label; // Set in CodeGenerator so break and continue know where to branch to
    int done_label;
} AstWhile;

typedef struct EnclosingLoop EnclosingLoop;

typedef struct EnclosingLoop {
    EnclosingLoop *parent;
    TokenType type;  // Either TOKEN_FOR or TOKEN_WHILE
    union {
        AstFor   *for_loop;
        AstWhile *while_loop;
    };
} EnclosingLoop;

typedef struct AstBreakOrContinue {
    Ast           head;
    Token         token;           // Either TOKEN_BREAK or TOKEN_CONTINUE
    EnclosingLoop *enclosing_loop;
} AstBreakOrContinue;

typedef struct AstRangeExpr {
    AstExpr  head;
    AstExpr* start;
    AstExpr* end;
    bool     inclusive;
} AstRangeExpr;

typedef struct AstSemicolonExpr {
    AstExpr  head;
} AstSemicolonExpr;

typedef struct AstBinary {
    AstExpr    head;
    TokenType  operator;
    AstExpr   *left;
    AstExpr   *right;
} AstBinary;

typedef struct AstArrayAccess {
    AstExpr  head;
    AstExpr *left;
    AstExpr *index_expr;
    Token    open_bracket;
    Token    close_bracket;
} AstArrayAccess;

typedef enum MemberAccessFlags {
    MEMBER_ACCESS_FLAGS_RHS_IS_FUNCTION_CALL = 1 << 0,  // e.g `myStruct.foo()`. Not set if rhs is a method call
    MEMBER_ACCESS_FLAGS_OPTIONAL_CHAIN       = 1 << 1,  // a?.b
} MemberAccessFlags;

typedef enum MemberAccessKind {
    MEMBER_ACCESS_STRUCT_MEMBER,
    MEMBER_ACCESS_STATIC_STRUCT_MEMBER,
    MEMBER_ACCESS_ENUM_MEMBER,
} AccessorKind;

typedef struct AstMemberAccess {
    AstExpr head;

    AstExpr *left;
    AstExpr *right;
    
    TypeStruct    *struct_type;

    MemberAccessFlags flags;
    
    AccessorKind access_kind;
    union {
        AstEnumerator *enum_member;
        AstIdentifier *struct_member;
    };
} AstMemberAccess;

// The value inside an optional (or what a pointer points to) in an AST_OPTIONAL_CHAIN. It is only read when there is one
typedef struct AstOptionalValue {
    AstExpr head;
    void   *lowered; // The place of the value, set by the backend while it lowers the chain
} AstOptionalValue;

// a?.b or a?.m(x). 'inner' is the access or call with 'value' as its receiver, and the chain is an optional of its type:
// empty when 'left' is empty (or a null pointer), otherwise inner wrapped in an optional
typedef struct AstOptionalChain {
    AstExpr           head;
    AstExpr          *left;
    AstOptionalValue *value;
    AstExpr          *inner;
    bool              through_pointer; // left is a pointer, not an optional
} AstOptionalChain;

typedef struct AstUnary {
    AstExpr head;

    OperatorType operator;
    AstExpr     *expr;
} AstUnary;

typedef struct AstCast {
    AstExpr  head;
    AstExpr *expr;
    Type    *cast_to;     // Explicit type cast e.g "x as f64"
    Span     written_to;  // Where cast_to is written
    bool     is_as_cast;  // E.g `a := 5 as int`
    bool     with_ok;     // `c, ok := s as *Circle` of an interface: the pointer and if it is that type, instead of a Panic when it isn't
    bool     is_type_test; // If an interface is of the type, a bool. For the cases of a switch on an interface
    bool     is_error_cast; // `q, ok := err as *QueryError` of an error: the error of that type, in it or in its causes
} AstCast;

typedef struct AstStructLiteral {
    AstExpr       head;
    Type         *explicit_type; // In `v := Vector2{4, 9}`, the explicit_type is Vector2
    Span          written_type;  // Where explicit_type is written
    DynamicArray  initializers; // of *AstStructInitializer
} AstStructLiteral;

typedef struct AstStructInitializer {
    Ast            head;
    AstIdentifier *designator;  // null if no explicit member name is used
    AstExpr       *value;
    AstIdentifier *member;      // member that this initializer is initializing
} AstStructInitializer;

typedef struct AstArrayLiteral {
    AstExpr head;
    DynamicArray expressions; // of *AstExpression. The values of a map literal
    DynamicArray keys;        // of *AstExpression. Set for a map literal e.g ["alice": 31, "bob": 27]
    bool         is_map_literal;
    int base_offset;          // used in CodeGenerator

    // A literal of a collection type e.g 'xs: [..]int = [1, 2, 3];' builds the collection in a hidden local by calling its methods
    AstDeclaration *collection_decl;  // The hidden local
    DynamicArray    collection_calls; // of *AstFunctionCall e.g tmp.reserve(3), tmp.add(1), ...
    AstExpr        *collection_value; // The hidden local as an expression
} AstArrayLiteral;

typedef enum LiteralKind {
    LITERAL_BOOLEAN     = TOKEN_LITERAL_BOOLEAN,
    LITERAL_INTEGER     = TOKEN_LITERAL_INTEGER,
    LITERAL_FLOAT       = TOKEN_LITERAL_FLOAT,
    LITERAL_STRING      = TOKEN_LITERAL_STRING,
    LITERAL_NULL        = TOKEN_LITERAL_NULL,
    LITERAL_IDENTIFIER  = TOKEN_LITERAL_IDENTIFIER,
} LiteralKind;

typedef struct AstLiteral {
    AstExpr head;

    LiteralKind kind;
    As_value    as;
} AstLiteral;

const char *ast_to_str(Ast *ast); // Defined in ast.c


////////////////////////////////////////////////////////////////////////////////////////////////////////
//   Types
////////////////////////////////////////////////////////////////////////////////////////////////////////

typedef struct TypeStruct TypeStruct;

typedef enum TypeKind {
    TYPE_INVALID,
    TYPE_NAME,   // This type is here, when we don't know the actual type yet. F.x 'a : Car', Car might refer to a struct or an enum that we only resolve in the typing phase
    TYPE_VOID,
    TYPE_BOOL, 
    TYPE_INTEGER,
    TYPE_FLOAT,
    TYPE_STRING,
    TYPE_ARRAY,
    TYPE_POINTER,
    TYPE_STRUCT,
    TYPE_ENUM,
    TYPE_FUNCTION,
    TYPE_TUPLE,
    TYPE_VARIADIC,
    TYPE_ANY,
    TYPE_GENERIC_INSTANCE, // Like TYPE_NAME, but with type arguments e.g List<int>. Is replaced by the instantiated struct in the typing phase
    TYPE_FROM_VALUE,       // eval expr or typeof(expr) where a type is written. Is replaced by that type in the typing phase
    TYPE_CODE,             // ast.Code, ast.Expr<T> or e.g ast.FunctionCall: a parameter that takes the code of its argument instead of its value, see TypeCode
} TypeKind;

typedef enum TypeFlags {
    TYPE_IS_FULLY_SIZED = 1 << 0,
} TypeFlags;

typedef struct Type {
    Ast       head;
    TypeKind  kind;
    TypeFlags flags;
    int       size; // Size in bytes
    char     *name; // A name to a struct or enum

    // A newtype e.g 'Meters :: newtype f64;' is a copy of the type it is made of, so the backend sees an f64, with the name
    // that declares it as its identity: it is only equal to itself. See check_type_alias()
    struct AstIdentifier *newtype;
    struct TypeStruct    *newtype_methods; // The methods of a newtype that isn't a struct, e.g toFeet :: method (m: Meters)
    struct Type          *newtype_base;    // The type it is made of, e.g f64. A value is cast between the two, e.g m as f64
} Type;

typedef enum PrimitiveKind {
    PRIMITIVE_INVALID,

    PRIMITIVE_UINT, // alias for u32
    PRIMITIVE_U8,
    PRIMITIVE_U16,
    PRIMITIVE_U32,
    PRIMITIVE_U64,
    PRIMITIVE_INT, // alias for i32
    PRIMITIVE_I8,
    PRIMITIVE_I16,
    PRIMITIVE_I32,
    PRIMITIVE_I64,

    PRIMITIVE_FLOAT, // alias for f32
    PRIMITIVE_F32,
    PRIMITIVE_F64,

    PRIMITIVE_CHAR, // alias for u8
    PRIMITIVE_BOOL,
    PRIMITIVE_VOID,

    PRIMITIVE_UNTYPED_INT,
    PRIMITIVE_UNTYPED_FLOAT,

    PRIMITIVE_COUNT,
} PrimitiveKind;

typedef struct TypeArray TypeArray;

typedef struct TypePrimitive {
    Type           head;
    PrimitiveKind  kind;
    char          *name;
} TypePrimitive;


extern TypePrimitive primitive_types[PRIMITIVE_COUNT]; // Defined in ast.c
Type *primitive_type(PrimitiveKind kind);              // Defined in ast.c

// ast.Code, ast.Expr<T> or a node of an expression, e.g ast.FunctionCall: the type of a parameter that takes the code
// of its argument, not its value. The function is put in
// where it is called, and 'insertcode c' puts the code there, so it runs as often as the function wants, with the names
// of where it was written. c.text is its text and c.type its type. See docs/compile_time.md
typedef struct TypeCode {
    Type  head;
    Type *of;                   // T of ast.Expr<T>: the argument is checked as a T. NULL: of any type
    char *node_name;            // FunctionCall of ast.FunctionCall, or Expr of ast.Expr<T>: the node the code must be. NULL for Code
    struct TypeStruct *node;    // Its struct in std/prelude/ast.sd, once resolved: the parameter is a pointer to one as a value
    Pos   name_end;             // The end of ast.FunctionCall, before a <T>, for the index
    bool  is_resolved;          // Its node is resolved, which is NULL for ast.Code
} TypeCode;

typedef struct TypePointer {
    Type head;
    Type *pointer_to;
    bool has_been_dereferenced;
} TypePointer;

extern TypePointer *type_defn_null_ptr;

typedef struct TypeString {
    Type        head;
    TypeStruct *struct_defn;    // set to struct 'String' defined in strings.sd
} TypeString;

extern TypeString *type_defn_string;
extern TypeArray  *type_defn_string_as_slice;

typedef enum ArrayKind {
    ARRAY_FIXED,
    ARRAY_SLICE,
    ARRAY_DYNAMIC,
} ArrayKind;

typedef struct TypeArray {
    Type             head;
    AstArrayLiteral *node;
    ArrayKind        array_kind;
    Type            *elem_type;
    TypeStruct      *struct_defn;      // A generated struct to hold the .data and .count members
    AstExpr         *capacity_expr;    // If null, then the size was infered from the array literal
    long long        capacity;         // Will be set in typer
    long long        count;            // Compile-time number of elements in the array. Used for compile-time bounds checking
} TypeArray;

typedef struct TypeEnum {
    Type           head;
    AstEnum       *node;
    AstIdentifier *identifier;
    Type          *backing_type;
    int            min_value;
    int            max_value;

    TypeStruct    *method_holder; // Holds the methods declared on the enum. See method_holder_of() in typer.c

    // Static enum definition members
    char          *qualified_name; // The name with the namespace e.g "raylib.KeyboardKey"
    char          *local_identity; // Declared in a function: what tells it apart from other types with its name, see local_identity_of()
} TypeEnum;

typedef struct TypeEnumValue {
    Type     head;
    AstEnum *node;
    char    *name;
    As_value value;
} TypeEnumValue;

typedef struct TypeStruct {
    Type           head;
    AstStruct     *node;
    AstIdentifier *identifier;
    unsigned int   alignment;
    char          *qualified_name; // The name with the namespace e.g "raylib.Color". Structs with the same qualified name are the same type
    char          *local_identity; // Declared in a function: what tells it apart from other types with its name, see local_identity_of()
} TypeStruct;

typedef struct TypeFunction {
    Type head;
    AstFunctionDefn *node;
} TypeFunction;

typedef struct TypeTuple {
    Type         head;
    DynamicArray types; // of *Type
} TypeTuple;

typedef struct TypeVariadic {
    Type       head;
    Type      *type;  // of *Type
    TypeArray *slice;
} TypeVariadic;

typedef struct TypeGenericInstance {
    Type         head;        // head.name is the name of the generic struct
    DynamicArray type_args;   // of *Type
    bool         is_standard; // The generic struct is from the standard collections e.g [..]T is List<T>. It is looked up there, not where the type is written
} TypeGenericInstance;

typedef struct TypeAny {
    Type        head;
    TypeStruct *struct_defn;    // set to struct 'Any' defined in reflect.sd
} TypeAny;

// A type written as a value: 'eval expr', whose *Type is found while compiling, e.g buffer: eval if BIG then [4096]u8 else [256]u8,
// or 'typeof(expr)', the type of the expression, e.g copy: typeof(original)
typedef struct TypeFromValue {
    Type             head;
    struct AstRun   *run;        // eval expr, or NULL
    AstExpr         *of;         // typeof(expr), or NULL
    Type            *resolved;   // The type of an eval, once it ran
} TypeFromValue;

typedef struct TypeTable {
    HashTable user_types;
    Arena     types; // @Speed - Allocating types seperately from the ast nodes might be bad for cache locality as we are usually looking at the ast node and the type together. 
                     // Maybe it would be better to just allocate the Type right next to the Ast.
} TypeTable;


bool compare_user_types(const void *key, const void *item);
TypeTable type_table_init(void);
Type     *type_lookup(TypeTable *tt, char *name);
Type     *type_add_user_defined(TypeTable *tt, Type *type);
void     *type_alloc(TypeTable *tt, size_t size);
char     *type_to_str(Type *type);
bool is_primitive_type(TypeKind kind);
bool is_integral_type(Type *type);
bool is_signed_integer(Type *type);
bool is_unsigned_integer(Type *type);
bool is_unsigned_integer_ish(Type *type);


typedef enum CodegenBackend {
    BACKEND_X64,
} CodegenBackend;

typedef enum OptimizationLevel {
    OPTIMIZATION_LEVEL_O0,
    OPTIMIZATION_LEVEL_O1,
} OptimizationLevel;

typedef struct CompilerConfig {
    char              *compiler_path;
    char              *stdlib_path;
    char              *working_directory;
    char              *file_extension;
    CodegenBackend     backend;
    OptimizationLevel  optimization_level;
    bool               run_program;        // Run the executable after a successful build
    bool               check_only;         // Stop after type checking: 'saad check'
    bool               json;               // Write the diagnostics as JSON: 'saad check --json'
    bool               debug;              // Make the program with debug information (DWARF): 'saad build --debug'
    bool               emit_elf;           // Write ./build/out.o for Linux instead of out.exe: 'saad build --elf' (tools/linux)
    bool               dump;               // Also write the IR and the register allocation to ./build: 'saad build --dump'
    bool               use_llvm;           // Make the program with LLVM instead of the x64 backend: 'saad build --llvm'
    int                opt_level;          // The -O of LLVM with --llvm, 2 when it isn't given
    char              *caller_directory;   // Where saad was started. 'saad run' runs the program there
    char              *output_path;        // The program to write: --out, absolute. NULL for ./build/out.exe (or out.o)
    char              *project_path;       // The folder whose namespaces a program imports: --project, absolute. NULL for the folder of the main file
    int                program_argc;       // The arguments after '--' of 'saad run main.sd -- a b', for the program
    const char       **program_argv;
    bool               program_failed;     // 'saad run': the program was made and ran, and ended with an exit code that isn't 0
} CompilerConfig;

typedef struct Relocation {
    int offset;
    int id;
    int size;
} Relocation;

typedef struct ConstBlob {
    unsigned char *data;
    int            cursor;
    int            size;
    DynamicArray   relocations;
} ConstBlob;

#endif
